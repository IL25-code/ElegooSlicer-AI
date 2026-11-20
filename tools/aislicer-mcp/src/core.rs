// SPDX-License-Identifier: AGPL-3.0-only
//! Client for the AISlicer core: newline-delimited JSON-RPC 2.0 over a Unix socket.
//! Wire contract: docs/plan/08-core-protocol.md.

use std::collections::HashMap;
use std::path::Path;
use std::sync::Arc;
use std::sync::Mutex as StdMutex;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};

use serde_json::{Map, Value, json};
use tokio::io::{AsyncBufReadExt, AsyncReadExt, AsyncWriteExt, BufReader};
use tokio::net::UnixStream;
use tokio::net::unix::{OwnedReadHalf, OwnedWriteHalf};
use tokio::sync::{Mutex, mpsc, oneshot};

pub const PROTOCOL: u64 = 1;
/// Largest accepted line (rendered PNGs travel base64-encoded).
pub const MAX_LINE: usize = 64 * 1024 * 1024;

/// A failure reported by the core (JSON-RPC error object) or by the connection.
#[derive(Debug, Clone)]
pub enum CallError {
    /// The core answered with a JSON-RPC error: a tool failure the agent should see.
    Rpc { code: i64, message: String, data: Option<Value> },
    /// No answer: socket closed, unreadable reply.
    Transport(String),
}

impl std::fmt::Display for CallError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            CallError::Rpc { code, message, .. } => write!(f, "core error {code}: {message}"),
            CallError::Transport(m) => write!(f, "AISlicer connection: {m}"),
        }
    }
}

pub type Reply = Result<Value, CallError>;

/// Effective uid of this process.
pub fn current_uid() -> u32 {
    // SAFETY: geteuid has no preconditions and cannot fail.
    unsafe { libc::geteuid() }
}

/// Reads the token from `path`, which must be a regular file (no symlink) owned by this user and
/// closed to group and others, as AISlicer creates it.
pub fn read_token(path: &Path) -> Result<String, CallError> {
    use std::io::Read;
    use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
    let err = |what: String| CallError::Transport(format!("token file {}: {what}", path.display()));
    let file = std::fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW)
        .open(path)
        .map_err(|e| err(format!("cannot read it: {e}")))?;
    let meta = file.metadata().map_err(|e| err(format!("cannot read it: {e}")))?;
    if !meta.is_file() || meta.uid() != current_uid() || meta.mode() & 0o077 != 0 {
        return Err(err("refusing it: it must be a file owned by this user with mode 0600".into()));
    }
    let mut token = String::new();
    file.take(1024).read_to_string(&mut token).map_err(|e| err(format!("cannot read it: {e}")))?;
    Ok(token.trim().to_owned())
}

/// Everything the core sends, in wire order. Replies travel the same channel as notifications so
/// the consumer delivers a call's progress notifications before its result.
pub enum Incoming {
    Notification { method: String, params: Value },
    Reply { to: oneshot::Sender<Reply>, reply: Reply },
}

pub struct Core {
    writer: Mutex<OwnedWriteHalf>,
    pending: StdMutex<HashMap<u64, oneshot::Sender<Reply>>>,
    next_id: AtomicU64,
    alive: AtomicBool,
}

impl Core {
    /// Connects, performs `rpc.hello`, and starts the reader task. All incoming messages go to
    /// `incoming` in wire order; its consumer must complete each `Incoming::Reply`.
    pub async fn connect(
        socket: &Path,
        token: &str,
        incoming: mpsc::UnboundedSender<Incoming>,
    ) -> Result<Arc<Core>, CallError> {
        let stream = UnixStream::connect(socket)
            .await
            .map_err(|e| CallError::Transport(format!("cannot connect to {}: {e}", socket.display())))?;
        // The token goes only to a server run by this user: another user may have bound the path first.
        let peer = stream
            .peer_cred()
            .map_err(|e| CallError::Transport(format!("cannot identify the server on {}: {e}", socket.display())))?;
        if peer.uid() != current_uid() {
            return Err(CallError::Transport(format!(
                "refusing {}: the server belongs to another user (uid {})",
                socket.display(),
                peer.uid()
            )));
        }
        let (read, write) = stream.into_split();
        let core = Arc::new(Core {
            writer: Mutex::new(write),
            pending: StdMutex::new(HashMap::new()),
            next_id: AtomicU64::new(1),
            alive: AtomicBool::new(true),
        });
        tokio::spawn(read_loop(core.clone(), BufReader::new(read), incoming));

        let hello = json!({
            "protocol": PROTOCOL,
            "token": token,
            "client": {"name": env!("CARGO_PKG_NAME"), "version": env!("CARGO_PKG_VERSION")},
        });
        let reply = core.request("rpc.hello", hello).await?;
        if reply.get("protocol").and_then(Value::as_u64) != Some(PROTOCOL) {
            return Err(CallError::Transport(format!("core speaks an unsupported protocol: {reply}")));
        }
        Ok(core)
    }

