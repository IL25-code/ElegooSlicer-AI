// SPDX-License-Identifier: AGPL-3.0-only
//! MCP server side: exposes the core's tools (from `rpc.describe`) to the MCP client and forwards
//! calls, cancellation and progress. No tool logic lives here.

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::Arc;
use std::sync::Mutex as StdMutex;
use std::sync::atomic::{AtomicBool, Ordering};

use rmcp::model::{
    CallToolRequestParams, CallToolResponse, CallToolResult, ContentBlock, Implementation, JsonObject,
    ListResourcesResult, ListToolsResult, PaginatedRequestParams, ProgressNotificationParam, ProgressToken,
    ReadResourceRequestParams, ReadResourceResponse, ReadResourceResult, Resource, ResourceContents,
    ResourceUpdatedNotificationParam, ServerCapabilities, ServerConfig, SubscribeRequestParams, SubscriptionFilter,
    Tool, ToolAnnotations, UnsubscribeRequestParams,
};
use rmcp::service::{Peer, RequestContext, SubscriptionContext, SubscriptionSink};
use rmcp::{ErrorData, RoleServer, ServerHandler};
use serde_json::{Value, json};
use tokio::sync::{Mutex, mpsc};

use crate::core::{CallError, Core, Incoming, read_token};
use crate::knowledge;

/// Adapter-local tool, always listed, so a client that started before AISlicer can connect later.
pub const STATUS_TOOL: &str = "aislicer_status";
/// The project state document, read through the core's `project.state` tool.
pub const STATE_URI: &str = "aislicer://project/state";
const HANDSHAKE_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(10);
/// The core's `rpc.describe` result at build time, listed while the core can't be reached: many clients
/// read the tool list once per chat. tests/aislicer/test_tool_schemas.cpp keeps it equal to the core's.
const BUNDLED_TOOLS: &str = include_str!("../tools.json");
const START_HINT: &str = "If ElegooSlicer AI is not running, start it with MCP enabled (Preferences > General > Features > AI agent connection (MCP), or AISLICER_MCP=1), then try again.";

/// Tool failure as text only: `structuredContent` on an error could violate a tool's output schema.
fn error_result(payload: Value) -> CallToolResult {
    CallToolResult::error(vec![ContentBlock::text(payload.to_string())])
}

#[derive(Debug, Clone)]
pub struct Config {
    pub socket: PathBuf,
    pub token_file: PathBuf,
}

impl Config {
    /// `AISLICER_SOCKET` / `AISLICER_TOKEN_FILE`, else the defaults from 08-core-protocol.md: the
    /// per-user pipe and `%APPDATA%\ElegooSlicerAI` on Windows (ElegooSlicer AI's own names, so it
    /// can run next to AISlicer).
    #[cfg(windows)]
    pub fn from_env() -> Result<Config, String> {
        let var = |k: &str| std::env::var_os(k).filter(|v| !v.is_empty()).map(PathBuf::from);
        let socket = match var("AISLICER_SOCKET") {
            Some(s) => s,
            None => {
                let sid = crate::win::current_user_sid().ok_or("cannot read this user's SID; set AISLICER_SOCKET")?;
                PathBuf::from(format!(r"\\.\pipe\elegooslicerai-{sid}"))
            }
        };
        let token_file = var("AISLICER_TOKEN_FILE")
            .or_else(|| var("APPDATA").map(|d| d.join(r"ElegooSlicerAI\aislicer\mcp_token")))
            .ok_or("set AISLICER_TOKEN_FILE or APPDATA")?;
        Ok(Config { socket, token_file })
    }

    #[cfg(unix)]
    pub fn from_env() -> Result<Config, String> {
        let var = |k: &str| std::env::var_os(k).filter(|v| !v.is_empty()).map(PathBuf::from);
        Config::from_vars(cfg!(target_os = "macos"), var)
    }

