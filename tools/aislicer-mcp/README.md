# aislicer-mcp

MCP server for ElegooSlicer AI (the AISlicer core), over stdio or (with `--http`) a local HTTP port. It owns no slicer logic: it lists the tools the running AISlicer core
describes, forwards calls, cancellations and progress over a Unix socket (a named pipe on Windows),
and returns results
(including rendered PNGs) to the MCP client. The core side is in `src/aislicer`.

Built on the official Rust MCP SDK (`rmcp`). Release binary: about 1.9 MB, about 3.5 MB peak memory,
one thread.

## Build and test

```bash
cargo build --release          # target/release/aislicer-mcp
cargo test                     # stdio and HTTP end-to-end tests against a mock core
cargo clippy --all-targets
```

After changing a tool in `src/aislicer/tools`, rewrite `tools.json` before building the adapter; the same
test fails while the file is out of date. It needs a build configured with `-DBUILD_TESTS=ON` (Git Bash):

```bash
AISLICER_UPDATE_TOOLS=1 ctest --test-dir build -C Release -R "bundled tool list"   # from the repository root
```

## Use with Claude Code

```bash
claude mcp add elegooslicer -- /path/to/aislicer-mcp
```

Start ElegooSlicer AI with MCP enabled (Preferences → General → Features → AI agent connection (MCP), or `AISLICER_MCP=1`). If the agent starts first,
the tools come from `tools.json` (the core's list at build time) and calls answer that the slicer has to
be started; once it runs, `aislicer_status` connects and refreshes the tool list.

## Use with Claude Desktop on Windows

Install the extension `ElegooSlicer-AI.mcpb` (made by `tools/connector/pack.ps1`, shipped next to the
program): see `docs/guide/mcp-connector.md`. Turn on MCP in ElegooSlicer AI (Preferences → General →
Features → AI agent connection (MCP)) and restart it.

The defaults below find the pipe and the token of the same Windows user, so no `env` block is
needed; the adapter refuses a pipe served by a process of another user.

## Add it to AI apps

```bash
aislicer-mcp --detect                 # AI apps found for this user, with their config file
aislicer-mcp --register codex         # adds this program as MCP server "elegooslicer"
aislicer-mcp --unregister codex       # removes that entry again
```

Apps: `claude-code`, `codex`, `antigravity`, `gemini`, `cursor`, `vscode`, `claude-desktop` (opens the
`.mcpb` next to the program). The Windows installer uses these; see `docs/guide/install.md`.

## HTTP mode

```bash
aislicer-mcp --http 127.0.0.1:8765     # serves MCP at http://127.0.0.1:8765/mcp
```

For clients that only take a URL. The slicer starts it itself when Preferences → General → Features
→ MCP HTTP port is not 0. It listens on loopback only, requires `Authorization: Bearer <token>` (the
token file below), and refuses requests that carry an `Origin` header (web pages) or a non-loopback
`Host`. It exits with an error when the port is taken.

## Configuration

| Variable | Default on Linux | Default on macOS | Default on Windows |
|---|---|---|---|
| `AISLICER_SOCKET` | `$XDG_RUNTIME_DIR/elegooslicerai/rpc.sock` | `~/Library/Application Support/ElegooSlicerAI/aislicer/rpc.sock` | `\\.\pipe\elegooslicerai-<user SID>` |
| `AISLICER_TOKEN_FILE` | `$XDG_CONFIG_HOME/ElegooSlicerAI/aislicer/mcp_token`, else `~/.config/ElegooSlicerAI/aislicer/mcp_token` | `~/Library/Application Support/ElegooSlicerAI/aislicer/mcp_token` | `%APPDATA%\ElegooSlicerAI\aislicer\mcp_token` |

Core tool names use dots (`model.import`); MCP names use underscores (`model_import`).
