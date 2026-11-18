# 01 Feasibility report

Pinned to upstream `3838002`. Functions marked *(unverified)* were not read in the pinned source.

## How GUI actions are wired today

The pattern the action layer relies on (option A in 02-architecture.md):

- **Menus** are lambdas in `MainFrame` that call a public `Plater` method, for example
  `[this](wxCommandEvent&) { if (m_plater) m_plater->load_project(); }` (`MainFrame.cpp:3052`).
- **Keyboard shortcuts** dispatch in a `switch` to the same methods
  (`case Shortcut::OpenProject: m_plater->load_project();`, `MainFrame.cpp:925`).
- **Toolbar buttons and canvas actions** post wx events (`EVT_GLTOOLBAR_SLICE_ALL`, ...) that
  `Plater::priv` binds (`Plater.cpp:8263-8271`) to `on_action_*` handlers
  (`on_action_slice_all`, `Plater.cpp:14109`).
- **Public `Plater` methods** forward to `Plater::priv`, which holds the logic (`Plater::send_to_printer`
  calls `p->on_action_send_to_printer`, `Plater.cpp` near `:20093`).
- **File dialogs live in the public method**, the work below it: `Plater::export_gcode`
  (`Plater.cpp:19995`) shows `wxFileDialog` (around `:20041`) and then calls
  `p->export_gcode(output_path, path_on_removable_media)` (around `:20068`).
- **Object list operations** are `ObjectList` methods (`GUI_ObjectList.hpp`) called from context menus;
  **settings edits** go from a widget through `Tab::load_key_value` (used by
  `apply_preset_config_values`, `Tab.cpp:1707`).

So for most features a callable function sits directly below the GUI handler; where the dialog and the
work are in one function (as in `export_gcode`), a small public wrapper is added (02-architecture.md,
section 10).

## Verdict key

"1:1" means an existing function does the whole job and the action only
adapts arguments. "Redesign" means the GUI feature is interactive (mouse, gizmo, dialog) and needs a
semantic equivalent. "Out of scope" means not in v1, with the reason.

## Settings

| Capability | Verdict | Wraps / evidence |
|---|---|---|
| Enumerate every print, filament, printer option with type, range, enum, tooltip, mode, category | 1:1 | `print_config_def` (`src/libslic3r/PrintConfig.cpp`, 1,021 `add` calls including CLI options), `ConfigOptionDef` (`src/libslic3r/Config.hpp:2315`): `opt_key`, `type`, `nullable`, `label`, `full_label`, `category`, `tooltip`, `sidetext`, `multiline`, `is_code`, `readonly`, `mode`, `enum_values`/`enum_labels`, `default_value`, `min`/`max` (around `:2601`). Schema is generated, never hand-written. |
| Which options belong to which preset type | 1:1 | `preset_type_options(m_type)` used inside `Tab::apply_preset_config_values` (`Tab.cpp:1707`) |
| Set one or many settings on the edited preset | 1:1 | `Tab::apply_preset_config_values` (`Tab.cpp:1707`): validates, applies atomically, rolls back, updates dirty state and Plater. |
| Get current value / dirty state | 1:1 | `PresetCollection::get_edited_preset()`, `current_is_dirty()`, `current_dirty_options()` (`src/libslic3r/Preset.hpp:895-902`) |
| Select process / printer / filament preset | 1:1 with a policy | `Tab::select_preset` (`Tab.cpp:7537`) can open the unsaved-changes dialog. The MCP call takes an explicit `on_unsaved` policy (`fail`, `transfer`, `discard`) instead of a dialog; see 02-architecture.md, section 5. |
| Save preset / save as | 1:1 | `PresetCollection::save_current_preset` (`Preset.hpp:704`); GUI path is `Tab::save_preset` (unverified line). The name dialog is replaced by a `name` argument. |
| Compare presets | 1:1 (data), GUI dialog not reused | `Tab::compare_preset` (`Tab.cpp:8236`) opens a dialog. The action computes `DynamicPrintConfig::diff` between the two presets' configs and returns JSON. |
| Per-object / per-part / per-height-range settings | 1:1 | `ModelObject::config`, `ModelVolume::config`, layer ranges (`ModelConfig`), edited in the GUI via `ObjectList::get_item_config` (`GUI_ObjectList.hpp:364`). Same validation as presets must be applied by the action (strict deserialize). |
| Undo of preset edits | **Not available upstream** | The undo stack stores Model, Selection, gizmos and the plate list only (`UndoRedo::Stack::take_snapshot`, `src/slic3r/Utils/UndoRedo.hpp:140-142`). Preset edits are not undoable in the GUI either. Exception to "every mutating action snapshots": settings tools return the previous values so the agent can revert. |

## Project and model

