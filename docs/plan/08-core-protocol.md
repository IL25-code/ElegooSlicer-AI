# 08 Core protocol (adapter <-> AISlicer)

The contract between the Rust adapter `aislicer-mcp` and the C++ core inside AISlicer. Version 1.
Both sides are built from this document; the adapter is tested against a mock core that implements
it.

## Transport

- Unix domain stream socket. Path: `$AISLICER_SOCKET`, else `$XDG_RUNTIME_DIR/aislicer/rpc.sock`.
  The core creates the directory with mode 0700 and the socket with mode 0600 and checks the peer
  UID with `SO_PEERCRED`.
- Messages are JSON-RPC 2.0 objects, UTF-8, one per line (`\n`-terminated, no embedded newlines).
  Maximum line length 64 MiB (rendered images).
- Requests from both sides carry an `id`; ids are unique per direction. Notifications have no `id`.

## Handshake

The first message on a connection must be `rpc.hello`; anything else closes the connection.

```json
{"jsonrpc":"2.0","id":1,"method":"rpc.hello",
 "params":{"protocol":1,"token":"<contents of the token file>","client":{"name":"aislicer-mcp","version":"0.1.0"}}}
```

```json
{"jsonrpc":"2.0","id":1,"result":{"protocol":1,"server":{"name":"AISlicer","version":"2.6.0-dev"}}}
```

Token file: `$AISLICER_TOKEN_FILE`, else `$XDG_CONFIG_HOME/AISlicer/aislicer/mcp_token`
(`~/.config/AISlicer/aislicer/mcp_token`). Wrong token: error `-32001`, connection closed.
Unsupported protocol: error `-32002` with `data.supported: [1]`.

## Discovery

`rpc.describe` (no params) returns:

```json
{"tools":[{
   "name":"model.import",
   "title":"Import model files",
   "description":"...",
   "input_schema":{"type":"object","properties":{}},
   "output_schema":{"type":"object"},
   "read_only":false, "destructive":false, "idempotent":false
 }]}
```

Tool names use `[a-z0-9_.]`. The adapter exposes them to MCP with `.` replaced by `_`
(`model.import` becomes `model_import`), because some MCP clients reject dots in tool names.
`output_schema` is optional.

## Tool calls

A tool call is a request whose `method` is the tool name and whose `params` is the argument object.
Optional `params._meta.progress_token` (string or number) asks for progress notifications.

Success result:

```json
{"content":{...tool-specific JSON...},
 "images":[{"mime":"image/png","data":"<base64>"}],
 "diagnostics":[{"kind":"prompt","message":"...","answer":"no"}]}
```

`images` and `diagnostics` are optional. The adapter turns `content` into MCP structured content plus
one text block, and each image into an MCP image block.

Failure: a JSON-RPC error.

```json
{"code":-32000,"message":"Unknown print preset setting \"layer_hight\"",
 "data":{"aislicer_code":"INVALID_ARGUMENT","details":{},"diagnostics":[]}}
```

`aislicer_code` values are listed in 02-architecture.md §7. The adapter returns tool failures to the
MCP client as a tool result with `isError: true` (so the model can read and react to them). Connection
failures (AISlicer not running, socket closed, handshake timeout after 10 s) are also `isError`
results. Only an unknown tool name is an MCP protocol error. Error results carry the payload as JSON
text only, never `structuredContent`, because that could violate the tool's output schema.

## Cancellation

`rpc.cancel` notification from the adapter: `{"id": <request id>}`. The core sets the call's cancel
token and answers the original request with `CANCELLED` if it had not finished.

## Notifications from the core

| Method | Params |
|---|---|
| `progress` | `{progress_token, progress, total?, message?}` |
| `event` | `{kind, data}`; kinds: `tools.changed`, `model.changed`, `presets.changed`, `slice.progress`, `slice.completed`, `export.finished`, `upload.progress` |
| `log` | `{level: "debug"|"info"|"warning"|"error", message}` |

The adapter forwards `progress` as MCP progress notifications (delivered before the call's result), writes `log` to its stderr (MCP logging is deprecated), and
reacts to `tools.changed` by re-running `rpc.describe` and sending `notifications/tools/list_changed`.
`model.changed` (`{snapshot}`, the topmost undo step's name) and `presets.changed` (`{printer,
print}`) become `notifications/resources/updated` for `aislicer://project/state` to the clients
that subscribed to it.