    pub fn is_alive(&self) -> bool {
        self.alive.load(Ordering::Acquire)
    }

    /// Sends a request; returns its id (for `cancel`) and the receiver of the reply.
    pub async fn start(&self, method: &str, params: Value) -> Result<(u64, oneshot::Receiver<Reply>), CallError> {
        if !self.is_alive() {
            return Err(CallError::Transport("connection closed".into()));
        }
        let id = self.next_id.fetch_add(1, Ordering::Relaxed);
        let (tx, rx) = oneshot::channel();
        self.pending.lock().unwrap().insert(id, tx);
        let msg = json!({"jsonrpc": "2.0", "id": id, "method": method, "params": params});
        if let Err(e) = self.send_line(&msg).await {
            self.pending.lock().unwrap().remove(&id);
            return Err(e);
        }
        Ok((id, rx))
    }

    pub async fn request(&self, method: &str, params: Value) -> Reply {
        let (_, rx) = self.start(method, params).await?;
        rx.await.unwrap_or_else(|_| Err(CallError::Transport("connection closed".into())))
    }

    /// Tells the core to abandon request `id` (`rpc.cancel` notification). Best effort.
    pub async fn cancel(&self, id: u64) {
        self.pending.lock().unwrap().remove(&id);
        let msg = json!({"jsonrpc": "2.0", "method": "rpc.cancel", "params": {"id": id}});
        let _ = self.send_line(&msg).await;
    }

    async fn send_line(&self, msg: &Value) -> Result<(), CallError> {
        let mut line = serde_json::to_vec(msg).map_err(|e| CallError::Transport(e.to_string()))?;
        line.push(b'\n');
        let mut w = self.writer.lock().await;
        w.write_all(&line).await.map_err(|e| {
            self.alive.store(false, Ordering::Release);
            CallError::Transport(format!("write failed: {e}"))
        })
    }

    fn fail_all(&self, why: &str) {
        self.alive.store(false, Ordering::Release);
        for (_, tx) in self.pending.lock().unwrap().drain() {
            let _ = tx.send(Err(CallError::Transport(why.to_owned())));
        }
    }
}

async fn read_loop(
    core: Arc<Core>,
    mut reader: BufReader<OwnedReadHalf>,
    incoming: mpsc::UnboundedSender<Incoming>,
) {
    let mut line = Vec::with_capacity(64 * 1024);
    loop {
        line.clear();
        // Bounded read: take() stops a runaway line from exhausting memory.
        let n = match (&mut reader).take(MAX_LINE as u64 + 1).read_until(b'\n', &mut line).await {
            Ok(0) => return core.fail_all("AISlicer closed the connection"),
            Ok(n) => n,
            Err(e) => return core.fail_all(&format!("read failed: {e}")),
        };
        if n > MAX_LINE {
            return core.fail_all("reply exceeds the 64 MiB line limit");
        }
        let Ok(Value::Object(mut msg)) = serde_json::from_slice::<Value>(&line) else {
            continue; // not a JSON object: ignore rather than kill the session
        };
        match msg.get("id").and_then(Value::as_u64) {
            Some(id) if !msg.contains_key("method") => {
                let reply = match msg.remove("error") {
                    Some(err) => Err(rpc_error(&err)),
                    None => Ok(msg.remove("result").unwrap_or(Value::Null)),
                };
                let to = core.pending.lock().unwrap().remove(&id);
                if let Some(to) = to {
                    let _ = incoming.send(Incoming::Reply { to, reply });
                }
            }
            _ => {
                if let Some(Value::String(method)) = msg.remove("method") {
                    let params = msg.remove("params").unwrap_or(Value::Object(Map::new()));
                    let _ = incoming.send(Incoming::Notification { method, params });
                }
            }
        }
    }
}

fn rpc_error(err: &Value) -> CallError {
    CallError::Rpc {
        code: err.get("code").and_then(Value::as_i64).unwrap_or(-32000),
        message: err.get("message").and_then(Value::as_str).unwrap_or("unknown error").to_owned(),
        data: err.get("data").cloned(),
    }
}
