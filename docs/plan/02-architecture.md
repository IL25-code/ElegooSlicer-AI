# 02 Architecture

Pinned to upstream `3838002`.

## 0. Shape at a glance

```
 AI agent (Claude Code, etc.)
      │  MCP over stdio                 (option b, decided)
      ▼
 aislicer-mcp adapter (Rust, official rmcp SDK, one 1.9 MB binary; see DECISIONS.md)
      │  JSON-RPC 2.0 over Unix socket  $XDG_RUNTIME_DIR/aislicer/rpc.sock (0600)
      ▼
 ┌──────────────────────────── AISlicer process ─────────────────────────────┐
 │ RpcServer thread (Boost.Asio)                                              │
 │   auth ─► ActionRegistry::lookup(name) ─► validate input against schema    │
 │          ─► Dispatcher::run_on_ui(fn, timeout)  (CallAfter + future)       │
 │                                   │                                        │
 │ UI thread ◄───────────────────────┘                                        │
 │   AutomationScope (prompt policy, TakeSnapshot, error capture)             │
 │   ─► existing Plater / Tab / ObjectList / PartPlateList / PrintHost code   │
 │                                                                            │
 │ EventHub: binds EVT_PROCESS_COMPLETED, EVT_SLICING_UPDATE, model-changed   │
 │   ─► wakes waiters on the RPC thread, queues notifications                 │
 └────────────────────────────────────────────────────────────────────────────┘
```

All AISlicer code lives in a new directory `src/aislicer/` (CMake target `aislicer_core`, linked into
the GUI library). Upstream files get small hooks only; the complete list is in section 10.

## 1. Action layer

### 1.1 What an action is

```cpp
namespace AISlicer {
struct ActionContext {            // filled by the dispatcher
    PromptPolicy   prompts;       // how to answer dialogs during this call
    CancelToken    cancel;        // set when the client cancels or times out
    std::vector<Diagnostic> diagnostics; // warnings captured during the call
};

struct ActionDef {
    std::string     name;          // "model.import", stable, versioned by schema
    nlohmann::json  input_schema;  // JSON Schema draft 2020-12
    nlohmann::json  output_schema;
    bool            mutating;      // read-only tools never take snapshots
    std::string     snapshot_name; // "" = no snapshot (read-only, or not undoable)
    ThreadAffinity  affinity;      // UiThread (default) | AnyThread (pure reads of immutable data)
    std::chrono::milliseconds default_timeout;
    std::function<nlohmann::json(const nlohmann::json& in, ActionContext&)> run;
};
}
```

`nlohmann::json` is already a dependency (`deps_src/nlohmann`, used by `ActionRegistry.hpp`).

### 1.2 One layer for GUI and MCP: two options

The brief asks that the GUI and MCP call one action layer "so behavior never diverges", and also that
upstream diffs stay small. Rerouting every GUI handler through the new registry contradicts the second
goal, so this is a decision for you.

- **Option A, shared callee (recommended).** An action contains no slicer logic. It translates JSON to
  arguments, sets up the `AutomationScope`, and calls the same function the GUI handler calls:
  `Plater::load_files`, `Tab::apply_preset_config_values`, `Plater::reslice`,
  `BackgroundSlicingProcess::schedule_export`, and so on. Behaviour cannot diverge below that call. The
  only divergence possible is in the thin GUI handler above it (for example a file dialog), and that is
  exactly the part MCP replaces with arguments. Upstream diff: none for this purpose.
- **Option B, GUI routed through the registry.** Menu items, toolbar buttons and shortcuts call
  `ActionRegistry::run("model.import", json)`. Stronger guarantee, but it touches hundreds of upstream
  handler sites in `MainFrame.cpp`, `Plater.cpp` and `GUI_ObjectList.cpp`, and every upstream merge
  will conflict there.

Rule under option A: when an action needs logic that only exists inside a GUI handler (not in a
callable function), we extract it into a function in a small upstream-side patch, have the GUI handler
call it, and call it from the action. Each such extraction is listed in `docs/plan/upstream-hooks.md`
(to be created in M1) so merges know where to look.

### 1.3 Schema generation for settings

`settings.*` tools do not hard-code options. At startup the registry walks `print_config_def` and
builds one JSON Schema fragment per option from `ConfigOptionDef` (`Config.hpp:2315`):

