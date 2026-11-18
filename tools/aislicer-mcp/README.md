# aislicer-mcp

Stdio MCP server for AISlicer. It owns no slicer logic: it lists the tools the running AISlicer core
describes, forwards calls, cancellations and progress over a Unix socket, and returns results
(including rendered PNGs) to the MCP client. Wire contract: `docs/plan/08-core-protocol.md`.

Built on the official Rust MCP SDK (`rmcp`). Release binary: about 1.9 MB, about 3.5 MB peak memory,
one thread.

## Build and test

```bash
cargo build --release          # target/release/aislicer-mcp
cargo test                     # stdio end-to-end tests against a mock core
cargo clippy --all-targets
```

## Use with Claude Code

```bash
claude mcp add aislicer -- /path/to/aislicer-mcp
```

Start AISlicer with MCP enabled (`AISLICER_MCP=1`). If the agent starts first, only
`aislicer_status` is listed; calling it connects and refreshes the tool list.

## Configuration

| Variable | Default |
|---|---|
| `AISLICER_SOCKET` | `$XDG_RUNTIME_DIR/aislicer/rpc.sock` |
| `AISLICER_TOKEN_FILE` | `$XDG_CONFIG_HOME/AISlicer/aislicer/mcp_token`, else `~/.config/AISlicer/aislicer/mcp_token` |

Core tool names use dots (`model.import`); MCP names use underscores (`model_import`).
