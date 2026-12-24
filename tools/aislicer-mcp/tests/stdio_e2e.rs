// SPDX-License-Identifier: AGPL-3.0-only
//! End-to-end: the real `aislicer-mcp` binary, driven over stdio with raw MCP JSON-RPC (as an MCP
//! client would), talking to a mock AISlicer core on a real Unix socket or named pipe.

use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::time::Duration;

use serde_json::{Value, json};
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::process::{Child, ChildStdin, ChildStdout, Command};
use tokio::sync::mpsc;
use tokio::time::timeout;

const TOKEN: &str = "test-token";
const PNG_B64: &str = "iVBORw0KGgo=";

fn temp_dir(tag: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("aislicer-mcp-test-{}-{tag}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

#[cfg(unix)]
mod net {
    use std::path::{Path, PathBuf};
    use tokio::net::{UnixListener, UnixStream};

    pub fn address(dir: &Path) -> PathBuf {
        dir.join("rpc.sock")
    }

    pub struct Listener(UnixListener);

    impl Listener {
        pub fn bind(address: &Path) -> Listener {
            Listener(UnixListener::bind(address).unwrap())
        }
        pub async fn accept(&mut self) -> Option<UnixStream> {
            self.0.accept().await.ok().map(|(s, _)| s)
        }
    }

    /// A token file closed to group and others (mode 0600), or readable by others.
    pub fn write_token(path: &Path, content: &str, private: bool) {
        use std::os::unix::fs::PermissionsExt;
        std::fs::write(path, content).unwrap();
        let mode = if private { 0o600 } else { 0o644 };
        std::fs::set_permissions(path, std::fs::Permissions::from_mode(mode)).unwrap();
    }

    pub const NOT_PRIVATE: &str = "mode 0600";
}

#[cfg(windows)]
mod net {
    use std::path::{Path, PathBuf};
    use std::process::Command;
    use tokio::net::windows::named_pipe::{NamedPipeServer, ServerOptions};

    /// A pipe name unique to the test folder.
    pub fn address(dir: &Path) -> PathBuf {
        PathBuf::from(format!(r"\\.\pipe\{}", dir.file_name().unwrap().to_string_lossy()))
    }

    pub struct Listener {
        name: PathBuf,
        next: NamedPipeServer,
    }

    impl Listener {
        pub fn bind(address: &Path) -> Listener {
            let next = ServerOptions::new().first_pipe_instance(true).create(address).unwrap();
            Listener { name: address.to_owned(), next }
        }
        pub async fn accept(&mut self) -> Option<NamedPipeServer> {
            self.next.connect().await.ok()?;
            let fresh = ServerOptions::new().create(&self.name).ok()?;
            Some(std::mem::replace(&mut self.next, fresh))
        }
    }

    /// This user's SID, from `whoami`, whose CSV output ends with it in quotes.
    fn user_sid() -> String {
        let out = Command::new("whoami").args(["/user", "/fo", "csv", "/nh"]).output().unwrap();
        let text = String::from_utf8_lossy(&out.stdout);
        text.trim().rsplit(',').next().unwrap().trim_matches('"').to_owned()
    }

    /// A token file whose access list names this user only, or also grants everyone read access.
    pub fn write_token(path: &Path, content: &str, private: bool) {
        std::fs::write(path, content).unwrap();
        let mut icacls = Command::new("icacls");
        icacls.arg(path).args(["/inheritance:r", "/grant:r", &format!("*{}:F", user_sid())]);
        if !private {
            icacls.args(["/grant", "*S-1-1-0:R"]);
        }
        assert!(icacls.output().unwrap().status.success(), "icacls failed on {}", path.display());
    }

    pub const NOT_PRIVATE: &str = "only this user can access";
}

use net::{Listener, address, write_token};

fn write_file(path: &Path, content: &str, mode: u32) {
    write_token(path, content, mode == 0o600);
}

/// Mock core implementing docs/plan/08-core-protocol.md. Reports `rpc.cancel` ids on `cancels`.
async fn mock_core(mut listener: Listener, cancels: mpsc::UnboundedSender<u64>) {
    loop {
        let Some(stream) = listener.accept().await else { return };
        let cancels = cancels.clone();
        tokio::spawn(async move {
            let (read, mut write) = tokio::io::split(stream);
            let mut lines = BufReader::new(read).lines();
            while let Ok(Some(line)) = lines.next_line().await {
                let msg: Value = serde_json::from_str(&line).unwrap();
                let method = msg["method"].as_str().unwrap_or_default().to_owned();
                let mut out = Vec::new();
                let mut reply = match method.as_str() {
                    "rpc.hello" if msg["params"]["token"] == TOKEN => {
                        json!({"result": {"protocol": 1, "server": {"name": "AISlicer", "version": "test"}}})
                    }
                    "rpc.hello" => json!({"error": {"code": -32001, "message": "unauthorized"}}),
                    "rpc.describe" => json!({"result": {"tools": [
                        {"name": "model.import", "title": "Import", "description": "Import model files",
                         "input_schema": {"type": "object", "properties": {"paths": {"type": "array"}}}},
                        {"name": "render.preview", "description": "Render", "read_only": true,
                         "input_schema": {"type": "object"}},
                        {"name": "settings.set", "description": "Set", "input_schema": {"type": "object"},
                         "output_schema": {"type": "object", "required": ["applied"],
                                           "properties": {"applied": {"type": "object"}}}},
                        {"name": "slice.wait", "description": "Wait", "input_schema": {"type": "object"}},
                        {"name": "debug.model_changed", "description": "Emit model.changed",
                         "input_schema": {"type": "object"}},
                        {"name": "debug.tools_changed", "description": "Emit tools.changed",
                         "input_schema": {"type": "object"}},
                        {"name": "broken", "description": "no schema"}
                    ]}}),
                    "debug.tools_changed" => {
                        out.push(json!({"jsonrpc": "2.0", "method": "event",
                            "params": {"kind": "tools.changed", "data": {}}}));
                        json!({"result": {"content": {}}})
                    }
                    "debug.model_changed" => {
                        out.push(json!({"jsonrpc": "2.0", "method": "event",
                            "params": {"kind": "model.changed", "data": {"snapshot": "AI: model.delete"}}}));
                        json!({"result": {"content": {}}})
                    }
                    "project.state" => json!({"result": {"content": {"objects": [{"object_id": 7}]}}}),
                    "model.import" => {
                        if let Some(tok) = msg["params"]["_meta"].get("progress_token") {
                            out.push(json!({"jsonrpc": "2.0", "method": "progress",
                                "params": {"progress_token": tok, "progress": 50, "total": 100, "message": "loading"}}));
                        }
                        json!({"result": {"content": {"objects": [{"object_id": 7}], "paths": msg["params"]["paths"]},
                               "diagnostics": [{"kind": "prompt", "message": "split?", "answer": "no"}]}})
                    }
                    "render.preview" => json!({"result": {"content": {"camera": "top"},
                        "images": [{"mime": "image/png", "data": PNG_B64}]}}),
                    "settings.set" => json!({"error": {"code": -32000,
                        "message": "Unknown print preset setting \"layer_hight\"",
                        "data": {"aislicer_code": "INVALID_ARGUMENT"}}}),
                    "slice.wait" => continue, // never answers; the client cancels it
                    "rpc.cancel" => {
                        let _ = cancels.send(msg["params"]["id"].as_u64().unwrap());
                        continue;
                    }
                    other => json!({"error": {"code": -32601, "message": format!("no method {other}")}}),
                };
                reply["jsonrpc"] = json!("2.0");
                reply["id"] = msg["id"].clone();
                out.push(reply);
                for m in out {
                    let mut l = serde_json::to_vec(&m).unwrap();
                    l.push(b'\n');
                    write.write_all(&l).await.unwrap();
                }
            }
        });
    }
}

struct Client {
    _child: Child,
    stdin: ChildStdin,
    stdout: tokio::io::Lines<BufReader<ChildStdout>>,
}

impl Client {
    async fn start(socket: &Path, token_file: &Path) -> Client {
        let mut child = Command::new(env!("CARGO_BIN_EXE_aislicer-mcp"))
            .env("AISLICER_SOCKET", socket)
            .env("AISLICER_TOKEN_FILE", token_file)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .kill_on_drop(true)
            .spawn()
            .unwrap();
        let stdin = child.stdin.take().unwrap();
        let stdout = BufReader::new(child.stdout.take().unwrap()).lines();
        let mut c = Client { _child: child, stdin, stdout };
        let init = c
            .call(1, "initialize", json!({"protocolVersion": "2025-06-18", "capabilities": {},
                "clientInfo": {"name": "test", "version": "0"}}))
            .await;
        assert_eq!(init["result"]["serverInfo"]["name"], "aislicer-mcp", "{init}");
        c.send(json!({"jsonrpc": "2.0", "method": "notifications/initialized"})).await;
        c
    }

    async fn send(&mut self, msg: Value) {
        let mut l = serde_json::to_vec(&msg).unwrap();
        l.push(b'\n');
        self.stdin.write_all(&l).await.unwrap();
        self.stdin.flush().await.unwrap();
    }

    async fn next(&mut self) -> Value {
        let line = timeout(Duration::from_secs(10), self.stdout.next_line()).await.expect("adapter timed out");
        serde_json::from_str(&line.unwrap().expect("adapter closed stdout")).unwrap()
    }

    /// Sends a request and returns its response plus the notifications seen before it.
    async fn call_collect(&mut self, id: u64, method: &str, params: Value) -> (Value, Vec<Value>) {
        self.send(json!({"jsonrpc": "2.0", "id": id, "method": method, "params": params})).await;
        let mut notes = Vec::new();
        loop {
            let m = self.next().await;
            if m["id"] == id && m.get("method").is_none() {
                return (m, notes);
            }
            notes.push(m);
        }
    }

    async fn call(&mut self, id: u64, method: &str, params: Value) -> Value {
        self.call_collect(id, method, params).await.0
    }
}

/// Error results are text-only; the text block holds the JSON payload.
fn error_payload(res: &Value) -> Value {
    assert_eq!(res["result"]["isError"], true, "{res}");
    assert!(res["result"].get("structuredContent").is_none(), "error must not carry structuredContent: {res}");
    serde_json::from_str(res["result"]["content"][0]["text"].as_str().unwrap()).unwrap()
}

fn tool_names(list: &Value) -> Vec<String> {
    list["result"]["tools"].as_array().unwrap().iter().map(|t| t["name"].as_str().unwrap().to_owned()).collect()
}

async fn setup(tag: &str) -> (PathBuf, PathBuf, mpsc::UnboundedReceiver<u64>) {
    let dir = temp_dir(tag);
    let socket = address(&dir);
    let token_file = dir.join("mcp_token");
    write_file(&token_file, TOKEN, 0o600);
    let (tx, rx) = mpsc::unbounded_channel();
    tokio::spawn(mock_core(Listener::bind(&socket), tx));
    (socket, token_file, rx)
}

#[tokio::test]
async fn lists_tools_with_mcp_names_and_annotations() {
    let (socket, token, _) = setup("list").await;
    let mut c = Client::start(&socket, &token).await;
    let list = c.call(2, "tools/list", json!({})).await;
    assert_eq!(
        tool_names(&list),
        ["model_import", "render_preview", "settings_set", "slice_wait", "debug_model_changed", "debug_tools_changed", "aislicer_status"],
        "a tool without input_schema must be skipped"
    );
    assert_eq!(list["result"]["tools"][1]["annotations"]["readOnlyHint"], true);
    assert_eq!(list["result"]["tools"][0]["title"], "Import");
}

#[tokio::test]
async fn forwards_call_with_progress_and_diagnostics() {
    let (socket, token, _) = setup("call").await;
    let mut c = Client::start(&socket, &token).await;
    c.call(2, "tools/list", json!({})).await;
    let (res, notes) = c
        .call_collect(3, "tools/call", json!({"name": "model_import", "arguments": {"paths": ["/x/cube.stl"]},
            "_meta": {"progressToken": "p1"}}))
        .await;
    let r = &res["result"];
    assert_eq!(r["isError"], false, "{res}");
    assert_eq!(r["structuredContent"]["objects"][0]["object_id"], 7);
    assert_eq!(r["structuredContent"]["paths"][0], "/x/cube.stl");
    assert!(r["content"].as_array().unwrap().iter().any(|b| b["text"].as_str().unwrap_or("").contains("split?")));
    let progress = notes.iter().find(|n| n["method"] == "notifications/progress").expect("no progress");
    assert_eq!(progress["params"]["progressToken"], "p1");
    assert_eq!(progress["params"]["progress"], 50.0);
    assert_eq!(progress["params"]["message"], "loading");
}

#[tokio::test]
async fn forwards_images_untouched() {
    let (socket, token, _) = setup("image").await;
    let mut c = Client::start(&socket, &token).await;
    let res = c.call(2, "tools/call", json!({"name": "render_preview", "arguments": {}})).await;
    let blocks = res["result"]["content"].as_array().unwrap();
    let img = blocks.iter().find(|b| b["type"] == "image").expect("no image block");
    assert_eq!(img["data"], PNG_B64);
    assert_eq!(img["mimeType"], "image/png");
}

#[tokio::test]
async fn core_errors_become_model_visible_tool_errors() {
    let (socket, token, _) = setup("error").await;
    let mut c = Client::start(&socket, &token).await;
    // settings.set declares an output schema; the error must still be a valid result.
    let res = c.call(2, "tools/call", json!({"name": "settings_set", "arguments": {"values": {}}})).await;
    let err = error_payload(&res);
    assert_eq!(err["aislicer_code"], "INVALID_ARGUMENT");
    assert_eq!(err["code"], -32000);
    let unknown = c.call(3, "tools/call", json!({"name": "nope", "arguments": {}})).await;
    assert!(unknown.get("error").is_some(), "{unknown}");
}

#[tokio::test]
async fn client_cancellation_reaches_core() {
    let (socket, token, mut cancels) = setup("cancel").await;
    let mut c = Client::start(&socket, &token).await;
    c.send(json!({"jsonrpc": "2.0", "id": 9, "method": "tools/call",
        "params": {"name": "slice_wait", "arguments": {}}}))
        .await;
    tokio::time::sleep(Duration::from_millis(200)).await;
    c.send(json!({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": 9}})).await;
    let id = timeout(Duration::from_secs(5), cancels.recv()).await.expect("core never saw rpc.cancel");
    assert!(id.is_some());
}

#[tokio::test]
async fn without_core_all_tools_are_listed_and_calls_say_start_the_slicer() {
    let dir = temp_dir("nocore");
    let token = dir.join("mcp_token");
    write_file(&token, TOKEN, 0o600);
    let mut c = Client::start(&dir.join("absent.sock"), &token).await;
    let list = c.call(2, "tools/list", json!({})).await;
    let names = tool_names(&list);
    for name in ["aislicer_status", "model_import", "project_state", "slice_start"] {
        assert!(names.iter().any(|n| n == name), "{name} missing: {names:?}");
    }
    let import = list["result"]["tools"].as_array().unwrap().iter().find(|t| t["name"] == "model_import").unwrap();
    assert!(import["inputSchema"]["properties"].is_object(), "{import}");

    let status = c.call(3, "tools/call", json!({"name": "aislicer_status", "arguments": {}})).await;
    assert_eq!(error_payload(&status)["connected"], false);
    let call = c.call(4, "tools/call", json!({"name": "project_state", "arguments": {}})).await;
    assert!(error_payload(&call)["hint"].as_str().unwrap().contains("start it"), "{call}");
}

#[tokio::test]
async fn knowledge_resources_are_read_without_a_core() {
    let dir = temp_dir("knowledge");
    let token = dir.join("mcp_token");
    write_file(&token, TOKEN, 0o600);
    let mut c = Client::start(&dir.join("absent.sock"), &token).await;
    let list = c.call(2, "resources/list", json!({})).await;
    let uris: Vec<&str> = list["result"]["resources"].as_array().unwrap().iter().map(|r| r["uri"].as_str().unwrap()).collect();
    assert!(uris.contains(&"aislicer://knowledge") && uris.contains(&"aislicer://knowledge/failures/stringing"), "{uris:?}");
    let read = c.call(3, "resources/read", json!({"uri": "aislicer://knowledge/failures/stringing"})).await;
    let contents = &read["result"]["contents"][0];
    assert_eq!(contents["mimeType"], "text/markdown", "{read}");
    assert!(contents["text"].as_str().unwrap().contains("# Stringing"), "{read}");
    let index = c.call(4, "resources/read", json!({"uri": "aislicer://knowledge"})).await;
    assert!(index["result"]["contents"][0]["text"].as_str().unwrap().contains("aislicer://knowledge/physics/cooling"), "{index}");
    let unknown = c.call(5, "resources/read", json!({"uri": "aislicer://knowledge/../interview"})).await;
    assert!(unknown.get("error").is_some(), "{unknown}");
}

#[tokio::test]
async fn late_core_start_is_picked_up_by_status() {
    let dir = temp_dir("late");
    let socket = address(&dir);
    let token = dir.join("mcp_token");
    write_file(&token, TOKEN, 0o600);
    let mut c = Client::start(&socket, &token).await;
    let offline = tool_names(&c.call(2, "tools/list", json!({})).await);
    assert!(!offline.iter().any(|n| n == "debug_tools_changed"), "{offline:?}");

    let (tx, _rx) = mpsc::unbounded_channel();
    tokio::spawn(mock_core(Listener::bind(&socket), tx));
    status_sends_list_changed(&mut c, 3).await;
    assert_eq!(tool_names(&c.call(4, "tools/list", json!({})).await).len(), 7, "the running core's own list wins");
}

/// Calls `aislicer_status` with the core running and checks that the client is told to reload the tools.
async fn status_sends_list_changed(c: &mut Client, id: u64) {
    let (status, notes) = c.call_collect(id, "tools/call", json!({"name": "aislicer_status", "arguments": {}})).await;
    assert_eq!(status["result"]["structuredContent"]["connected"], true, "{status}");
    let changed = notes.iter().any(|n| n["method"] == "notifications/tools/list_changed")
        || c.next().await["method"] == "notifications/tools/list_changed";
    assert!(changed, "no tools/list_changed from aislicer_status");
}

#[tokio::test]
async fn status_sends_list_changed_when_already_connected() {
    let (socket, token, _) = setup("connected").await;
    let mut c = Client::start(&socket, &token).await;
    // The resource read opens the connection, so the status call finds it open.
    let read = c.call(2, "resources/read", json!({"uri": "aislicer://project/state"})).await;
    assert!(read.get("error").is_none(), "{read}");
    status_sends_list_changed(&mut c, 3).await;
}

#[tokio::test]
async fn tools_changed_event_is_forwarded() {
    let (socket, token, _) = setup("changed").await;
    let mut c = Client::start(&socket, &token).await;
    c.call(2, "tools/list", json!({})).await;
    let (_, notes) = c.call_collect(3, "tools/call", json!({"name": "debug_tools_changed", "arguments": {}})).await;
    let seen = notes.iter().any(|n| n["method"] == "notifications/tools/list_changed")
        || c.next().await["method"] == "notifications/tools/list_changed";
    assert!(seen);
    assert_eq!(tool_names(&c.call(4, "tools/list", json!({})).await).len(), 7);
}

#[tokio::test]
async fn project_state_resource_is_read_from_the_core() {
    let (socket, token, _) = setup("resource").await;
    let mut c = Client::start(&socket, &token).await;
    let list = c.call(2, "resources/list", json!({})).await;
    assert_eq!(list["result"]["resources"][0]["uri"], "aislicer://project/state", "{list}");
    let read = c.call(3, "resources/read", json!({"uri": "aislicer://project/state"})).await;
    let contents = &read["result"]["contents"][0];
    assert_eq!(contents["mimeType"], "application/json", "{read}");
    let state: Value = serde_json::from_str(contents["text"].as_str().unwrap()).unwrap();
    assert_eq!(state["objects"][0]["object_id"], 7);
    let unknown = c.call(4, "resources/read", json!({"uri": "aislicer://nothing"})).await;
    assert!(unknown.get("error").is_some(), "{unknown}");
}

#[tokio::test]
async fn model_changes_notify_resource_subscribers_only() {
    let (socket, token, _) = setup("subscribe").await;
    let mut c = Client::start(&socket, &token).await;
    c.call(2, "tools/list", json!({})).await;
    let updated = |notes: &[Value]| notes.iter().any(|n| n["method"] == "notifications/resources/updated");

    // Not subscribed: no update. The tools/list reply proves the event was handled first.
    let (_, before) = c.call_collect(3, "tools/call", json!({"name": "debug_model_changed", "arguments": {}})).await;
    let (_, after) = c.call_collect(4, "tools/list", json!({})).await;
    assert!(!updated(&before) && !updated(&after), "update without a subscription");

    let sub = c.call(5, "resources/subscribe", json!({"uri": "aislicer://project/state"})).await;
    assert!(sub.get("error").is_none(), "{sub}");
    let (_, notes) = c.call_collect(6, "tools/call", json!({"name": "debug_model_changed", "arguments": {}})).await;
    let seen = updated(&notes) || c.next().await["method"] == "notifications/resources/updated";
    assert!(seen, "no notifications/resources/updated after a model change");
}

#[tokio::test]
async fn silent_core_times_out_instead_of_hanging() {
    let dir = temp_dir("silent");
    let socket = address(&dir);
    let token = dir.join("mcp_token");
    write_file(&token, TOKEN, 0o600);
    let mut listener = Listener::bind(&socket);
    tokio::spawn(async move {
        let mut held = Vec::new();
        while let Some(s) = listener.accept().await {
            held.push(s); // accept, never answer
        }
    });
    let mut c = Client::start(&socket, &token).await;
    c.send(json!({"jsonrpc": "2.0", "id": 2, "method": "tools/call",
        "params": {"name": "aislicer_status", "arguments": {}}}))
        .await;
    let line = timeout(Duration::from_secs(15), c.stdout.next_line()).await.expect("adapter hung");
    let res: Value = serde_json::from_str(&line.unwrap().unwrap()).unwrap();
    assert!(error_payload(&res)["error"].as_str().unwrap().contains("handshake"), "{res}");
}

#[tokio::test]
async fn wrong_token_is_refused() {
    let (socket, token, _) = setup("token").await;
    let bad = token.with_file_name("bad_token");
    write_file(&bad, "wrong", 0o600);
    let mut c = Client::start(&socket, &bad).await;
    let names = tool_names(&c.call(2, "tools/list", json!({})).await);
    assert!(!names.iter().any(|n| n == "debug_tools_changed"), "the core's list needs the token: {names:?}");
    assert!(names.iter().any(|n| n == "model_import"), "{names:?}");
    let call = c.call(3, "tools/call", json!({"name": "model_import", "arguments": {"paths": []}})).await;
    let err = error_payload(&call);
    assert!(err["message"].as_str().unwrap().contains("unauthorized"), "{call}");
    assert!(err["hint"].as_str().unwrap().starts_with("If ElegooSlicer AI is not running"), "it is running here: {call}");
}

#[tokio::test]
async fn bundled_tool_an_older_core_lacks_is_a_model_visible_error() {
    let (socket, token, _) = setup("older").await;
    let mut c = Client::start(&socket, &token).await;
    // In tools.json, but the mock core does not describe it.
    let call = c.call(2, "tools/call", json!({"name": "project_state", "arguments": {}})).await;
    assert!(error_payload(&call)["message"].as_str().unwrap().contains("has no tool project_state"), "{call}");
}

#[tokio::test]
async fn token_file_others_can_read_is_refused() {
    let (socket, token, _) = setup("perms").await;
    write_file(&token, TOKEN, 0o644);
    let mut c = Client::start(&socket, &token).await;
    let status = c.call(2, "tools/call", json!({"name": "aislicer_status", "arguments": {}})).await;
    let err = error_payload(&status);
    assert_eq!(err["connected"], false);
    assert!(err["error"].as_str().unwrap().contains(net::NOT_PRIVATE), "{status}");
}

// --- --http mode: the same adapter behind a loopback HTTP port -------------------------------

/// Starts `aislicer-mcp --http <addr>` and returns it with the address it reports.
async fn start_http(socket: &Path, token_file: &Path, addr: &str) -> (Child, String) {
    let mut child = Command::new(env!("CARGO_BIN_EXE_aislicer-mcp"))
        .args(["--http", addr])
        .env("AISLICER_SOCKET", socket)
        .env("AISLICER_TOKEN_FILE", token_file)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .kill_on_drop(true)
        .spawn()
        .unwrap();
    let mut err = BufReader::new(child.stderr.take().unwrap()).lines();
    let line = timeout(Duration::from_secs(10), err.next_line())
        .await
        .expect("no startup line")
        .unwrap()
        .unwrap();
    let url = line
        .split("serving MCP on http://")
        .nth(1)
        .unwrap_or_else(|| panic!("unexpected: {line}"));
    // Keep draining stderr so the adapter never blocks on a full pipe.
    tokio::spawn(async move { while let Ok(Some(_)) = err.next_line().await {} });
    (child, url.trim_end_matches("/mcp").to_owned())
}

/// One raw HTTP/1.1 POST to /mcp; returns the status code, the lower-cased headers and the body.
async fn post(addr: &str, headers: &[(&str, &str)], body: &Value) -> (u16, String, String) {
    let body = body.to_string();
    let mut req = format!(
        "POST /mcp HTTP/1.1\r\nHost: {addr}\r\nContent-Type: application/json\r\n\
         Accept: application/json, text/event-stream\r\nContent-Length: {}\r\nConnection: close\r\n",
        body.len()
    );
    for (k, v) in headers {
        req.push_str(&format!("{k}: {v}\r\n"));
    }
    req.push_str("\r\n");
    req.push_str(&body);
    let mut s = tokio::net::TcpStream::connect(addr).await.unwrap();
    s.write_all(req.as_bytes()).await.unwrap();
    // A POST's reply stream ends with its JSON-RPC reply, and Connection: close ends the socket.
    let mut out = Vec::new();
    timeout(
        Duration::from_secs(10),
        tokio::io::AsyncReadExt::read_to_end(&mut s, &mut out),
    )
    .await
    .expect("HTTP timed out")
    .unwrap();
    let text = String::from_utf8_lossy(&out).into_owned();
    let (head, body) = text.split_once("\r\n\r\n").unwrap_or((&text, ""));
    let status = head
        .split(' ')
        .nth(1)
        .and_then(|c| c.parse().ok())
        .unwrap_or(0);
    (status, head.to_ascii_lowercase(), body.to_owned())
}

fn init_body() -> Value {
    json!({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18",
        "capabilities": {}, "clientInfo": {"name": "test", "version": "0"}}})
}

#[tokio::test]
async fn http_refuses_missing_or_wrong_token_and_browser_origins() {
    let (socket, token, _) = setup("http-guard").await;
    let (_child, addr) = start_http(&socket, &token, "127.0.0.1:0").await;
    let bearer = format!("Bearer {TOKEN}");
    assert_eq!(post(&addr, &[], &init_body()).await.0, 401, "no token");
    assert_eq!(
        post(&addr, &[("Authorization", "Bearer nope")], &init_body())
            .await
            .0,
        401,
        "wrong token"
    );
    let (status, _, _) = post(
        &addr,
        &[
            ("Authorization", &bearer),
            ("Origin", "https://evil.example"),
        ],
        &init_body(),
    )
    .await;
    assert_eq!(status, 403, "a web page's Origin must be refused");
}

#[tokio::test]
async fn http_serves_the_core_tools_with_the_token() {
    let (socket, token, _) = setup("http-ok").await;
    let (_child, addr) = start_http(&socket, &token, "127.0.0.1:0").await;
    let bearer = format!("Bearer {TOKEN}");
    let (status, head, body) = post(&addr, &[("Authorization", &bearer)], &init_body()).await;
    assert_eq!(status, 200, "{head}\n{body}");
    assert!(body.contains("aislicer-mcp"), "{body}");
    let session = head
        .lines()
        .find_map(|l| l.strip_prefix("mcp-session-id:"))
        .map(str::trim)
        .expect("no session id")
        .to_owned();
    let mut h = vec![
        ("Authorization", bearer.as_str()),
        ("Mcp-Session-Id", session.as_str()),
        ("MCP-Protocol-Version", "2025-06-18"),
    ];
    post(
        &addr,
        &h,
        &json!({"jsonrpc": "2.0", "method": "notifications/initialized"}),
    )
    .await;
    let (status, _, body) = post(
        &addr,
        &h,
        &json!({"jsonrpc": "2.0", "id": 2, "method": "tools/list"}),
    )
    .await;
    assert_eq!(status, 200, "{body}");
    assert!(
        body.contains("model_import") && body.contains("aislicer_status"),
        "{body}"
    );
    h.retain(|(k, _)| *k != "Authorization");
    assert_eq!(
        post(
            &addr,
            &h,
            &json!({"jsonrpc": "2.0", "id": 3, "method": "tools/list"})
        )
        .await
        .0,
        401,
        "the session id alone is not enough"
    );
}

#[tokio::test]
async fn http_reports_a_port_in_use() {
    let (socket, token, _) = setup("http-busy").await;
    let busy = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = busy.local_addr().unwrap().to_string();
    let out = timeout(
        Duration::from_secs(10),
        Command::new(env!("CARGO_BIN_EXE_aislicer-mcp"))
            .args(["--http", &addr])
            .env("AISLICER_SOCKET", &socket)
            .env("AISLICER_TOKEN_FILE", &token)
            .output(),
    )
    .await
    .expect("adapter hung on a busy port")
    .unwrap();
    assert!(!out.status.success());
    assert!(
        String::from_utf8_lossy(&out.stderr).contains("cannot listen on"),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
}

#[tokio::test]
async fn http_only_on_loopback() {
    let out = Command::new(env!("CARGO_BIN_EXE_aislicer-mcp"))
        .args(["--http", "0.0.0.0:8765"])
        .output()
        .await
        .unwrap();
    assert_eq!(out.status.code(), Some(2));
    assert!(String::from_utf8_lossy(&out.stderr).contains("loopback"));
}

/// serverInfo and --version report the crate version; the .mcpb manifest must say the same.
#[test]
fn version_matches_the_mcpb_manifest() {
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../connector/manifest.json");
    let manifest: Value = serde_json::from_str(&std::fs::read_to_string(path).unwrap()).unwrap();
    assert_eq!(manifest["version"], env!("CARGO_PKG_VERSION"));
}