    /// `AISLICER_SOCKET` / `AISLICER_TOKEN_FILE`, else the XDG defaults from 08-core-protocol.md, or
    /// the slicer's data folder on macOS, which has no XDG folders (Service.cpp picks the same socket).
    #[cfg(any(unix, test))]
    fn from_vars(macos: bool, var: impl Fn(&str) -> Option<PathBuf>) -> Result<Config, String> {
        if macos {
            let data = var("HOME").map(|d| d.join("Library/Application Support/ElegooSlicerAI/aislicer"));
            let or_data = |k, file| var(k).or_else(|| data.as_ref().map(|d| d.join(file)));
            return Ok(Config {
                socket: or_data("AISLICER_SOCKET", "rpc.sock").ok_or("set AISLICER_SOCKET or HOME")?,
                token_file: or_data("AISLICER_TOKEN_FILE", "mcp_token").ok_or("set AISLICER_TOKEN_FILE or HOME")?,
            });
        }
        let socket = var("AISLICER_SOCKET")
            .or_else(|| var("XDG_RUNTIME_DIR").map(|d| d.join("elegooslicerai/rpc.sock")))
            .ok_or("set AISLICER_SOCKET or XDG_RUNTIME_DIR")?;
        let token_file = var("AISLICER_TOKEN_FILE")
            .or_else(|| var("XDG_CONFIG_HOME").map(|d| d.join("ElegooSlicerAI/aislicer/mcp_token")))
            .or_else(|| var("HOME").map(|d| d.join(".config/ElegooSlicerAI/aislicer/mcp_token")))
            .ok_or("set AISLICER_TOKEN_FILE or HOME")?;
        Ok(Config { socket, token_file })
    }
}

struct Conn {
    core: Arc<Core>,
    tools: Vec<Tool>,
    /// MCP tool name -> core tool name.
    names: HashMap<String, String>,
}

struct Inner {
    cfg: Config,
    conn: Mutex<Option<Arc<Conn>>>,
    /// Set by a `tools.changed` event: re-describe on the next use.
    stale: AtomicBool,
    peer: StdMutex<Option<Peer<RoleServer>>>,
    events: mpsc::UnboundedSender<Incoming>,
    /// Who wants `notifications/resources/updated` for the project state.
    watchers: StdMutex<Watchers>,
}

#[derive(Default)]
struct Watchers {
    /// `resources/subscribe` (protocol versions before 2026-07-28).
    legacy: bool,
    /// Open `subscriptions/listen` requests, by a local id.
    listening: Vec<(u64, SubscriptionSink)>,
    next_id: u64,
}

#[derive(Clone)]
pub struct Adapter(Arc<Inner>);

impl Adapter {
    /// Must be called inside a Tokio runtime (spawns the notification forwarder).
    pub fn new(cfg: Config) -> Adapter {
        let (tx, rx) = mpsc::unbounded_channel();
        let adapter = Adapter(Arc::new(Inner {
            cfg,
            conn: Mutex::new(None),
            stale: AtomicBool::new(false),
            peer: StdMutex::new(None),
            events: tx,
            watchers: StdMutex::new(Watchers::default()),
        }));
        tokio::spawn(adapter.clone().forward_events(rx));
        adapter
    }

    /// Live connection with a fresh tool list. Reconnects when the core went away.
    async fn conn(&self) -> Result<Arc<Conn>, CallError> {
        let mut guard = self.0.conn.lock().await;
        let reusable = guard.as_ref().is_some_and(|c| c.core.is_alive());
        if reusable && !self.0.stale.swap(false, Ordering::AcqRel) {
            return Ok(guard.clone().unwrap());
        }
        let existing = guard.as_ref().filter(|c| c.core.is_alive()).map(|c| c.core.clone());
        // Bounded: a core that accepts but never answers must not wedge every later call.
        let handshake = async {
            let core = match existing {
                Some(core) => core,
                None => {
                    let token = read_token(&self.0.cfg.token_file)?;
                    Core::connect(&self.0.cfg.socket, &token, self.0.events.clone()).await?
                }
            };
            let described = core.request("rpc.describe", json!({})).await?;
            Ok::<_, CallError>((core, described))
        };
        let (core, described) = tokio::time::timeout(HANDSHAKE_TIMEOUT, handshake)
            .await
            .map_err(|_| CallError::Transport("AISlicer did not answer the handshake within 10 s".into()))??;
        let (tools, names) = convert_tools(&described);
        let conn = Arc::new(Conn { core, tools, names });
        *guard = Some(conn.clone());
        Ok(conn)
    }

