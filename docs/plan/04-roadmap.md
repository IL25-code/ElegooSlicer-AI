# 04 Roadmap

Effort figures are rough estimates for one developer working with an AI assistant, not measurements.

## Test strategy (all phases)

- **Unit tests (Catch2, `tests/aislicer/`).** Upstream uses Catch2 (`tests/CATCH2.md`). Tested without
  a GUI: settings schema generation (every `print_config_def` option produces a valid schema, round
  trip of every default value through the schema and `set_deserialize_strict`), registry and
  `rpc.describe`, JSON-RPC framing, auth (token, peer UID), path allowlist, prompt rule matching,
  dispatcher queueing and timeouts (with a fake UI loop).
- **GUI integration tests run through the end-to-end crate, not a Catch2 wxApp harness.** A real
  Plater needs the whole `GUI_App` start (main frame, preset bundle, tabs, sidebar, object list,
  canvases); a Catch2 harness would have to rebuild that start-up and would drift from it. The E2E
  crate starts the real app instead, and each scenario asserts the Model and the object list through
  `project.state` (whose `object_list` is read from the object list panel's own view model) after
  every call. `tests/aislicer-e2e/tests/m2_project_model.rs` does this for every M2 tool and checks
  each mutating call's undo step (one step named `AI: <tool>`; undo restores the model and the list
  exactly; redo restores the result). `m3_plates_output.rs` does the same for the plate tools (with
  the plates in the compared state) and compares each plate's `export.gcode` file with the GUI's own
  export, driven by clicks and keys through XTest (`SendInput` on Windows); `m3_slice_cancel.rs` runs 100 start/cancel cycles. `m4_gizmos.rs` checks the M4 tools' undo steps the same way, with the paint
  in the compared state.
