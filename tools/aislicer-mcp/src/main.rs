// SPDX-License-Identifier: AGPL-3.0-only
//! aislicer-mcp: stdio MCP server that forwards to a running AISlicer.
//! Design: docs/plan/02-architecture.md §4, wire contract: docs/plan/08-core-protocol.md.

mod adapter;
mod core;
mod knowledge;
#[cfg(windows)]
mod win;

use std::process::ExitCode;

#[cfg(unix)]
const USAGE: &str = "\
aislicer-mcp: MCP (stdio) adapter for AISlicer

Usage: aislicer-mcp [--version | --help]

Speaks MCP on stdin/stdout and forwards tool calls to AISlicer over a Unix socket.
Environment:
  AISLICER_SOCKET      core socket (default $XDG_RUNTIME_DIR/elegooslicerai/rpc.sock)
  AISLICER_TOKEN_FILE  auth token file (default ~/.config/ElegooSlicerAI/aislicer/mcp_token)
";

#[cfg(windows)]
const USAGE: &str = r"aislicer-mcp: MCP (stdio) adapter for AISlicer

Usage: aislicer-mcp [--version | --help]

Speaks MCP on stdin/stdout and forwards tool calls to AISlicer over a named pipe.
Environment:
  AISLICER_SOCKET      core pipe (default \\.\pipe\elegooslicerai-<your user SID>)
  AISLICER_TOKEN_FILE  auth token file (default %APPDATA%\ElegooSlicerAI\aislicer\mcp_token)
";

fn main() -> ExitCode {
    match std::env::args().nth(1).as_deref() {
        Some("--version" | "-V") => {
            println!("{} {}", env!("CARGO_PKG_NAME"), env!("CARGO_PKG_VERSION"));
            return ExitCode::SUCCESS;
        }
        Some("--help" | "-h") => {
            print!("{USAGE}");
            return ExitCode::SUCCESS;
        }
        Some(other) => {
            eprint!("unknown argument {other}\n\n{USAGE}");
            return ExitCode::from(2);
        }
        None => {}
    }
    let cfg = match adapter::Config::from_env() {
        Ok(c) => c,
        Err(e) => {
            eprintln!("aislicer-mcp: {e}");
            return ExitCode::from(2);
        }
    };
    // One thread is plenty: all work is I/O-bound forwarding.
    let rt = match tokio::runtime::Builder::new_current_thread().enable_io().enable_time().build() {
        Ok(rt) => rt,
        Err(e) => {
            eprintln!("aislicer-mcp: cannot start runtime: {e}");
            return ExitCode::FAILURE;
        }
    };
    let outcome = rt.block_on(async move {
        let service = rmcp::serve_server(adapter::Adapter::new(cfg), (tokio::io::stdin(), tokio::io::stdout()))
            .await
            .map_err(|e| e.to_string())?;
        service.waiting().await.map_err(|e| e.to_string())?;
        Ok::<(), String>(())
    });
    match outcome {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("aislicer-mcp: {e}");
            ExitCode::FAILURE
        }
    }
}