    fn peer(&self) -> Option<Peer<RoleServer>> {
        self.0.peer.lock().unwrap().clone()
    }

    /// Single consumer of everything the core sends, in wire order: a call's progress
    /// notifications are handed to the client before its result is released.
    async fn forward_events(self, mut rx: mpsc::UnboundedReceiver<Incoming>) {
        while let Some(msg) = rx.recv().await {
            let (method, params) = match msg {
                Incoming::Reply { to, reply } => {
                    let _ = to.send(reply);
                    continue;
                }
                Incoming::Notification { method, params } => (method, params),
            };
            match method.as_str() {
                "progress" => {
                    let Some(peer) = self.peer() else { continue };
                    let Some(token) = params.get("progress_token").cloned() else { continue };
                    let Ok(token) = serde_json::from_value::<ProgressToken>(token) else { continue };
                    let mut p = ProgressNotificationParam::new(
                        token,
                        params.get("progress").and_then(Value::as_f64).unwrap_or(0.0),
                    );
                    if let Some(total) = params.get("total").and_then(Value::as_f64) {
                        p = p.with_total(total);
                    }
                    if let Some(msg) = params.get("message").and_then(Value::as_str) {
                        p = p.with_message(msg);
                    }
                    let _ = peer.notify_progress(p).await;
                }
                "event" if params.get("kind").and_then(Value::as_str) == Some("tools.changed") => {
                    self.0.stale.store(true, Ordering::Release);
                    if let Some(peer) = self.peer() {
                        let _ = peer.notify_tool_list_changed().await;
                    }
                }
                "event" if matches!(params.get("kind").and_then(Value::as_str), Some("model.changed" | "presets.changed")) => {
                    self.state_updated().await;
                }
                // MCP logging is deprecated (SEP-2577): core logs go to stderr, which clients keep.
                "log" => eprintln!("aislicer: {}", params.get("message").and_then(Value::as_str).unwrap_or("")),
                _ => {}
            }
        }
    }

    /// Tells every watcher of the project state that it changed.
    async fn state_updated(&self) {
        let (legacy, sinks) = {
            let w = self.0.watchers.lock().unwrap();
            (w.legacy, w.listening.iter().map(|(_, s)| s.clone()).collect::<Vec<_>>())
        };
        if legacy && let Some(peer) = self.peer() {
            let _ = peer.notify_resource_updated(ResourceUpdatedNotificationParam::new(STATE_URI)).await;
        }
        for sink in sinks {
            let _ = sink.notify_resource_updated(STATE_URI).await;
        }
    }

    async fn status(&self, caller: &Peer<RoleServer>) -> CallToolResult {
        match self.conn().await {
            Ok(conn) => {
                // Always: another call may have connected first, after the client read an older list.
                let _ = caller.notify_tool_list_changed().await;
                CallToolResult::structured(json!({"connected": true, "tools": conn.tools.len()}))
            }
            Err(e) => error_result(json!({"connected": false, "error": e.to_string(), "hint": START_HINT})),
        }
    }
}

impl ServerHandler for Adapter {
    fn get_info(&self) -> ServerConfig {
        let capabilities = ServerCapabilities::builder()
            .enable_tools()
            .enable_tool_list_changed()
            .enable_resources()
            .enable_resources_subscribe()
            .build();
        ServerConfig::new(capabilities)
            .with_server_info(Implementation::new(env!("CARGO_PKG_NAME"), env!("CARGO_PKG_VERSION")))
            .with_instructions(
                "Operates the ElegooSlicer AI 3D slicer (ELEGOO's ElegooSlicer, an OrcaSlicer-based slicer, with an MCP server) \
                 running on the user's computer. Tools mirror the GUI.\n\
                 1. Start with aislicer_status. If it says the slicer is not reachable, ask the user to start \
                 ElegooSlicer AI with Preferences > General > Features > \"AI agent connection (MCP)\" on (it applies \
                 after a restart); the other tools are listed but only work once it is reachable.\n\
                 2. Typical flow: project_state to see what is loaded; model_import (absolute file paths); \
                 settings_search / settings_get / settings_set for print settings; slice_start then slice_wait \
                 (slice_result for time and filament); export_gcode to save, or printer_list then printer_upload \
                 (start: true to print; printer_status and printer_slots for Elegoo printers). render_model / render_preview return images to check the result.\n\
                 3. Some actions (starting a print, overwriting files) show a Yes/No dialog in the slicer window: \
                 tell the user to answer it there. A No comes back as an error; don't retry it without asking.\n\
                 4. Before recommending settings or diagnosing a print problem, read the slicing knowledge base \
                 resource aislicer://knowledge (warping, stringing, overhangs, strength, speed vs quality, ...). \
                 aislicer://project/state is the live project.\n\
                 Units are millimetres and seconds. Work on what the user asked for; ask before deleting models or \
                 discarding unsaved changes.",
            )
    }