| Capability | Verdict | Wraps / evidence |
|---|---|---|
| New project | 1:1 | `Plater::new_project(skip_confirm, silent)` (`Plater.hpp:382`) |
| Open 3MF project | 1:1 with prompt policy | `Plater::load_project` (`Plater.hpp:384`) via `load_files` |
| Save project / save as | 1:1 with path argument | `Plater::save_project(saveAs)` (`Plater.hpp:385`) opens a file dialog on save-as; the action calls `Plater::export_3mf(path, ...)` (`Plater.hpp:604`) and then updates the project path. Exact sequence to be confirmed in M2. |
| Import STL/STEP/3MF/OBJ | 1:1 with prompt policy | `Plater::load_files(const std::vector<fs::path>&, LoadStrategy, ask_multi)` (`Plater.hpp:462`). The implementation `Plater::priv::load_files` (`Plater.cpp:8992`) contains about 20 modal prompts (lines 9059-10444: mesh repair, STEP mesh dialog, "load as single object", zero-volume, modified G-code in 3MF, printer sync). All are answered by the prompt policy. |
| Delete object(s) | 1:1 | `Plater::delete_object_from_model(obj_idx)` (`Plater.hpp:563`), `delete_all_objects_from_model` (`:564`), `remove(obj_idx)` (`:555`) |
| Duplicate / instances | 1:1 on selection | `Plater::clone_selection` (`:779`), `increase_instances(num)` (`:567`), `fill_bed_with_instances` (`:571`). Selection must be set first; the action sets it. |
| Move / rotate / scale / mirror | 1:1 on model | `ModelInstance::set_offset/set_rotation/set_scaling_factor` then `Plater::changed_object(obj_idx)` (`:623`); `Plater::mirror(Axis)` (`:783`) on selection. |
| Auto-orient, arrange | 1:1 | `Plater::orient()` and `Plater::arrange()` (`:739-740`) run as Jobs on the plater worker. The action waits for the job to finish. |
| Split / merge | 1:1 | `Plater::split_object(obj_idx)` (`:785`), `split_volume` (`:786`) |
| Multi-plate | 1:1 | `Plater::add_plate` (`:880`), `delete_plate` (`:882`), `select_plate` (`:873`), `get_partplate_list` (`:848`) |
| Modifiers, negative volumes, support enforcer/blocker volumes | 1:1 with argument mapping | `ObjectList::load_generic_subobject(type_name, ModelVolumeType, interactive)` (`GUI_ObjectList.hpp:322`) adds a primitive; `load_modifier(files, object, added, type)` (`:320`) loads a mesh as a modifier. Exact `interactive=false` behaviour to be verified. |
| Height range modifiers | 1:1 | `ObjectList::add_layer_range_after_current` (`GUI_ObjectList.hpp:407`) and the object's `layer_config_ranges`. The action writes ranges directly and calls the ObjectList refresh. |
| Filament assignment per object/part | 1:1 | `ObjectList::set_extruder_for_selected_items` (`GUI_ObjectList.hpp:500`); `ModelVolume::extruder_id()` for reading. |
| Undo / redo | 1:1 | `Plater::undo/redo` (`Plater.hpp:651-652`), `TakeSnapshot` (`Plater.hpp:983`) |

## Slicing

| Capability | Verdict | Wraps / evidence |
|---|---|---|
| Slice current plate | 1:1 | `Plater::reslice()` (`Plater.hpp:614`) |
| Slice all plates | 1:1 | `Plater::priv::on_action_slice_all` (`Plater.cpp:14109`), triggered by posting `EVT_GLTOOLBAR_SLICE_ALL` (`Plater.cpp:8271`) |
| Job state | 1:1 | `BackgroundSlicingProcess::state()` (`BackgroundSlicingProcess.hpp:179-195`: INITIAL, IDLE, STARTED, RUNNING, FINISHED, CANCELED, EXIT) |
| Completion and errors | 1:1 | `EVT_PROCESS_COMPLETED` with `SlicingProcessCompletedEvent::StatusType {Finished, Cancelled, Error}` and an `exception_ptr` (`BackgroundSlicingProcess.hpp:50-61`); handled in `Plater::priv::on_process_completed` (`Plater.cpp:13667`). AISlicer binds its own handler in addition. |
| Progress | 1:1 | `EVT_SLICING_UPDATE` / `Plater::priv::on_slicing_update` (`Plater.cpp:13471`) |
| Cancel | 1:1 | `BackgroundSlicingProcess::stop()` (`:150`). Must run on the UI thread and must never be awaited from a thread the slicing worker waits on (see risks). |
| Warnings | 1:1 | `GCodeProcessorResult::warnings` (`SliceWarning`, `src/libslic3r/GCode/GCodeProcessor.hpp:272,398`), text via `Plater::get_slice_warning_string` (`Plater.hpp:456`) |
| Statistics (time, filament, weight, cost, per-feature) | 1:1 | `PrintStatistics` (`src/libslic3r/Print.hpp:960`), `PrintEstimatedStatistics` (`GCodeProcessor.hpp:85`, per-role times), per plate through `PartPlate::get_slice_result()` (`PartPlate.hpp:716`) |
| Is the result printable | 1:1 | `PartPlate::is_slice_result_ready_for_print()` (`PartPlate.hpp:684`) |

