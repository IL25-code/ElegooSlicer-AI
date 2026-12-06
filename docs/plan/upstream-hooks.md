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
| `version.inc` | `SLIC3R_APP_NAME`, `SLIC3R_APP_KEY` = `ElegooSlicerAI` | App name, data directory `~/.config/ElegooSlicerAI` |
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
| `src/slic3r/GUI/GUI_App.cpp` | include `aislicer/Service.hpp`; `AISlicer::start(aislicer_mcp, aislicer_mcp_http_port)` after `post_init()`; `AISlicer::stop()` first in `OnExit` | Starts and stops the RPC server (gated on the `aislicer_mcp` app setting or `AISLICER_MCP=1`) |
| `src/slic3r/GUI/Preferences.cpp` | one `create_item_checkbox` for `aislicer_mcp` under General → Features | The Preferences switch for MCP |
| `src/slic3r/GUI/Preferences.cpp` | one `create_item_spinctrl` for `aislicer_mcp_http_port` under it | MCP HTTP port (0 = off) |
| `src/libslic3r/AppConfig.cpp` | default `aislicer_mcp_http_port` = `0` in `set_defaults` | The spin control parses it with `stoi` |
| `CMakeLists.txt` | CPack name, file name, summary, homepage, registry key, Start-menu name = ElegooSlicer AI; installs `aislicer-mcp.exe` and `ElegooSlicer-AI.mcpb`, Start-menu link to the `.mcpb` | Installs next to OrcaSlicer; ships the MCP adapter and the Claude Desktop extension |
| `build_win.bat` | `--installer` runs `tools/connector/pack.ps1` before `cpack`; installer file name pattern | Builds what the installer ships |
| `src/slic3r/GUI/GUI_App.cpp` | include `aislicer/PrinterLogic.hpp`; `AISlicer::install_log_scrubber()` right after `set_log_path_and_level` | Upstream logs preset values, printer credentials included, at debug level while presets load; the scrubber must be in place first, whether or not MCP runs |
| `src/slic3r/GUI/Plater.hpp`, `Plater.cpp` | public `Plater::export_gcode_to(path)` | `export_gcode()` without its file dialog: the same early returns (including the invalid-configuration check of `update_restart_background_process`), export status and `priv::export_gcode` call (an option A extraction, 02 §1.2) |
| `src/slic3r/GUI/GLCanvas3D.hpp` | declaration of `GLCanvas3D::render_offscreen(w, h, rgba)` | Offscreen capture for `render.*`. The body is in `src/aislicer/render/CanvasCapture.cpp`: as a member it can call the private `_render_scene()`, and no upstream source file changes ([spike](spikes/preview-capture.md)) |
| `src/slic3r/GUI/Plater.hpp`, `Plater.cpp` | `Plater::export_stl` takes an optional `path` (a folder for `multi_stls`), used instead of its file dialog | `model.export_stl` writes where the agent says, through the same export code |
| `src/slic3r/GUI/Plater.hpp`, `Plater.cpp` | public `Plater::export_gcode_3mf_to(path, export_all)`: the part of `export_gcode_3mf()` after its file dialog, moved out; `export_gcode_3mf()` calls it | `export.sliced_3mf` writes the sliced file through the same code as Export plate sliced file |
| `src/slic3r/GUI/Plater.hpp`, `Plater.cpp` | public `Plater::apply_plate_settings(...)`: the Plate Settings dialog's OK handler, moved out of `open_platesettings_dialog`, which now calls it with the dialog's choices; `Plater.hpp` includes `ParameterUtils.hpp` for `LayerPrintSequence` | `plates.set_settings` applies plate settings exactly as the dialog does |
| `src/slic3r/GUI/Gizmos/GLGizmoCut.hpp` | declarations of `update_object_cut_id` and `synchronize_model_after_cut`, defined in `GLGizmoCut.cpp`, and the include of `libslic3r/ObjectID.hpp` they need | `model.cut` calls them around a cut as `perform_cut` does. Declared in the header rather than copied, so the cut-id rules stay upstream's; if upstream makes them static, the merge fails to compile here instead of the link failing |
| `src/slic3r/Utils/Moonraker.hpp` | `Moonraker::start_print(msg, filename)` moved from private to public | `printer.start_print` starts a file already on a Moonraker printer with upstream's own request instead of a copy of it |
| `localization/i18n/list.txt` | `src/aislicer/tools/SettingsTools.cpp`, `PresetTools.cpp`, `ProjectTools.cpp`, `PrinterTools.cpp` | Their confirmation dialog strings are extracted for translation |