    async fn list_tools(
        &self,
        _request: Option<PaginatedRequestParams>,
        context: RequestContext<RoleServer>,
    ) -> Result<ListToolsResult, ErrorData> {
        *self.0.peer.lock().unwrap() = Some(context.peer);
        let mut tools = match self.conn().await {
            Ok(conn) => conn.tools.clone(),
            Err(e) => {
                eprintln!("aislicer-mcp: {e}");
                bundled_tools()?.0
            }
        };
        tools.push(status_tool());
        Ok(ListToolsResult::with_all_items(tools))
    }

    async fn list_resources(
        &self,
        _request: Option<PaginatedRequestParams>,
        context: RequestContext<RoleServer>,
    ) -> Result<ListResourcesResult, ErrorData> {
        *self.0.peer.lock().unwrap() = Some(context.peer);
        let mut all = vec![state_resource()];
        all.extend(knowledge::resources());
        Ok(ListResourcesResult::with_all_items(all))
    }

    async fn read_resource(
        &self,
        request: ReadResourceRequestParams,
        context: RequestContext<RoleServer>,
    ) -> Result<ReadResourceResponse, ErrorData> {
        *self.0.peer.lock().unwrap() = Some(context.peer);
        // The knowledge base is in the adapter: readable without a running AISlicer.
        if let Some(text) = knowledge::read(&request.uri) {
            let contents = ResourceContents::TextResourceContents { uri: request.uri, mime_type: Some("text/markdown".into()), text, meta: None };
            return Ok(ReadResourceResult::new(vec![contents]).into());
        }
        if request.uri != STATE_URI {
            return Err(ErrorData::resource_not_found(format!("unknown resource {}", request.uri), None));
        }
        let conn = self.conn().await.map_err(|e| ErrorData::internal_error(e.to_string(), None))?;
        let reply = conn.core.request("project.state", json!({})).await;
        let state = reply.map_err(|e| ErrorData::internal_error(e.to_string(), None))?;
        let text = state.get("content").cloned().unwrap_or(Value::Null).to_string();
        let contents = ResourceContents::TextResourceContents {
            uri: STATE_URI.into(),
            mime_type: Some("application/json".into()),
            text,
            meta: None,
        };
        Ok(ReadResourceResult::new(vec![contents]).into())
    }

    fn accepted_subscription_filter(&self, requested: &SubscriptionFilter) -> Option<SubscriptionFilter> {
        let wanted = requested.resource_subscriptions.as_ref()?;
        if !wanted.iter().any(|u| u == STATE_URI) {
            return None;
        }
        Some(SubscriptionFilter::builder().resource_subscriptions(vec![STATE_URI.to_owned()]).build())
    }

    async fn listen(&self, context: SubscriptionContext) -> Result<(), ErrorData> {
        let id = {
            let mut w = self.0.watchers.lock().unwrap();
            w.next_id += 1;
            let id = w.next_id;
            w.listening.push((id, context.sink().clone()));
            id
        };
        context.cancelled().await;
        self.0.watchers.lock().unwrap().listening.retain(|(i, _)| *i != id);
        Ok(())
    }