| ConfigOptionType | JSON Schema |
|---|---|
| `coFloat`, `coInt` | `number`/`integer` with `minimum`/`maximum` from `min`/`max` |
| `coPercent`, `coFloatOrPercent` | string matching `^-?\d+(\.\d+)?%?$` (Orca's own serialization) |
| `coBool` | boolean |
| `coString` | string (multiline flag passed through) |
| `coEnum` | string `enum` from `enum_values`, `x-enum-labels` from `enum_labels` |
| vector types (`coFloats`, `coInts`, `coBools`, `coStrings`, `coPercents`, `coPoints`) | array of the element type; for filament/extruder vectors, index = slot |
| `coPoint`, `coPoint3` | array of 2 or 3 numbers |

Fields read from `ConfigOptionDef` (`Config.hpp:2315` onwards): `opt_key`, `type`, `nullable`,
`label`, `full_label`, `category`, `tooltip`, `sidetext` (unit), `cli`, `multiline`, `is_code`,
`readonly`, `max_literal`, `mode` (simple/advanced/develop), `enum_values`, `enum_labels`,
`default_value`, and `min`/`max` (floats defaulting to `-FLT_MAX`/`FLT_MAX`, around `Config.hpp:2601`;
emitted only when set). The owning preset type comes from `preset_type_options`.
`PrintConfig.cpp` registers 1,021 definitions at the pinned commit (count of `this->add(` calls,
including CLI-only options, which are excluded from the settings tools). Values
are always written through Orca's string deserializer (`set_deserialize_strict`) so the MCP surface
accepts exactly what the GUI accepts.

## 2. Registry and discovery

- `tools/list` returns one MCP tool per action (catalog in 03-tool-catalog.md).
- Settings are not one tool per option (there are about 1,000). They are discovered through
  `settings.search` and `settings.describe` and written through `settings.set` with a batch of
  key/value pairs.
- MCP resources expose read-only documents: `aislicer://settings/schema` (full generated schema),
  `aislicer://project/state` (object tree, plates, presets), `aislicer://slice/result/{plate}`.
  The slicing knowledge base (`aislicer://knowledge`, from orcaslicer-mcp) is compiled into the
  adapter and served by it alone, so it needs no core and no file access (03-tool-catalog.md).

## 3. Threading model

### 3.1 Threads

| Thread | Owns | Never does |
|---|---|---|
| UI thread (wx main) | Plater, Model, Selection, Tabs, PresetBundle, GL contexts, PartPlateList | blocks waiting for the RPC thread |
| RPC thread (one Asio `io_context`) | sockets, auth, JSON parsing, schema validation, waiting on futures and condition variables | touches Plater, Model or presets |
| Slicing worker (`BackgroundSlicingProcess`) | Print, G-code generation | is waited on from the UI thread by AISlicer code |
| Plater worker (Jobs: arrange, orient, fill bed) | job state | |

### 3.2 Dispatch

`Dispatcher::run_on_ui(fn, timeout)` reuses the pattern of `PluginHostUi::run_on_ui_thread`
(`src/slic3r/plugin/host/PluginHostUi.cpp`, file-local `run_on_ui_blocking`): create a
`std::promise`, post with `wxGetApp().CallAfter`, wait on the future from the RPC thread with
`wait_for(timeout)`. Differences from the upstream helper:

- It is only ever called from the RPC thread, never the UI thread (asserted).
- It waits with a timeout. On timeout the client gets `TIMEOUT`, the `CancelToken` is set, and the
  callable, if it has not started, returns immediately when it runs. Work already running on the UI
  thread cannot be interrupted, so its result is discarded and logged.
- No GIL is involved (transport option b or a).

### 3.3 Serialization and re-entrancy

- **One mutating action at a time.** The dispatcher keeps a FIFO queue; a mutating call waits for the
  previous one to finish. Read-only calls may run between mutating calls but not during one.
- **Nested event loops.** Any modal dialog, progress dialog (`ProgressDialog` with `wxPD_APP_MODAL`,
  for example `Plater.cpp:9059`) or `wxYield` runs a nested event loop, which would execute the next
  queued `CallAfter` in the middle of the current action. The dispatcher therefore posts only one
  callable at a time and posts the next one only after the previous future resolves. A re-entrancy
  guard asserts in debug builds if an action body is entered while another is on the stack.
- **Long operations are split.** Slicing, arrange, orient and uploads start on the UI thread and
  return. Waiting happens on the RPC thread on a condition variable that the EventHub signals from
  its UI-thread event handler. The UI thread is never blocked waiting for the slicing worker by
  AISlicer code; upstream already documents that `BackgroundSlicingProcess::stop()` parks the UI
  thread and that UI calls from the slicing worker can deadlock
  (`docs/HLSD/python-plugin-async-bridge.md`, "Slicing hooks").
- **Timeouts.** Default 30 s for normal actions, 10 min for `slice.wait`, 2 min for import, 5 min for
  upload. Every tool accepts `timeout_ms` capped by a server maximum.

### 3.4 Headless (no window) mode: options

`GUI_App` creates the `MainFrame` and `Plater` as part of start-up, many actions need the 3D canvas
(thumbnails, 3MF export renders thumbnails: see the guard in `PluginHostApp.cpp`, `export_3mf_copy`),
and Plater code assumes a window parent for dialogs.

- **v1 recommendation: no true headless mode.** The app always runs with its normal window. For
  automated tests and CI it runs under Xvfb with Mesa llvmpipe. A user can minimise it; it works.
- **Later option: hidden window.** A `--aislicer-hidden` flag that creates the frame but never shows
  it. GL contexts on GTK need a realised window, so this needs a spike (offscreen `GtkWindow` or an
  EGL pbuffer). Not v1.
- **Not planned: a libslic3r-only server.** That is the CLI pipeline again and loses Plater
  semantics (plates, object list, painting, undo).

## 4. Transport

Three options were evaluated. The brief named (a) and (b); upstream's Python runtime makes (c)
possible.

| | (a) MCP Streamable HTTP in-process | (b) Local JSON-RPC + stdio MCP adapter | (c) MCP server as an embedded Python plugin |
|---|---|---|---|
| MCP protocol code | Hand-written C++. There is no official C++ SDK: the `modelcontextprotocol` GitHub organisation has TypeScript, Python, Kotlin, Java, Swift, Rust, Ruby, C#, Go and PHP SDKs (checked 2026-11-18). Needed: JSON-RPC, sessions, `Mcp-Session-Id`, SSE streaming, protocol version negotiation, content types for images | Official Python SDK in the adapter; C++ only speaks plain JSON-RPC | Official Python SDK inside Orca's interpreter |
| Upstream MCP spec churn | Absorbed by our C++ | Absorbed by an SDK version bump | Absorbed by an SDK version bump |
| Auth | Bearer token + `Host`/`Origin` checks against DNS rebinding | Unix socket with mode 0600 in `$XDG_RUNTIME_DIR` (kernel enforces same-user) plus a token for defence in depth | Same as (a) if it listens on TCP |
| Network exposure | TCP port on 127.0.0.1; any local process or browser page can reach it | No TCP port at all | TCP port |
| Agent config | `{"type":"http","url":...,"headers":{"Authorization":...}}` | `{"command":"aislicer-mcp"}`; the adapter can start AISlicer if not running | like (a) |
| Process count | 1 | 2 (adapter is tiny) | 1 |
| Threading | C++ only | C++ only | Every call crosses the GIL; plugin Script workers are per-invocation (`ScriptAsyncRuntime`, `PluginManager.hpp`), not a long-running server; the audit hook (`plugin-permissions.md`) would have to grant socket and file access |
| Coupling to upstream | Low | Low | High: depends on `orca.host`, which exposes mostly read-only model bindings (`PluginHostModel.cpp`) and changes with upstream; we would extend those bindings in upstream files |
| Testability | Test client must speak MCP over HTTP | JSON-RPC core is testable with a 20-line client; adapter tested separately with the SDK's test client | Needs the plugin runtime up |

**Decided: (b), with the adapter written in Rust on `rmcp` instead of Python (DECISIONS.md #1-#3).
The Python reasoning below still explains why (b) won; the Rust adapter removes the runtime question
entirely.** Original recommendation: **(b).** It keeps the C++ side small and stable (a typed JSON-RPC core that also
serves as the test surface), moves all MCP protocol work to the official SDK, and removes the TCP
attack surface entirely. AISlicer already ships Python (`deps/python3`; the interpreter locates its
standalone executable with `PythonInterpreter::bundled_python_executable()`,
`src/slic3r/plugin/PythonInterpreter.cpp:446`) and `uv` (`CMakeLists.txt:127-209`), so the adapter
needs no new runtime on the user's machine. Whether the bundled Python can install the MCP SDK
offline or needs `uv` to fetch it on first run is checked in M1. The adapter generates its MCP tool list from the core's `rpc.describe`, so a new
action needs no adapter change.

The core also offers an optional TCP listener on 127.0.0.1 with token auth (off by default) for
agents on platforms without Unix sockets. If you choose (a) instead, the action layer, dispatcher,
prompt policy and tool catalog are unchanged; only the transport module differs.

## 5. Prompt policy (modal dialogs)

There are 622 `ShowModal` calls in `src/slic3r/GUI/*.cpp` (97 in `Plater.cpp`) and about 20 in the
import path alone (`Plater::priv::load_files`, `Plater.cpp:9059-10444`). Patching each site is not
viable for a fork.

**Two kinds of dialog.** A hook that skips a dialog can only supply the dialog's return code. That is
enough for most prompts, but not for dialogs whose caller reads state from the dialog object after
`ShowModal` returns:

| Kind | Examples | Handling |
|---|---|---|
| Return-code dialogs | Orca `MessageDialog`/`RichMessageDialog` yes/no/ok prompts in `load_files`; STEP mesh dialog at `Plater.cpp:9185` (the caller only checks `!= wxID_OK` and then uses `options->linear_deflection` etc. it already holds) | Answered by the hook (below) |
| Return-code dialogs with getters | STEP mesh dialog at `Plater.cpp:10071` (reads `get_linear_deflection()` etc. from the dialog constructed with the current values) | Answered by the hook; the getters return the constructor defaults because the dialog never runs. Verified in the M0 spike. |
| Data-carrying dialogs | `UnsavedChangesDialog`: its result is `m_exit_action` read through `save_preset()`, `transfer_changes()`, `discard()` (`UnsavedChangesDialog.hpp:326,412-414`), reached from `Tab::select_preset` via `may_discard_current_dirty_preset` (`Tab.cpp:7609`); file dialogs (`wxFileDialog` path); save-preset name dialog | Never reached by actions. The action does the dialog's job before calling the function: `presets.select` resolves the dirty preset itself (discard, or transfer by an extracted helper from the Tab transfer path) so `select_preset` finds nothing dirty; save and export take paths and names as arguments and call the function below the dialog. If one is reached anyway, the hook cancels it and reports `PROMPT_UNHANDLED`. |

**Mechanism: `wxModalDialogHook`.** wxWidgets (3.0 and later; Orca pins a 3.3 fork,
`deps/wxWidgets/wxWidgets.cmake:46-47`) calls registered hooks from `ShowModal` before showing any
modal dialog; a hook can return an id to skip the dialog and make `ShowModal` return that id. AISlicer
registers one hook. Outside an `AutomationScope` it returns `wxID_NONE` (dialog shown normally).
Inside a scope it:

1. Classifies the dialog: Orca `MsgDialog`/`MessageDialog`/`RichMessageDialog` (`MsgDialog.hpp:168,
   187`), file dialogs, and other dialogs.
2. Extracts title and message text (`MsgDialog` content; other dialogs: title only).
3. Looks the message up in a rule table keyed by stable substrings or the translation msgid, and
   returns the configured answer (for example "load as single object" = No unless the tool argument
   says otherwise).
4. Records a `Diagnostic` with the text and the chosen answer, returned in the tool result.
5. Unknown dialogs inside a scope get the safe default (Cancel/No) and a `PROMPT_UNHANDLED`
   diagnostic, so new upstream prompts never block an agent and never silently say yes.

Safety-relevant prompts are never auto-accepted: the 3MF "modified G-code in presets" and "customized
preset" confirmations (`Plater.cpp:9831-9846`) default to decline and surface as
`CONFIRMATION_REQUIRED` unless the call passed `trust_project_gcode: true`, which itself requires a
human confirmation (section 6).

**M0 spike must verify** that the pinned wx fork fires the hook for `wxDialog::ShowModal`, for
Orca's `DPIDialog`-derived dialogs, and for GTK native `wxMessageDialog`/`wxFileDialog`. Fallback if it
does not: one override of `ShowModal` in `MsgDialog` (`MsgDialog.hpp`), which covers most prompts.

Non-modal progress dialogs (`ProgressDialog`) are left alone; they do not block.

## 6. Security and auth

- **Transport.** Unix socket at `$XDG_RUNTIME_DIR/aislicer/rpc.sock`, directory 0700, socket 0600,
  peer UID checked with `SO_PEERCRED`. On Windows a named pipe, `\\.\pipe\aislicer-<user SID>`,
  stands in for the socket (DECISIONS.md #16): a DACL that names only the user replaces the 0600
  mode, `PIPE_REJECT_REMOTE_CLIENTS` keeps it off the network, `FILE_FLAG_FIRST_PIPE_INSTANCE`
  makes the core refuse to start when another process holds the name (squatting), and the peer
  UID check becomes the user SID of the client process (`GetNamedPipeClientProcessId`, then its
  token). The Win32 security calls live in `src/aislicer/WinSecurity.*`. Optional TCP listener binds `127.0.0.1` only (never
  `tcp::v4()` any-address, which is what upstream `HttpServer` does), checks `Host` is
  `127.0.0.1:<port>` or `localhost:<port>`, rejects any `Origin` header, and requires
  `Authorization: Bearer <token>`.
- **Token.** 256-bit random, generated on first start, stored in `<datadir>/aislicer/mcp_token`
  with mode 0600 (on Windows `%APPDATA%\AISlicer\aislicer\mcp_token`, file and folder with a
  protected DACL that names the user only; an existing one must be owned by the user, grant no
  other account anything, and be no reparse point). Compared in constant time. Never logged, never in the repo (`.gitignore` rules in
  07-repo-and-branding.md). To rotate it, close AISlicer and delete the file; the next start
  creates a new one (`load_or_create_token`). A rotate button in the preferences is not built yet.
- **Kill switch.** MCP is off unless AISlicer starts with the environment variable
  `AISLICER_MCP=1` (an environment variable avoids adding a CLI option to upstream's option table in
  `PrintConfig.cpp`). Not built yet: a preferences switch, a status icon that shows when an agent
  is connected, and a menu item that disconnects all clients.
- **Filesystem.** Read paths (import) and write paths (export, save) are checked against an allowlist
  of roots (default: the user's home, minus dot-directories and the AISlicer data dir). Paths are
  canonicalised before the check, which resolves symlinks and, on Windows, junctions. Overwrites
  require `overwrite: true`. On Windows the home is `%USERPROFILE%` unless `HOME` is set, `AppData`
  below it is closed like a dot-directory, names compare case-insensitively, `\\?\` prefixes are
  removed and 8.3 short names (`HIDDEN~1`) spelled out before the check, and network and device
  paths (`\\server\share`, `\\?\UNC\`, `\\.\`), device names in any folder and with any extension
  (`NUL`, `CON`, `COM1.gcode`) and alternate data streams (a colon after the drive letter) are
  refused.
- **Dangerous settings, defined by rule, not by hand.** Two classes, computed from
  `print_config_def` at startup so new upstream keys are covered automatically:
  - *Code and machine-control settings:* `post_process` (`PrintConfig.cpp:6194`, runs scripts on the
    host after export; denied by default), and every option whose key ends in `_gcode` and whose type
    is `coString` or `coStrings` (at the pinned commit: `machine_start_gcode`, `machine_end_gcode`,
    `before_layer_change_gcode`, `layer_change_gcode`, `change_filament_gcode`,
    `filament_start_gcode`, `filament_end_gcode`, `machine_pause_gcode`, `time_lapse_gcode`,
    `file_start_gcode`, `printing_by_object_gcode`, `template_custom_gcode`,
    `change_extrusion_role_gcode`, `filament_change_extrusion_role_gcode`,
    `process_change_extrusion_role_gcode`, `wrapping_detection_gcode`; booleans such as
    `emit_machine_limits_to_gcode` are excluded by the type test). Writes need a human confirmation
    every time and are logged.
  - *Credentials and connection settings:* every key starting with `printhost_` or `print_host`
    (`print_host`, `print_host_webui`, `printhost_apikey`, `printhost_user`, `printhost_password`,
    `printhost_port`, `printhost_cafile`, `printhost_authorization_type`,
    `printhost_ssl_ignore_revoke`), plus every key ending in `_serial_number`. `settings.get`
    returns them redacted (`"<set>"`/`"<empty>"`), `settings.search`/`describe` list them without
    values, and writes are denied. The keys that choose the connection (`host_type`,
    `printer_agent`, `bbl_use_printhost`) are readable but not writable, so an agent cannot redirect
    where prints go. Printers are configured by the user in the GUI only.
  - *File settings:* `bed_custom_texture` and `bed_custom_model` name files AISlicer loads, so a new
    value must pass the filesystem allowlist above.
  - The confirmation dialog shows each new value (cut at 400 characters), not only the key.
- **Resource limits.** One local client must not exhaust the app: at most 8 connections, `rpc.hello`
  within 5 s, 16 concurrent calls per connection (`BUSY` beyond), 128 MiB of unread replies per
  connection, JSON nesting depth 64, and every tool schema bounds its strings, arrays, objects and
  integers (`|n| <= 2^53`). A connection that breaks a limit is closed or refused. The socket
  directory must belong to the user and be closed to others; the token directory must not be
  writable by others; the adapter sends the token only to a socket whose peer UID is its own and
  only reads a token file that is the user's and mode 0600. On Windows the adapter sends the
  token only to a pipe whose server process (`GetNamedPipeServerProcessId`) runs as its own user
  SID, and reads the token file only if it is no reparse point, belongs to the user and grants no
  other account access.
- **Printing.** `printer.upload` with `start: true`, and `printer.start_print`, open an AISlicer-owned
  confirmation dialog (`confirm_with_human`) showing printer, file, estimated time and filament,
  before anything is sent. The prompt policy hook exempts this dialog by its name. No answer within
  the call's timeout counts as declined. No setting, tool argument or environment variable skips it.
  Uploads go only to the selected printer, whose settings the G-code was sliced with. An upload runs
  on its own thread (`UploadJobs`, `src/aislicer/PrinterLogic.*`) through
  `PrintHostJobQueue::upload_job`, the call the GUI's upload queue makes; the job table holds state
  and progress, and a cancel stops curl through the progress callback. The threads are cancelled and
  joined when MCP stops.
- **CC2 over the local network.** The upload is upstream's `ElegooLink`. The start is AISlicer's
  (`src/aislicer/Cc2Lan.*`, DECISIONS.md #22): one short MQTT session per step (connect to port
  1883 as `elegoo` with the access code, subscribe to the client's reply topics, register, call,
  disconnect), so no heartbeat is needed. In the printer's default cloud mode it serves nothing on
  the local network: HTTP on port 80 is off, and its MQTT broker takes the access code but nothing
  answers registration or requests there (the SDK never uses the LAN path for a printer in cloud
  mode). UDP discovery (`{"id":0,"method":7000}` to port 52700) still answers with `lan_status`
  and the serial number, so every CC2 step asks it first (a 3 s timeout, one reply of at most 4 KB
  from the printer's own address) and refuses a printer in cloud mode, a plain upload included,
  with a message that names LAN-only mode; `printer.test` reports the same as a failed test. The
  serial number in every topic is the one discovery reports, which is always the printer's at
  that address now; without a discovery reply it is ElegooLink's stored one, else the printer's
  `GET /system/info` (the request ElegooLink's test makes, made by AISlicer off the UI thread with
  timeouts, since upstream's test writes the app config and may only run on the UI thread, where a
  printer that never answers would freeze AISlicer). A serial number is used only when it is 1 to
  64 letters and digits, so it cannot widen a topic with `+` or `#`. The printer's address must be
  an IP address: host names are refused rather than resolved, because a lookup has no timeout the
  step could bound. The CANVAS trays are read before the confirmation so the dialog shows which
  tray feeds which filament. The session runs on the tool's pool thread or the upload thread, never
  on the UI thread, with a 10 s timeout per step.
- **Elegoo account (cloud)** (DECISIONS.md #24, `src/aislicer/elegoo/`). A printer bound to the
  owner's Elegoo account is a printer preset whose connection type is "Elegoo account (cloud)"
  (`host_type elegoo_cloud`, `ElegooCloudHost`, a `PrintHost`); its `print_host` holds the printer's
  serial number, not an address, so the device tab shows a static page
  (`resources/web/aislicer/elegoo_cloud.html`) and nothing is ever resolved or fetched from it.
  - *The SDK* is behind `CloudService`, the part of elegoo-link AISlicer uses; `SdkCloudService.cpp`
    is the only file that includes it, and a build without it (`AISLICER_ELEGOO_CLOUD` off, the
    default on macOS) gets a service whose calls all say so. The SDK is a process singleton, set up
    on the UI thread when the first such printer host is made: region from the app's region
    setting (China: `matrix.elegoo.com.cn`, else `matrix.elegoo.com`), the CA bundle
    `resources/cert/cacert.pem` for its HTTPS and MQTT over TLS (Mozilla's roots, as ElegooSlicer
    ships them; OpenSSL has no system store on Windows), its own log off, and Agora's log in the
    owner-only `<datadir>/aislicer/agora_rtm.log`, since both may hold ids.
  - *Sign-in* opens from the Connection dialog (Login/Test when no session is open, or Browse):
    a web view on `https://www.nexprint.com/account/slicer-login` (`.cn` for China) with
    language, region, theme and a random device id kept in `<datadir>/aislicer/elegoo_device_id`.
    It speaks ElegooSlicer's bridge: the page posts `{id, method, params, type: "request"}`
    through `window.wx.postMessage`, AISlicer answers with `HandleStudio({id, method, type:
    "response", code, message, data})`, sends the device id after `report.ready`, opens https
    links of `report.websiteOpen` in the browser, and takes the tokens from `report.userInfo`, only
    while the web view is on an https page of `nexprint.com`, `nexprint.cn`, `elegoo.com` or
    `elegoo.cn` or a subdomain (the page starts on `www.nexprint.com` and hands the data over from
    `account.elegoo.com`); a refusal says so in the dialog. A message encoded twice (a JSON string
    holding the object) is read too. Page message contents are never logged: the log names the
    method, the type and the page's scheme and host. The dialog says that the account allows one cloud session.
  - *The session* (`CloudAccount`): the tokens and user id are kept only in
    `<datadir>/aislicer/elegoo_account.json`, written like the MCP token (owner-only file and
    folder, `write_private_file`), with the region; a session of the other region is not used.
    The first cloud call after a start resumes it (`setHttpCredential`). Before each call the
    tokens are refreshed once half the access token's lifetime has passed (ElegooSlicer's rule);
    a refused refresh ends the session, a network failure keeps it for the next try. Times from
    the page are taken as milliseconds, or as seconds below 10^11. When the SDK reports that the
    account signed in elsewhere, AISlicer drops the session and the file and shows a
    notification: resuming would sign the other client out in turn. Log Out signs out at Elegoo
    and deletes the file.
  - *Secrets*: the tokens, the user id, serial numbers and the SDK's printer ids go through
    `add_secret`, so tool results, tool errors and log lines show `***`; `printer.list` gives no
    URL for these printers.
  - *Print*: the printer is looked up in the account's list by serial number, refused when
    offline, then `uploadFile` sends the file to Elegoo's storage and has the printer download it
    (progress 0 to 100, cancel through the progress callback); with the StartPrint post action,
    `startPrint` follows over RTM with the slot map, bed type (smooth unless the plate is
    Textured PEI), time-lapse and leveling; a printer without bed mesh data is started again
    with leveling forced, as ElegooSlicer does. A start that fails after the upload says that
    the file is on the printer. The Print button's send dialog is the generic one; a hook after it
    (`ElegooCloudHost::prepare_send`) adds the bed type and, for Upload and Print, reads the
    CANVAS trays (on the UI thread under a busy cursor, as the Flashforge send does), matches them
    with the CC2 rule (#22) and, with a CANVAS connected, shows the mapping with Yes and No; No
    cancels the send. For an agent, the trays are read before the confirmation dialog, which shows
    the mapping, and the StartPrint post action is set only after a Yes, so a No or no answer
    uploads without starting.
  - *Build*: `deps/elegoolink` builds the SDK at a pinned commit with a patch step that defines
    `ENABLE_CLOUD_FEATURES` (the option alone compiles the cloud sources without the macro
    they test). Agora's `agora_rtm_sdk` and `aosl` libraries come with the SDK's repository, are
    installed into the deps prefix and copied next to AISlicer after each build; they are never
    committed. Windows delay-loads `agora_rtm_sdk.dll`, so programs that link `libslic3r_gui`
    without it start; the app loads it on the first cloud call. Linux links the installed copies
    and makes the executable need `libaosl.so` itself: the Agora library needs it but has no
    RUNPATH, and an executable's RUNPATH does not reach its libraries' own dependencies.
- **Printer input is untrusted.** MQTT packets above 1 MiB are refused before they are read, and
  malformed packets end the step with `PRECONDITION_FAILED`. Printer JSON is read through
  `cc2::json_int`/`json_text`, which give a default for a missing or mistyped field or a value that
  is not an object; a reply without a `result` object is an error. Printer strings are cut to 200
  bytes at a UTF-8 boundary before they reach a message. Nothing thrown on an upload thread
  escapes it: the job ends in `error`, and `UploadJobs` catches anything left so no exception
  reaches `std::terminate`.
- **Printer secrets.** API keys, passwords, access codes and the user info and query values of host
  URLs, each as written and URL-decoded, are collected from every printer preset when MCP starts,
  whenever a printer tool reads the presets, and when the EventHub sees the edited printer preset
  change (a value saved in the Connection dialog is scrubbed within 400 ms). A key typed into the
  Connection dialog and used by its Test button before it reaches the preset is not known yet;
  only the key-based masking below covers it. Every tool error passes `scrub()` in `RpcServer`
  (message, details and diagnostics), as do printer tool results, which replaces each secret with
  `***`. The log sinks (the file, and the console in builds with `SLIC3R_CONSOLE_LOG`) get a
  formatter that writes upstream's line format scrubbed the same way and masks the rest of any
  line naming `printhost_apikey`, `printhost_password` or `print_host`. `GUI_App` installs it right
  after the log file opens, before presets load, because upstream logs preset values (credentials
  included) at debug level while loading and host code logs URLs (the CC2 info URL carries
  `?X-Token=`). `printer.list` returns URLs through `redact_url`. Values shorter than 4 characters
  are not scrubbed.
- **Confirmation dialogs** (`confirm_with_human`) put the keyboard focus on No: Orca's `MsgDialog`
  focuses Yes whatever `wxNO_DEFAULT` says, and a stray Enter or Space must not accept. The start
  question cuts the agent-chosen printer and file names to 80 characters in the middle, so the
  question and the buttons always show.
- **Upload files.** The G-code is written to a new temporary folder with a random name
  (`create_directory` fails when it exists), under the remote file name, which is one path
  component that is also a valid Windows file name (no `<>:"|?*`, no trailing dot or space, no
  device name such as `CON` or `COM1`).
- **Audit log.** Every mutating call is appended to `<datadir>/aislicer/audit.log` (tool, arguments
  with paths, result code, client id).

## 7. Error model

JSON-RPC errors carry `{code, message, data:{aislicer_code, details, diagnostics}}`. In MCP, tool
failures are returned as results with `isError: true` and the same structured payload, so the agent
can read them.

| `aislicer_code` | Meaning |
|---|---|
| `INVALID_ARGUMENT` | Schema validation failed, unknown setting key, bad value (message from `set_deserialize_strict`) |
| `NOT_FOUND` | Object, volume, plate, preset or printer id does not exist |
| `CONFLICT` | State changed: stale object id, preset has unsaved edits and `on_unsaved: fail` |
| `BUSY` | Another mutating action or a slicing job is running and the call did not ask to wait |
| `PRECONDITION_FAILED` | For example export requested but plate not sliced, 3D view not ready |
| `CONFIRMATION_REQUIRED` / `CONFIRMATION_DECLINED` | Human confirmation needed / refused |
| `PERMISSION_DENIED` | Path outside allowlist, denied setting |
| `PROMPT_UNHANDLED` | A dialog appeared that no rule covers; default answer used (also a diagnostic) |
| `SLICING_ERROR` | `SlicingProcessCompletedEvent::Error`, message from the stored `exception_ptr` |
| `TIMEOUT`, `CANCELLED` | |
| `INTERNAL` | Uncaught exception; full text in the AISlicer log, short text to the client |

Every successful result also carries `diagnostics[]` (captured prompts and warnings).

## 8. Undo integration

- Every mutating model action runs inside `Plater::TakeSnapshot snapshot(plater, "AI: <tool>")`
  (`Plater.hpp:983`). The constructor takes one snapshot and suppresses the nested snapshots that
  Plater functions take internally, so one tool call is one undo step, labelled so the user sees which
  steps came from the agent.
- Job-based tools (`model.arrange`, `model.auto_orient`, `model.fill_plate`) run Plater Jobs that
  finish after the UI callable returns. Their snapshot is taken synchronously by `Plater::arrange`,
  `orient` and `fill_bed_with_instances` before the job starts, not by the job, so the tool opens its
  `AI: <tool>` snapshot around that call and folds the inner one in. A job's `finalize` can still
  take a snapshot on the UI thread after that (the fill job's "Add selected to list"), so snapshots
  stay suppressed until the job worker is idle. The RPC thread waits for that; undo and redo refuse
  with `BUSY` while a job runs. A wait that ends in `TIMEOUT` or `CANCELLED` lifts the suppression
  while the job still runs, so its finalize snapshot can become a second step.
- Preset tools (`presets.*`, `filaments.*`, `settings.*` with a preset scope) take no snapshot.
  `settings.*` with an object, part or height-range scope changes the model and takes one.
- Snapshots cover Model, Selection, gizmo state and the plate list
  (`UndoRedo.hpp:140-142`). Preset edits are not in the undo stack upstream, in the GUI either.
  Settings tools therefore return `previous` values, and `settings.set` accepts the same payload to
  revert. `project.undo`/`project.redo` call `Plater::undo/redo`.
- Read-only tools never snapshot. Selection changes made only to address objects use
  `SnapshotType::Selection` or none.
- Plate switches: a tool that makes another plate current (`plates.select`, and the `plate` argument
  of `slice.start`, `export.gcode`, `export.sliced_3mf` and `printer.upload`) takes one step
  `AI: <tool>` for the switch, and undo makes the earlier plate current again; a call that names the
  current plate takes none. All go through `use_plate` (`SliceTools.cpp`). The step stands in for
  upstream's own `select partplate!` snapshot, which undo skips, because every tool that changes the
  project is one undo step; unlike a click on a plate, it marks the project modified. Tools with
  their own step (`plates.set_settings`, `model.arrange`) fold the switch into it.
- Printer tools: apart from that switch, `printer.upload`, `printer.start_print` and
  `printer.cancel_upload` change only the printer, which the undo stack cannot reach, so they take
  no snapshot.
- Tools that work on the 3D view's selection, and `project.undo`/`project.redo` (whose
  `Plater::can_undo` is false while the Preview tab shows), first show the Prepare tab and finish
  the canvas switch at once with `Plater::select_view_3D("3D")`; the tab bar alone only posts it.

## 9. Events and notifications

The EventHub observes the Plater's events in addition to, not instead of, the Plater handlers
(`Plater.cpp:8263-8266`). `EVT_PROCESS_COMPLETED` is file-local to `Plater.cpp` (its `wxDEFINE_EVENT`
has no declaration elsewhere), so the hub cannot `Bind` it; it installs a `wxEventFilter` that matches
the events by class and always returns `Event_Skip`, so every event still reaches the Plater. It ends
a job with a posted call, after the Plater's own completion handler has stored the result and
refreshed the preview. The hub follows the jobs an agent started (one slicing job, one export job)
and wakes `slice.wait` and `export.gcode` waiters on the RPC thread.

- `SlicingStatusEvent` (`EVT_SLICING_UPDATE`) -> progress percentage and status text,
  `event` `slice.progress`.
- `SlicingProcessCompletedEvent` (`EVT_PROCESS_COMPLETED`) -> `{state: finished|cancelled|error,
  error}`, `event` `slice.completed`. An export runs the background process again and ends with the
  same event (a failed export carries an `ExportError`), so it also ends an export job
  (`event` `export.finished`); `EVT_EXPORT_FINISHED` is not needed.
- A job that never starts (`reslice()` returns early: nothing changed, or the plate cannot be sliced)
  sends no event; `slice.start` ends it at once from the background process state.
- Slice all sends one completion per plate: the Plater's handler selects the next plate and starts it
  (or queues a completion for a plate that is already sliced). The hub's posted call runs after that
  handler, so it keeps the job running while `Plater::is_background_process_slicing()` is true and
  ends it after the last plate, on an error or on a cancel. A plate with objects left unsliced turns a
  finished slice-all job into an error.
- Model and preset changes are seen without a hook: a 400 ms `wxTimer` on the UI thread compares the
  undo stack (count and time of the topmost snapshot, which every model edit takes, the agent's and
  the user's alike) and the selected and dirty presets with the last look. A change sends
  `model.changed` with the topmost snapshot name, or `presets.changed` with the printer and print
  names. The plugin layer's single lifecycle hook (`set_lifecycle_hook_fn`) stays theirs.
- Upload progress from `PrintHostJobQueue`.

Over JSON-RPC these are notifications on the open socket. The adapter maps them to MCP
`notifications/progress` (when the call passed a progress token), and `model.changed` and
`presets.changed` to `notifications/resources/updated` for `aislicer://project/state`, sent to
clients that subscribed to it (`resources/subscribe`, or a `subscriptions/listen` stream). Reading
the resource returns `project.state`; core `log` notifications go to the adapter's stderr (MCP logging is deprecated, SEP-2577). Tools never depend on the client handling
notifications; `slice.status` and `slice.wait` give the same information by polling or blocking.

## 10. Code layout and upstream hooks

```
src/aislicer/
  CMakeLists.txt          aislicer_core static library, option AISLICER_MCP (default ON)
  Registry.{hpp,cpp}      ActionDef registry, rpc.describe
  Dispatcher.{hpp,cpp}    run_on_ui, queue, timeouts, re-entrancy guard
  AutomationScope.*       wxModalDialogHook, diagnostics, TakeSnapshot, human confirmation
  PromptPolicy.*          the answer for a described dialog (no wx; unit-tested)
  GizmoLogic.*            paint rules -> facets, painted areas, cut plane, lay-flat face (no GUI; unit-tested)
  PathPolicy.*            path allowlist for import and export
  RpcServer.*             Asio Unix socket or Windows named pipe (+ optional TCP), auth, JSON-RPC framing
  WinSecurity.*           Windows: user SID, owner-only DACLs, owner-only check (empty elsewhere)
  EventHub.*              event filter, slicing and export jobs, waiters, notifications
  SettingsSchema.*        print_config_def -> JSON Schema, JSON <-> Orca's serialized values
  Service.*               start/stop, gated on AISLICER_MCP=1
  tools/                  one file per domain: app, settings, model, parts, paint (with cut and lay
                          flat), presets, project, plates, slice, export, render; later printer
  render/CanvasCapture.*  GLCanvas3D::render_offscreen, FBO capture of either canvas
  ui/                     preferences page, status indicator (later)
tools/aislicer-mcp/       Rust adapter (cargo crate, rmcp), protocol in 08-core-protocol.md
tests/aislicer/           Catch2 unit tests for registry, schema, dispatcher, policy
tests/aislicer-e2e/       Rust tests driving a real AISlicer under Xvfb through the adapter
docs/plan/                this plan
```

Upstream files touched (target: under 15 files, under 150 changed lines total). The table below is
the plan; the hooks as built are listed in [upstream-hooks.md](upstream-hooks.md).

| File | Change |
|---|---|
| `version.inc` | `SLIC3R_APP_NAME`, `SLIC3R_APP_KEY` |
| `src/libslic3r/libslic3r.h` | `SLIC3R_APP_FULL_NAME`, `GCODEVIEWER_APP_NAME`, `GCODEVIEWER_APP_KEY` |
| `CMakeLists.txt` | `add_subdirectory(src/aislicer)`; `.mo` file name at line 978 follows `SLIC3R_APP_KEY` |
| `src/CMakeLists.txt` | link `aislicer_core`; `OUTPUT_NAME` for the Linux binary |
| `src/slic3r/GUI/GUI_App.cpp` | start/stop the MCP core in `OnInit`/`OnExit` (about 6 lines) |
| `src/slic3r/GUI/AboutDialog.cpp` | credits text |
| `src/libslic3r/utils.cpp` + `src/libslic3r/Config.cpp` | `header_slic3r_generated()` (`:1561`) and the matching G-code header accept (`Config.cpp` around `:1417`), only for decision 5 |
| `src/slic3r/GUI/GLCanvas3D.hpp` | one public method, `render_offscreen(w, h, rgba)`, declared only; its body is in `src/aislicer/render/` ([spike](spikes/preview-capture.md)) |
| `src/slic3r/GUI/Plater.hpp/.cpp` | public `export_gcode_to(path, plate)` that calls `Plater::priv::export_gcode(output_path, removable)` (`Plater::export_gcode`, `Plater.cpp:19995`, calls it after its file dialog, around `:20068`); model-changed notification hook; any other function extractions under option A |
| `src/slic3r/GUI/Tab.cpp` | extraction of the unsaved-changes transfer step so `presets.select` can run it without `UnsavedChangesDialog` (M2) |
| `.gitignore` | one appended block (07-repo-and-branding.md) |
| `src/slic3r/GUI/InstanceCheck.cpp` | optional, cosmetic: D-Bus names `com.orcaslicer.OrcaSlicer...` (`:254`, `:256`, `:567`, `:605`, `:625-626`). The instance hash appended to them is a hash of the executable path (`InstanceCheck.cpp:321-343`), so a separately installed AISlicer already gets distinct names. |
| `src/dev-utils/platform/unix/*.desktop`, `resources/images/*` | new desktop file and icons (new files, not edits, where possible) |