## Elegoo account (M7)

| File | Change | Why |
|---|---|---|
| `src/libslic3r/PrintConfig.hpp`, `PrintConfig.cpp` | `htElegooCloud` appended to `PrintHostType`, key `elegoo_cloud`, label "Elegoo account (cloud)" | The connection type of a printer reached through the Elegoo account (02 §6). Appended, so the stored values of the other types and the Connection dialog's choice index (enum order = list order) stay as they were |
| `src/slic3r/Utils/PrintHost.cpp` | `get_print_host` makes an `AISlicer::elegoo::ElegooCloudHost`; `get_print_host_webui` returns its static page | The host behind the Print button and the printer tools; `print_host` holds a serial number, which must never be loaded as a URL |
| `src/slic3r/GUI/PhysicalPrinterDialog.cpp` | Browse lists the account's printers; Login/Test opens the Elegoo sign-in when no session is open; the key, web UI and certificate fields are hidden for the type | Sign-in and printer choice where upstream's cloud hosts (SimplyPrint, 3DPrinterOS) have theirs |
| `src/slic3r/GUI/Plater.cpp` | in `send_gcode_legacy`, after the send dialog: `ElegooCloudHost::prepare_send` | The bed type and, before a start, the CANVAS mapping shown to the person |
| `src/CMakeLists.txt` | copies the Agora RTM libraries (a global property set by `src/aislicer/CMakeLists.txt`) next to the app after each build, installs them, and adds `$ORIGIN` to the Linux install rpath | The closed library elegoo-link starts prints through; it is never committed |
| `deps/CMakeLists.txt` | includes `PahoMqttCpp`, `ixwebsocket` and `elegoolink`, and adds `dep_elegoolink` to the deps target | The SDK and its dependencies |

## Reached without a hook

These upstream behaviours are used as they are:

- **Dialogs**: one `wxModalDialogHook` (`src/aislicer/AutomationScope.cpp`) answers modal dialogs
  while an agent call or job runs ([spike](spikes/modal-dialog-hook.md)).
- **Slicing**: `slice.start` sends the Slice button's own event (`EVT_GLTOOLBAR_SLICE_PLATE`, or
  `EVT_GLTOOLBAR_SLICE_ALL` for all plates) to the Plater, so `on_action_slice_plate` and
  `on_action_slice_all` run unchanged; a slice of all plates ends when
  `Plater::is_background_process_slicing()` turns false. `slice.cancel` calls
  `BackgroundSlicingProcess::stop()` as the slicing notification's Cancel does.
- **Plates**: `Plater::add_plate`, `delete_plate`, `select_plate`, `rename_plate`; objects move between
  plates through `Selection::translate` and `GLCanvas3D::do_move`, as a drag does.
- **Output**: `Plater::export_3mf_copy` for `export.3mf`; `GLCanvas3D::export_toolpaths_to_obj` for
  `export.toolpaths_obj`.
- **Slice and export completion**: `EVT_PROCESS_COMPLETED` is defined in `Plater.cpp` with no
  declaration elsewhere (its `wxDEFINE_EVENT` has internal linkage), so other files cannot bind it.
  The EventHub (`src/aislicer/EventHub.cpp`) observes it with a `wxEventFilter` matched by event
  class (`SlicingProcessCompletedEvent`, and `SlicingStatusEvent` for progress) and lets every event
  through to the Plater. An export runs the background process again and ends with the same event;
  a failed export carries an `ExportError`.