    #[allow(deprecated)]
    async fn subscribe(&self, request: SubscribeRequestParams, context: RequestContext<RoleServer>) -> Result<(), ErrorData> {
        *self.0.peer.lock().unwrap() = Some(context.peer);
        if request.uri != STATE_URI {
            return Err(ErrorData::resource_not_found(format!("unknown resource {}", request.uri), None));
        }
        self.0.watchers.lock().unwrap().legacy = true;
        Ok(())
    }

    #[allow(deprecated)]
    async fn unsubscribe(&self, request: UnsubscribeRequestParams, _context: RequestContext<RoleServer>) -> Result<(), ErrorData> {
        if request.uri == STATE_URI {
            self.0.watchers.lock().unwrap().legacy = false;
        }
        Ok(())
    }

    async fn call_tool(
        &self,
        request: CallToolRequestParams,
        context: RequestContext<RoleServer>,
    ) -> Result<CallToolResponse, ErrorData> {
        *self.0.peer.lock().unwrap() = Some(context.peer.clone());
        if request.name == STATUS_TOOL {
            return Ok(self.status(&context.peer).await.into());
        }
        let conn = match self.conn().await {
            Ok(c) => c,
            Err(e) => return Ok(error_result(json!({"message": e.to_string(), "hint": START_HINT})).into()),
        };
        let Some(core_name) = conn.names.get(request.name.as_ref()) else {
            if bundled_tools()?.1.contains_key(request.name.as_ref()) {
                let message = format!("the running ElegooSlicer AI has no tool {}; it is another version than this adapter", request.name);
                return Ok(error_result(json!({"message": message})).into());
            }
            return Err(ErrorData::invalid_params(format!("unknown tool {}", request.name), None));
        };

        let mut params = Value::Object(request.arguments.unwrap_or_default());
        if let Some(token) = context.meta.get_progress_token() {
            params["_meta"] = json!({"progress_token": token});
        }
        let (id, rx) = match conn.core.start(core_name, params).await {
            Ok(started) => started,
            Err(e) => return Ok(error_result(json!({"message": e.to_string()})).into()),
        };
        let reply = tokio::select! {
            r = rx => r.unwrap_or_else(|_| Err(CallError::Transport("connection closed".into()))),
            () = context.ct.cancelled() => {
                conn.core.cancel(id).await;
                Err(CallError::Transport("cancelled by the client".into()))
            }
        };
        Ok(convert_result(reply).into())
    }
}

fn state_resource() -> Resource {
    Resource::new(STATE_URI, "project_state")
        .with_title("AISlicer project state")
        .with_description(
            "Objects with parts, instances and transforms, the object list, plates, selected presets and unsaved \
             state; the same document as the project_state tool. Updated on every model or preset change.",
        )
        .with_mime_type("application/json")
}

fn status_tool() -> Tool {
    let schema: JsonObject = serde_json::from_value(json!({"type": "object", "properties": {}})).unwrap();
    Tool::new(
        STATUS_TOOL,
        "Connect to AISlicer if needed and report whether it is reachable. Call this after starting AISlicer.",
        schema,
    )
    .with_annotations(ToolAnnotations::new().read_only(true).idempotent(true).open_world(false))
}

fn bundled_tools() -> Result<(Vec<Tool>, HashMap<String, String>), ErrorData> {
    let described = serde_json::from_str(BUNDLED_TOOLS)
        .map_err(|e| ErrorData::internal_error(format!("bundled tool list: {e}"), None))?;
    Ok(convert_tools(&described))
}