## Output

| Capability | Verdict | Wraps / evidence |
|---|---|---|
| Export G-code to a path | 1:1 plus a wrapper | `Plater::export_gcode(prefer_removable)` (`Plater.cpp:19995`) checks the plate's error state, updates the background process for the output-name template, shows `wxFileDialog`, then calls `Plater::priv::export_gcode(output_path, removable)` (around `:20068`), which is private. AISlicer adds a public `export_gcode_to(path, plate)` that runs the same checks and calls `priv::export_gcode`. `BackgroundSlicingProcess::schedule_export` (`BackgroundSlicingProcess.hpp:169`) is the lower layer it uses *(unverified that priv::export_gcode calls it)*. Non-current plates: select the plate first; whether a plate's cached result exports without reslicing is checked in M1. |
| Export 3MF | 1:1 | `Plater::export_3mf(path, strategy, plate_idx)` (`Plater.hpp:604`); `export_3mf_copy` used by the plugin host (`PluginHostApp.cpp`) |
| Export plate sliced file (.gcode.3mf) | 1:1 with path argument | `Plater::export_gcode_3mf(export_all)` (`Plater.hpp:585`) opens a dialog; underlying export through `export_3mf` with a sliced-file strategy (exact strategy flag unverified). |
| Export STL | 1:1 | `Plater::export_stl(...)` (`Plater.hpp:599`), dialog replaced by path |

## Visual feedback

| Capability | Verdict | Wraps / evidence |
|---|---|---|
| Render 3D model view to PNG | 1:1 for thumbnails, new code for arbitrary cameras | `GLCanvas3D::render_thumbnail_framebuffer` (`GLCanvas3D.hpp:1321`) renders plate objects into an FBO and reads pixels (`GLCanvas3D.cpp:7925`, `glReadPixels` at `:7985`). Used by `Plater::priv::generate_thumbnails` (`Plater.cpp:14666`). Camera choices beyond the thumbnail's need new code. |
| Render G-code preview by layer range, view type, camera preset | **Redesign (new code)** | No upstream path renders the preview to an image. Building blocks exist: `GCodeViewer::set_layers_z_range` (`GCodeViewer.hpp:575`), `set_view_type(libvgcode::EViewType)` (`:531`, types in `src/libvgcode/include/Types.hpp:100`), `Plater::get_preview_canvas3D` (`Plater.hpp:728`), `Camera` and `select_view(direction)` (`Plater.hpp:507`). AISlicer adds an FBO capture around the preview canvas render. Highest-risk M1 item; spike first. |

## Gizmo equivalents (semantic)

| Capability | Verdict | Evidence |
|---|---|---|
| Support painting by overhang angle | Redesign | Facets live in `ModelVolume::supported_facets` (`Model.hpp:933`). `TriangleSelector::set_facet(idx, EnforcerBlockerType)` (`TriangleSelector.hpp:393`). The gizmo's highlight-by-angle (`GLGizmoFdmSupports.cpp:90,125`) is visual only; the action computes facet normals itself and writes the selector. |
| Seam painting by rule | Redesign | `ModelVolume::seam_facets` (`Model.hpp:936`) |
| Color (MMU) painting by rule | Redesign | `ModelVolume::mmu_segmentation_facets` (`Model.hpp:939`) |
| Fuzzy skin painting | Redesign | `ModelVolume::fuzzy_skin_facets` (`Model.hpp:942`) |
| Facet selection rules | Redesign | Rules: by normal angle vs. Z, by height range, by bounding box, by explicit facet indices, by seed fill from a point (`TriangleSelector::seed_fill_select_triangles`, `:356`; `bucket_fill_select_triangles`, `:365`). |
| Cut by plane | 1:1 | `Plater::cut(obj_idx, instance_idx, plane_points, ModelObjectCutAttributes)` (`Plater.hpp:576`) |
| Text / emboss | Redesign, M6 | `GLGizmoEmboss.cpp` builds text volumes through jobs; no non-interactive API identified yet. Catalog entries `model.add_text` / `model.edit_text` are placeholders until the M6 design. |
| Flatten / lay on face | Redesign | Face choice expressed as "largest convex face" or a normal vector. |
| Simplify, mesh boolean, measure, assembly, brim ears, SVG, texture displacement, painted modifiers | **Open question** | These change the project, so the brief's "everything a user can do" includes them. Proposed: after v1 (M6+), in the order you need them. Measure is read-only and could become a query tool. See open question 12 in 04-roadmap.md. |

