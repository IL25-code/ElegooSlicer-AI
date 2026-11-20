# Upstream hooks

Every change AISlicer makes to files that come from OrcaSlicer, measured against the upstream base
`3838002`. Everything else AISlicer adds lives in new files (`src/aislicer/`, `tests/aislicer/`,
`tools/`, `docs/plan/`). When merging upstream, these are the only places that can conflict; each
line is marked `// AISlicer` (or `# AISlicer`) in the source.

Check the list after a merge with:

```bash
git diff --stat <upstream base> -- . ':!docs' ':!src/aislicer' ':!tests/aislicer' ':!tools'
```

## Branding (M0)

| File | Change | Why |
|---|---|---|
| `version.inc` | `SLIC3R_APP_NAME`, `SLIC3R_APP_KEY` = `AISlicer` | App name, data directory `~/.config/AISlicer` |
| `src/libslic3r/libslic3r.h` | `SLIC3R_APP_FULL_NAME`, `GCODEVIEWER_APP_NAME`, `GCODEVIEWER_APP_KEY` | Window titles, G-code viewer key |
| `src/libslic3r/utils.cpp` | `header_slic3r_generated()` keeps the `OrcaSlicer` prefix | Printer firmware and Moonraker recognise the G-code (decision 5) |
| `src/libslic3r/Config.cpp` | the matching header check in `load_from_gcode_file` | G-code written by AISlicer loads back |
| `src/slic3r/GUI/AboutDialog.cpp` | fork credit and licence lines | AGPL credits |
| `src/slic3r/GUI/GUI_App.cpp` | translation catalogue name stays `OrcaSlicer` (two lines in `load_language`) | Upstream `.mo` files load unchanged |
| `tests/slic3rutils/test_plugin_audit.cpp` | denied file name derived from `SLIC3R_APP_KEY` | The test holds for the renamed app |
| `.gitignore` | one block: token files, `.env`, Rust `target/` folders | Secrets never committed |

## MCP core

| File | Change | Why |
|---|---|---|
| `src/slic3r/CMakeLists.txt` | `add_subdirectory(../aislicer)` after `libslic3r_gui` | Builds `aislicer_core` and adds the GUI glue to `libslic3r_gui` |
| `tests/CMakeLists.txt` | `add_subdirectory(aislicer)` | Unit tests |
| `src/slic3r/GUI/GUI_App.cpp` | include `aislicer/Service.hpp`; `AISlicer::start()` after `post_init()`; `AISlicer::stop()` first in `OnExit` | Starts and stops the RPC server (gated on `AISLICER_MCP=1`) |
| `src/slic3r/GUI/Plater.hpp`, `Plater.cpp` | public `Plater::export_gcode_to(path)` | `export_gcode()` without its file dialog: the same early returns (including the invalid-configuration check of `update_restart_background_process`), export status and `priv::export_gcode` call (an option A extraction, 02 §1.2) |
| `src/slic3r/GUI/GLCanvas3D.hpp` | declaration of `GLCanvas3D::render_offscreen(w, h, rgba)` | Offscreen capture for `render.*`. The body is in `src/aislicer/render/CanvasCapture.cpp`: as a member it can call the private `_render_scene()`, and no upstream source file changes ([spike](spikes/preview-capture.md)) |
| `localization/i18n/list.txt` | `src/aislicer/tools/SettingsTools.cpp` | Its confirmation dialog strings are extracted for translation |

## Reached without a hook

These upstream behaviours are used as they are:

- **Dialogs**: one `wxModalDialogHook` (`src/aislicer/AutomationScope.cpp`) answers modal dialogs
  while an agent call or job runs ([spike](spikes/modal-dialog-hook.md)).
- **Slicing**: `slice.start` sends the Slice button's own event (`EVT_GLTOOLBAR_SLICE_PLATE`) to the
  Plater, so `on_action_slice_plate` runs unchanged.
- **Slice and export completion**: `EVT_PROCESS_COMPLETED` is defined in `Plater.cpp` with no
  declaration elsewhere (its `wxDEFINE_EVENT` has internal linkage), so other files cannot bind it.
  The EventHub (`src/aislicer/EventHub.cpp`) observes it with a `wxEventFilter` matched by event
  class (`SlicingProcessCompletedEvent`, and `SlicingStatusEvent` for progress) and lets every event
  through to the Plater. An export runs the background process again and ends with the same event;
  a failed export carries an `ExportError`.
- **Settings**: `Tab::apply_preset_config_values`, upstream's transactional batch write.
- **Import**: `Plater::load_files`.