- **End-to-end (Rust, `tests/aislicer-e2e/`).** Starts Xvfb (on Windows, nothing: AISlicer runs on
  the real desktop, which must be left alone meanwhile; DECISIONS.md #17) and a real AISlicer with
  `--datadir <tmp>` (`OrcaSlicer.cpp:8286`), `AISLICER_MCP=1` and a temporary `HOME` (the path allowlist), connects through the stdio adapter
  with an MCP client over stdio, and drives scenarios. Startup readiness is detected, never
  timed (06-build-ci.md, "Dev loop"). The adapter alone is already covered by `tools/aislicer-mcp/tests/stdio_e2e.rs` against a mock core. Fixtures: a calibration cube STL, a STEP part, a
  multi-plate 3MF, a 3MF with custom G-code (to test the safety prompt).
- **Oracle tests.** Slice the same input with the upstream CLI (`--slice`, same presets) and through
  MCP; compare G-code statistics (layer count, filament length within tolerance). Protects against the
  MCP path silently using different settings.
- **Golden images.** Rendered PNGs compared with a perceptual threshold (Mesa llvmpipe is
  deterministic enough on one CI image; goldens are per GL renderer).
- **Upstream suite.** `ctest` for upstream tests must stay green after every sync (`CLAUDE.md`:
  `ctest --test-dir ./tests/libslic3r`, `fff_print`).

## M0: repository, build, rebrand, spikes (about 1 week)

Work:
1. Repo setup exactly as in 07-repo-and-branding.md (after your confirmation): private
   `AISlicer` repo, `upstream` remote, Actions disabled before first push, `main` pushed with tags.
2. Dependency and app build on this machine with `build_linux.sh -u`, then `-dsr` and `-st`
   (06-build-ci.md).
3. Rebrand commits (07-repo-and-branding.md): app name/key, data directory, D-Bus instance names,
   binary name, desktop file, icon, About credits, translations still load.
4. Spikes, each producing a short note in `docs/plan/spikes/`:
   - `wxModalDialogHook` fires for Orca's `MsgDialog`, GTK message and file dialogs in the pinned wx,
     and the STEP mesh dialog (`Plater.cpp:10071`) yields its constructor defaults when skipped.
   - FBO capture of the G-code preview canvas under Xvfb (Mesa llvmpipe) produces a correct image.
   - `Plater::load_files` with every prompt answered by the hook loads STL, STEP, OBJ and 3MF.
   - G-code header and Moonraker metadata detection (07-repo-and-branding.md).

Acceptance:
- `gh repo view <you>/AISlicer` shows private; `git remote -v` shows `origin` and `upstream`.
- AISlicer starts on Linux, title bar and About show AISlicer with credits; it creates
  `~/.config/AISlicer/` and leaves `~/.config/OrcaSlicer/` untouched (checked by checksum of the
  directory before and after).
- With OrcaSlicer already running, starting AISlicer opens a second, separate AISlicer window.
- German UI still translated (translations load under the new key).
- Upstream `ctest` passes.
- All four spikes have a written result.

## M1: thin vertical slice (about 2 to 3 weeks)

Scope: `src/aislicer/` skeleton (registry, dispatcher, AutomationScope with the prompt hook,
RpcServer on the chosen transport, EventHub), the adapter in `tools/aislicer-mcp/` (if option b), and
these tools: `app.info`, `model.import`, `settings.search`, `settings.describe`, `settings.get`,
`settings.set` (preset scope), `slice.start`, `slice.status`, `slice.wait`, `slice.result`,
`export.gcode`, `render.model` (presets only), `render.preview`.

Acceptance:
- Claude Code configured with the adapter lists the tools, and the scenario "import
  `cube.stl`, set `layer_height` to 0.28 and `sparse_infill_density` to 15%, slice, export to
  `~/AISlicer/out/cube.gcode`, render the preview of layers 1 to 10 from the top" completes with no
  dialog shown. (Setting keys to be confirmed against `print_config_def` when the test is written.)
- The exported G-code has `; layer_height = 0.28` in its config block and the same layer count as
  the CLI oracle.
- The GUI shows the same state as the agent: the settings tab displays 0.28 and is marked dirty; the
  object is in the object list; undo history shows `AI: model.import`.
- Unknown key and out-of-range value return `INVALID_ARGUMENT` with Orca's message; nothing is
  partially applied.
- Wrong token or another UID is refused; with option b there is no TCP listener (`ss -ltnp` shows
  nothing for AISlicer).
- E2E suite for this scenario passes 20 runs in a row under Xvfb.

## M2: project, model and presets (about 3 weeks)

Tools: `project.*`, `model.*` except cut, `presets.*`, `filaments.*`, `settings.set` with object, part
and height-range scope, `settings.reset`, `settings.dirty`, `project.undo/redo/history`, MCP resource
`aislicer://project/state` with change notifications.

Acceptance:
- Every tool has a GUI-integration test asserting the Model and the object list after the call.
- One tool call equals one undo step for every mutating model tool (test: call, undo, compare the
  serialized model with the state before), including the job-based tools (arrange, orient, fill plate),
  whose own snapshot is folded into the call's `AI: <tool>` step (02 §8).
- `presets.select` with unsaved edits and `on_unsaved: fail` returns `CONFLICT` and changes nothing;
  `transfer` and `discard` match the GUI dialog's choices.
- A 3MF with custom G-code is refused with `CONFIRMATION_REQUIRED` unless trusted, and a human
  confirmation is shown when trusted.

## M3: plates, slicing and output complete (about 1 to 2 weeks)

Tools: `plates.*`, `slice.start` with `"all"`, `slice.cancel`, `export.3mf`, `export.sliced_3mf`,
`export.toolpaths_obj`, `render.model` with free cameras and highlights.

Acceptance:
- Multi-plate 3MF: slice all, per-plate `slice.result`, export of each plate's G-code matches the
  GUI export byte-for-byte apart from the timestamp line.
- Cancel during slicing returns within 2 s and leaves the app usable; 100 start/cancel cycles without
  a hang (deadlock regression test).

## M4: semantic gizmos (about 2 to 3 weeks)

Tools: `paint.*`, `model.cut`, `model.lay_flat`, `render.paint`.

Acceptance (`tests/aislicer-e2e/tests/m4_gizmos.rs`, unit tests in `tests/aislicer/test_gizmo_logic.cpp`):
- `paint.supports` with `overhang: 45` on one of two parts that both need support produces support
  only under the painted part, with supports from enforcers only (`normal(manual)`): none without
  painting, all support paths under the painted part with it, and automatic supports reach the other
  part too.
- `paint.color` by height range produces the expected filament change layers in the G-code (the
  tool changes' layer heights).
- Cut by Z plane yields two objects whose heights sum to the original (within 1e-3 mm); a plane that
  misses the object is refused.
- `model.lay_flat` with `largest` gives the same rotation as the CLI's `--ground-largest-face` (the
  gizmo's faces and rotation), and the face ends up facing down at Z = 0.
- One `AI: <tool>` undo step per mutating tool; undo restores the model, the painted data
  (`project.state`'s paint digests) and the object list exactly, redo the result.
- Painted data of all four kinds survives `project.save` and `project.open`, written by the
  unchanged 3MF writer.
- Refusals: bad object or part ids, non-solid parts, out-of-range angles and slots, a slot above the
  filament count, color painting with one filament; a rule that matches nothing changes nothing.
- `render.paint` returns a PNG that differs from the unpainted object's.

## M5: printers (about 1 to 2 weeks, after your printer decision)

Tools: `printer.*` for the chosen hosts. First target: Elegoo Centauri Carbon 2 Combo over the local
network through `ElegooLink` (DECISIONS.md #7). Moonraker, OctoPrint and PrusaLink use the same
`PrintHost` path.

CC2 work:
- `printer.upload` wraps the existing ElegooLink upload (HTTP, token from the printer's settings).
- `printer.start_print` has no C++ implementation upstream for the CC2: the bundled panel
  (`resources/web/elegoolink/lan_service_web/`) starts prints and maps CANVAS slots over the
  printer's MQTT. The spike read that command; AISlicer sends it from C++ (`src/aislicer/Cc2Lan.*`,
  DECISIONS.md #22) with the filament slot mapping (CANVAS) in the start call, and `printer.slots`
  reads the trays.
- The CC2 upload and start are tested against fakes (a fake MQTT broker and fake discovery in
  `tests/aislicer`) and, for the shared upload path, against Moonraker; never against the real
  printer. The owner keeps the printer in its default cloud mode, where its HTTP service on port 80
  (uploads, `/system/info`) is off; uploads over the local network need LAN-only mode, which the
  owner keeps off. In cloud mode the printer's MQTT refuses the default access code `123456`, and
  with the right code it connects but nothing answers registration or requests, so `printer.slots`
  and the start need LAN-only mode too. Discovery (UDP port 52700) still answers, so the printer
  tools report cloud mode with that advice.
  A real upload and start wait for LAN-only mode and the owner at the printer.

CC2 over the Elegoo cloud: deferred in M5 (DECISIONS.md #23), then taken up as M7 (#24).

Acceptance:
- Upload to a Moonraker instance (a local Moonraker in Docker with a virtual Klipper, or your
  printer) succeeds and shows progress.
- `start: true` shows the confirmation dialog; declining returns `CONFIRMATION_DECLINED` and the file
  is uploaded but not started; no answer for the timeout is a decline.
- API keys never appear in any tool output or log line (log scan in the test).

## M6: hardening and extras (ongoing)

- Fuzzing of the JSON-RPC input and schema validation.
- Text/emboss tools, flatten by face, additional gizmos as needed.
- Optional: hidden-window mode, palette integration (publishing selected actions into upstream's
  `ActionRegistry`), the optional TCP listener.
- First scheduled upstream sync done by the documented procedure, with the conflict count recorded.

## M7: Elegoo account printing

The owner reversed DECISIONS.md #23 on 2026-11-27 (#24): AISlicer prints to the CC2 in its default
cloud mode through the Elegoo account, as ElegooSlicer does. The third-party CC2 Cloud plugin that
was bundled as a stopgap is gone.

Stage A, printing:
- `deps/elegoolink`: Elegoo's `elegoo-link` SDK with its cloud features, with Paho MQTT C++ and
  IXWebSocket; Agora's RTM library comes with it and is copied next to AISlicer (02 §6).
- The connection type "Elegoo account (cloud)": sign-in on Elegoo's page from the Connection
  dialog (Login/Test, Browse), token storage and refresh, sign-out, region.
- The Print button sends to it, with the CANVAS mapping shown before a start.
- `printer.list`, `printer.upload` (with `start`), `printer.start_print`, `printer.slots` and the
  new `printer.status` work over the cloud; every start asks the person first.
- Tests: the session, refresh, sign-out, scrubbing and "start only after a Yes" against a fake of
  the SDK (`tests/aislicer/test_elegoo_cloud.cpp`). A real sign-in and print need the owner.

Stage B, the full Elegoo panel: ElegooSlicer's printer-manager tab (printer list with live
status, camera, CANVAS trays, pause, resume, stop). The owner's own clicks act directly; agent
pause, resume and stop only with the confirmation dialog.

## Open questions

All answered or defaulted on 2026-11-18; see [DECISIONS.md](DECISIONS.md). Kept for the record.

1. **Transport:** (a) in-process Streamable HTTP, (b) Unix-socket JSON-RPC plus stdio adapter
   (recommended), or (c) Python plugin inside Orca's interpreter?
2. **Headless in v1:** is "normal window, Xvfb for tests" acceptable, or do you need a hidden-window
   mode in v1?
3. **Action-layer strictness:** option A (shared callee, recommended) or option B (reroute GUI
   handlers through the registry, larger upstream diff)?
4. **Printers:** which printer(s) do you own, and which hosts should v1 support? Moonraker/Klipper,
   OctoPrint, PrusaLink as recommended, or others? Do you have a test printer, or should tests use
   a simulated Moonraker?
5. **G-code header:** keep `; generated by OrcaSlicer <version>` for printer-side compatibility
   (recommended), or brand it as AISlicer?
6. **Binary name:** `aislicer` (recommended) or `AISlicer`?
7. **Icon:** do you have an icon, or should M0 use a recoloured placeholder derived from the
   OrcaSlicer icon (keeping their copyright notice)?
8. **Which agent clients** must work: Claude Code only, or also Claude Desktop, Cursor, others? This
   decides whether the optional TCP listener is needed.
9. **Path allowlist default:** whole home directory minus dot-directories, or a dedicated folder such
   as `~/AISlicer`?
10. **CI:** is a self-hosted runner on this machine acceptable (06-build-ci.md)?
11. **Distribution:** will anyone other than you ever receive a binary? This decides whether the AGPL
    source-offer setup is needed in M0 (07-repo-and-branding.md).
12. **Remaining gizmos:** simplify, mesh boolean, measure, assembly, brim ears, SVG, texture
    displacement and painted modifiers change the project too. Which do you need, and is "after v1"
    acceptable for the rest (01-feasibility.md)?
