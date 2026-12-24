// SPDX-License-Identifier: AGPL-3.0-only
//! aislicer-mcp: MCP server (stdio, or local HTTP with --http) that forwards to a running AISlicer.
//! Design: docs/plan/02-architecture.md §4, wire contract: docs/plan/08-core-protocol.md.

mod adapter;
mod clients;
mod core;
mod http;
mod knowledge;
#[cfg(windows)]
mod win;

use std::process::ExitCode;

#[cfg(unix)]
const USAGE: &str = "\
aislicer-mcp: MCP (stdio) adapter for AISlicer

Usage: aislicer-mcp [--http 127.0.0.1:<port> | --version | --help]
       aislicer-mcp --detect | --register <app> | --unregister <app>

Speaks MCP on stdin/stdout and forwards tool calls to AISlicer over a Unix socket.
With --http it serves MCP at http://127.0.0.1:<port>/mcp instead; clients send the
header Authorization: Bearer <token> with the token from the token file below.
Environment:
  AISLICER_SOCKET      core socket (default $XDG_RUNTIME_DIR/elegooslicerai/rpc.sock)
  AISLICER_TOKEN_FILE  auth token file (default ~/.config/ElegooSlicerAI/aislicer/mcp_token)
On macOS both are in ~/Library/Application Support/ElegooSlicerAI/aislicer by default.

--detect lists the AI apps found for this user; --register adds this program as MCP server
elegooslicer to an app's user config, --unregister removes it (the old file is kept as
<file>.elegooslicer-ai.bak). Apps: claude-code, codex, antigravity, gemini, cursor, vscode.
";

#[cfg(windows)]
const USAGE: &str = r"aislicer-mcp: MCP (stdio) adapter for AISlicer

Usage: aislicer-mcp [--http 127.0.0.1:<port> | --version | --help]
       aislicer-mcp --detect | --register <app> | --unregister <app>

Speaks MCP on stdin/stdout and forwards tool calls to AISlicer over a named pipe.
With --http it serves MCP at http://127.0.0.1:<port>/mcp instead; clients send the
header Authorization: Bearer <token> with the token from the token file below.
Environment:
  AISLICER_SOCKET      core pipe (default \\.\pipe\elegooslicerai-<your user SID>)
  AISLICER_TOKEN_FILE  auth token file (default %APPDATA%\ElegooSlicerAI\aislicer\mcp_token)

--detect lists the AI apps found for this user; --register adds this program as MCP server
elegooslicer to an app's user config, --unregister removes it (the old file is kept as
<file>.elegooslicer-ai.bak). Apps: claude-code, codex, antigravity, gemini, cursor, vscode,
claude-desktop (--register opens ElegooSlicer-AI.mcpb next to this program in Claude Desktop,
which asks to install it; remove it there under Settings > Extensions).
";

/// --detect / --register / --unregister. Exit 0 done, 1 failed, 2 usage, 3 skipped because this
/// runs as another user than the one signed in (an installer elevated with someone else's account).
fn ai_apps(cmd: &str, id: Option<&str>) -> ExitCode {
    #[cfg(windows)]
    if let Some(why) = win::other_user_than_signed_in() {
        println!("AI apps skipped: {why}");
        return ExitCode::from(3);
    }
    let paths = match clients::Paths::from_env() {
        Ok(p) => p,
        Err(e) => {
            println!("aislicer-mcp: {e}");
            return ExitCode::FAILURE;
        }
    };
    let exe = std::env::current_exe().unwrap_or_default();
    let outcome = match (cmd, id) {
        ("--detect", _) => {
            for (c, file) in clients::detect(&paths) {
                println!("{}\t{}\t{}", c.id, c.label, file.display());
            }
            #[cfg(windows)]
            if win::mcpb_registered() {
                println!("claude-desktop\tClaude Desktop\t.mcpb extension");
            }
            Ok(String::new())
        }
        #[cfg(windows)]
        ("--register", Some("claude-desktop")) => win::open_mcpb(&exe.with_file_name("ElegooSlicer-AI.mcpb")),
        ("--unregister", Some("claude-desktop")) => {
            Ok("Claude Desktop: remove ElegooSlicer AI under Settings > Extensions".to_string())
        }
        (_, Some(id)) => match clients::find(id) {
            Some(c) if cmd == "--register" => c.register(&paths, &exe),
            Some(c) => c.unregister(&paths),
            None => {
                eprint!("unknown app {id}\n\n{USAGE}");
                return ExitCode::from(2);
            }
        },
        _ => unreachable!("checked by the caller"),
    };
    match outcome {
        Ok(msg) => {
            if !msg.is_empty() {
                println!("{msg}");
            }
            ExitCode::SUCCESS
        }
        Err(e) => {
            println!("aislicer-mcp: {e}"); // stdout: the installer shows it in its log
            ExitCode::FAILURE
        }
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut http = None;
    match args.first().map(String::as_str) {
        Some("--http") if args.len() == 2 => match http::parse_addr(&args[1]) {
            Ok(addr) => http = Some(addr),
            Err(e) => {
                eprintln!("aislicer-mcp: {e}");
                return ExitCode::from(2);
            }
        },
        Some("--version" | "-V") => {
            println!("{} {}", env!("CARGO_PKG_NAME"), env!("CARGO_PKG_VERSION"));
            return ExitCode::SUCCESS;
        }
        Some("--help" | "-h") => {
            print!("{USAGE}");
            return ExitCode::SUCCESS;
        }
        Some(cmd @ ("--detect" | "--register" | "--unregister")) if args.len() == 1 + usize::from(cmd != "--detect") => {
            return ai_apps(cmd, args.get(1).map(String::as_str));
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
        if let Some(addr) = http {
            return http::serve(addr, cfg).await;
        }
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