## Printer

| Capability | Verdict | Evidence |
|---|---|---|
| List configured printers / physical printers | 1:1 | `PresetBundle` printers and physical printers; `PrintHost::get_print_host(config)` (`src/slic3r/Utils/PrintHost.hpp:90`) |
| Upload G-code to Moonraker, OctoPrint, PrusaLink | 1:1 | `PrintHost` subclasses (`PrintHost.cpp:75-91`: `htMoonraker`, `htOctoPrint`, `htPrusaLink`, and 14 more). Upload via `PrintHostJob` and `PrintHostJobQueue::enqueue` (`PrintHost.hpp:144-156`) or `BackgroundSlicingProcess::schedule_upload` (`:172`). GUI path `Plater::send_gcode_legacy` (`Plater.cpp:21508`) shows `PrintHostSendDialog`. |
| Start print | 1:1 plus mandatory confirmation | `PrintHostPostUploadAction::StartPrint` (`PrintHost.hpp:23-28`). AISlicer shows its own confirmation dialog that the automation prompt policy cannot answer. |
| Bambu printers (cloud and LAN) | Out of scope v1 | See "Bambu network plugin boundary" below. |

### Bambu network plugin boundary

- The closed-source library `libbambu_networking` is downloaded at runtime into the data directory
  and loaded by `BBLNetworkPlugin` (`src/slic3r/Utils/BBLNetworkPlugin.cpp:114-121`: versioned and
  legacy `.so`/`.dll`/`.dylib` names). Its C interface is declared in
  `src/slic3r/Utils/bambu_networking.hpp` and wrapped by `NetworkAgent`
  (`src/slic3r/Utils/NetworkAgent.hpp`), with agent classes `BBLCloudServiceAgent` and
  `BBLPrinterAgent`.
- Functions behind the boundary (names from `NetworkAgent.hpp`): server connection and login
  (`connect_server`, `get_my_profile`), printer binding (`bind`, `unbind`), MQTT-style printer
  connection (`connect_printer`, `disconnect_printer`, `start_subscribe`, `send_message_to_printer`),
  printing (`start_print`, `start_local_print`, `start_local_print_with_record`,
  `start_send_gcode_to_sdcard`, `start_sdcard_print`), cloud settings sync (`put_setting`,
  `get_setting_list`), certificates (`check_cert`), camera (`get_camera_url`).
- Everything above is out of reach for inspection, so AISlicer cannot guarantee behaviour or
  confirmation semantics there. Slicing for Bambu printer profiles is unaffected (it is libslic3r).
- Printer agents (`docs/HLSD/printer-agent.md`) are the upstream path to non-Bambu device control;
  Moonraker has an agent (`MoonrakerPrinterAgent.cpp`) as well as a `PrintHost`.

## What already exists and could be reused

- **CLI mode** (`src/OrcaSlicer.cpp`, options in `PrintConfig.cpp`: `slice`, `export-3mf`, `arrange`,
  `orient`, `outputdir`, ...). It renders thumbnails without a window through a hidden GLFW context
  (`OrcaSlicer.cpp:142`, `:7569`). It is a batch pipeline, not an interactive session, so it does not
  meet "everything a user can do". Useful as an oracle in tests (slice the same input through CLI and
  through MCP and compare statistics).
- **`--datadir`** option (`OrcaSlicer.cpp:8286`): isolates test instances with zero code changes.
- **`HttpServer`** (`src/slic3r/GUI/HttpServer.hpp`): Boost.Beast, OAuth callbacks only, fixed port
  13618, accepts on `tcp::v4()` (all interfaces), handler receives a URL only. Not reusable for MCP,
  but it proves Beast is available in the dependency tree.
- **Python plugin host** (`src/slic3r/plugin/host/`): read-mostly model bindings
  (`PluginHostModel.cpp`), presets with staged updates (`PluginHostPresets.cpp`), slicing graph
  hooks (`PluginHostSlicing.cpp`). Its model API cannot mutate objects today.

## Out of scope for v1

- Bambu cloud/LAN printing, AMS, camera, device page (closed plugin).
- SLA (Orca is FFF-focused; SLA code paths exist but are not a target).
- Account login, cloud sync, Orca Cloud, MakerWorld.
- The G-code viewer app mode (`GCODEVIEWER_APP_KEY`).
- The gizmos listed above as an open question, until you decide.
- Windows and macOS builds (the code should stay portable, but only Linux is built and tested).