- **Settings**: `Tab::apply_preset_config_values`, upstream's transactional batch write. Object,
  part and height-range settings: the `ModelConfig` itself, then
  `ObjectList::object_config_options_changed` and `Plater::changed_object`.
- **Import**: `Plater::load_files`.
- **Projects**: `Plater::new_project`, `load_project`, and `save_project` after
  `set_project_filename` (Save As without its dialog).
- **Model and parts**: the Selection and `GLCanvas3D::do_move/do_rotate/do_scale/do_mirror` as the
  manipulation panel uses them; `Selection::clone`; `Plater::arrange`, `orient`,
  `fill_bed_with_instances`, `increase_instances`, `split_object`, `split_volume`,
  `remove_selected`; the object list's `load_generic_subobject`, `load_modifier`, `merge`,
  `set_extruder_for_selected_items`, `reorder_volumes_and_get_selection`, `add_layer_root_item`.
- **Presets**: `presets.select` sends the sidebar combo box its own `wxEVT_COMBOBOX`, so
  `Plater::priv::on_select_preset` runs unchanged; a print preset, whose box is the print tab's
  `TabPresetComboBox`, goes to `Tab::select_preset` as that box does; unsaved edits are first resolved with
  `Tab::cache_config_diff` and `PresetCollection::discard_current_changes`, which is what the
  Unsaved Changes dialog's Transfer and Discard do. Saving uses `Tab::save_preset(name, detach)`
  after the Save dialog's own `check_preset_name`. Filament slots: `Sidebar::add_filament`,
  `delete_filament`, `PlaterPresetComboBox::sync_colour_config`.
- **Painting**: a `TriangleSelector` of the part's mesh holding its paint, `select_patch` with the
  height range cursor or `set_facet`, then `FacetsAnnotation::set` and what the painting gizmos'
  `update_model_object` calls; `GLGizmosManager::reset_all_states` closes an open gizmo first.
- **Cut**: `Cut::perform_with_plane` and `Plater::apply_cut_object_to_model`, as `GLGizmoCut3D::perform_cut`
  calls them. Its two helpers `update_object_cut_id` and `synchronize_model_after_cut` have external
  linkage in `GLGizmoCut.cpp` but no header, so `src/aislicer/tools/PaintTools.cpp` declares them;
  a merge that makes them `static` shows up as a link error.
- **Lay flat**: `lay_on_face_planes`, `find_largest_plane`, `find_plane_by_normal` (`LayOnFace.hpp`)
  and `Selection::flattening_rotate` with `GLCanvas3D::do_rotate`, as the Lay on face gizmo does.
- **Paint render**: `GLGizmosManager::open_gizmo` for the painting gizmo under
  `Plater::SuppressSnapshots`, so `GLCanvas3D::render_offscreen` draws the gizmo's paint.
- **Printers**: printer presets with a `print_host` (Orca keeps the connection in the printer
  preset, `PhysicalPrinterDialog`), `PrintHost::get_print_host`, `PrintHost::test`, and the static
  `PrintHostJobQueue::upload_job` that the GUI's upload queue runs, called on an AISlicer thread.
  For the CC2, `ElegooLink::get_sn`/`test` (serial number) and the default access code `123456`
  (`ELEGOO_CC2_DEFAULT_TOKEN`); `is_cc2` in `PrinterTools.cpp` repeats ElegooLink's private
  `classify_printer_model` rule ("Elegoo Centauri" ending in 2), so a change there must be copied.
  The log scrubber replaces the formatters of `Slic3r::g_log_sink` and `g_console_log_sink`
  (`libslic3r/utils.cpp`, external linkage but no header, so `src/aislicer/PrinterLogic.cpp`
  declares them) with the same line formats plus scrubbing; a rename shows up as a link error, a format change upstream needs the copy updated.
  Besides known secrets it masks the rest of any line naming `printhost_apikey`,
  `printhost_password` or `print_host`, which covers `update_diff_values_to_child_config`'s debug
  line (`PrintConfig.cpp`) logged before any secret is known.
- **Change notifications**: a `wxTimer` in the EventHub compares the undo stack and the preset
  selection with the last look (02 §9).