/// `rpc.describe` result -> MCP tools. Core names use dots; MCP names replace them with `_`.
pub fn convert_tools(described: &Value) -> (Vec<Tool>, HashMap<String, String>) {
    let mut tools = Vec::new();
    let mut names = HashMap::new();
    let list = described.get("tools").and_then(Value::as_array).map(Vec::as_slice).unwrap_or(&[]);
    for t in list {
        let Some(core_name) = t.get("name").and_then(Value::as_str) else { continue };
        let mcp_name = core_name.replace('.', "_");
        if mcp_name == STATUS_TOOL || names.contains_key(&mcp_name) {
            eprintln!("aislicer-mcp: skipping duplicate tool name {core_name}");
            continue;
        }
        let Some(Value::Object(input)) = t.get("input_schema").cloned() else { continue };
        let flag = |k: &str| t.get(k).and_then(Value::as_bool).unwrap_or(false);
        let mut tool = Tool::new_with_raw(
            mcp_name.clone(),
            t.get("description").and_then(Value::as_str).map(|d| d.to_owned().into()),
            input,
        )
        .with_annotations(
            ToolAnnotations::new()
                .read_only(flag("read_only"))
                .destructive(flag("destructive"))
                .idempotent(flag("idempotent"))
                .open_world(false),
        );
        if let Some(title) = t.get("title").and_then(Value::as_str) {
            tool = tool.with_title(title);
        }
        if let Some(Value::Object(out)) = t.get("output_schema").cloned() {
            tool = tool.with_raw_output_schema(Arc::new(out));
        }
        names.insert(mcp_name, core_name.to_owned());
        tools.push(tool);
    }
    (tools, names)
}

/// Core reply -> MCP tool result. Tool failures stay model-visible (`isError: true`).
pub fn convert_result(reply: Result<Value, CallError>) -> CallToolResult {
    match reply {
        Ok(mut v) => {
            let content = v.get_mut("content").map(Value::take).unwrap_or(Value::Null);
            let mut result = CallToolResult::structured(content);
            if let Some(Value::Array(images)) = v.get_mut("images").map(Value::take) {
                for img in images {
                    if let (Some(data), Some(mime)) =
                        (img.get("data").and_then(Value::as_str), img.get("mime").and_then(Value::as_str))
                    {
                        result.content.push(ContentBlock::image(data, mime));
                    }
                }
            }
            if let Some(d) = v.get("diagnostics").filter(|d| d.as_array().is_some_and(|a| !a.is_empty())) {
                result.content.push(ContentBlock::text(format!("diagnostics: {d}")));
            }
            result
        }
        Err(CallError::Rpc { code, message, data }) => {
            let mut err = json!({"code": code, "message": message});
            if let Some(Value::Object(data)) = data {
                err.as_object_mut().unwrap().extend(data);
            }
            error_result(err)
        }
        Err(e @ CallError::Transport(_)) => error_result(json!({"message": e.to_string()})),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn config(macos: bool, vars: &[(&str, &str)]) -> Result<Config, String> {
        Config::from_vars(macos, |k| vars.iter().find(|(name, _)| *name == k).map(|(_, v)| PathBuf::from(v)))
    }

    #[test]
    fn linux_defaults_follow_xdg() {
        let cfg = config(false, &[("XDG_RUNTIME_DIR", "/run/user/1000"), ("HOME", "/home/a")]).unwrap();
        assert_eq!(cfg.socket, PathBuf::from("/run/user/1000/elegooslicerai/rpc.sock"));
        assert_eq!(cfg.token_file, PathBuf::from("/home/a/.config/ElegooSlicerAI/aislicer/mcp_token"));
    }

    /// Both in the slicer's data folder: macOS has no XDG_RUNTIME_DIR, and an MCP client may pass on
    /// little more than HOME. An XDG variable set by a user's shell must not split bridge and slicer.
    #[test]
    fn macos_defaults_are_in_the_data_folder() {
        let data = PathBuf::from("/Users/a/Library/Application Support/ElegooSlicerAI/aislicer");
        for vars in [
            &[("HOME", "/Users/a")][..],
            &[("HOME", "/Users/a"), ("XDG_RUNTIME_DIR", "/tmp/x"), ("XDG_CONFIG_HOME", "/Users/a/.config")],
        ] {
            let cfg = config(true, vars).unwrap();
            assert_eq!(cfg.socket, data.join("rpc.sock"));
            assert_eq!(cfg.token_file, data.join("mcp_token"));
        }
    }

    #[test]
    fn the_environment_overrides_the_defaults() {
        for macos in [false, true] {
            let cfg = config(macos, &[("AISLICER_SOCKET", "/s"), ("AISLICER_TOKEN_FILE", "/t")]).unwrap();
            assert_eq!((cfg.socket, cfg.token_file), (PathBuf::from("/s"), PathBuf::from("/t")));
            assert!(config(macos, &[]).is_err());
        }
    }
}
