# 03 MCP tool catalog

Pinned to upstream `3838002`.

## Conventions

- **Names** are `domain.verb`. MCP clients that disallow dots get `domain_verb` from the adapter.
- **Ids.** Objects, volumes and instances are addressed by their stable `ObjectID`
  (`ModelObject::id().id`, the same id `orca.host` exposes in `PluginHostModel.cpp:50,97,139`). Ids
  survive reordering and undo; an id that names nothing in the current project returns `NOT_FOUND`. Plates are 0-based indices. Filament slots are
  1-based, as in the UI and the preset plugin API.
- **Common optional inputs** on every tool: `timeout_ms` (integer), and on mutating tools
  `dry_run` (validate only, no change) where noted.
- **Common output** on every tool: `diagnostics: [{kind, message, answer?}]`.
- **M** = mutating (takes one undo snapshot unless noted), **R** = read-only.
- **Wraps** names the upstream function the action calls. A name marked *(unverified)* was not read in
  the pinned source and must be confirmed before implementation.
- `settings.set` rejects credential keys and asks for human confirmation on code settings (rule in
  02-architecture.md, section 6).
- Schemas below use a compact notation: `name: type` with `?` for optional, `=` for default,
  `enum(a|b)` for enums. The milestone-1 tools are also given as full JSON Schema at the end.

## Session and meta

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `app.info` | – | `version, upstream_commit, data_dir, gl {vendor, renderer, version}, mcp_protocol` | `PluginHostApp.cpp` `app_info`, `gl_info` logic | R |
| `app.capabilities` | – | list of tool names, schema versions, feature flags (render available, printers enabled) | registry | R |
| `project.undo` | `steps?: int=1` | undo/redo labels | `Plater::undo` (`Plater.hpp:651`), after showing the Prepare tab, where the GUI offers undo; `BUSY` while a job runs | M (no new snapshot) |
| `project.redo` | `steps?: int=1` | undo/redo labels | `Plater::redo` (`:652`); `BUSY` while a job runs | M (no new snapshot) |
| `project.history` | – | undo/redo labels | `Plater::undo_redo_string_getter` (`:655`) | R |

Resources: `aislicer://project/state` (the `project.state` document, with update notifications), and
the slicing knowledge base: `aislicer://knowledge` lists its documents (failure modes, print physics,
trade-offs, each with the setting keys it involves), `aislicer://knowledge/<folder>/<name>` is one
(`text/markdown`). The knowledge documents come from
[orcaslicer-mcp](https://github.com/maxellis/orcaslicer-mcp) by Max Ellis (AGPL-3.0-only) and are
compiled into the adapter (`tools/aislicer-mcp/knowledge/`, `src/knowledge.rs`): read-only, a fixed
set, readable without a running AISlicer.

## Settings and presets

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `settings.search` | `query: string, preset_type?: enum(print|filament|printer), mode?: enum(simple|advanced|develop), limit?: int=25` | `[{key, label, category, preset_type, type, sidetext}]` | `print_config_def` walk; matching on key, label, full_label, tooltip | R |
| `settings.describe` | `keys: string[]` | per key: generated JSON Schema, `tooltip, category, mode, min, max, enum_values, enum_labels, default, preset_type` | `ConfigOptionDef` (`Config.hpp:2315`) | R |
| `settings.get` | `keys: string[], scope?: {preset_type} | {object_id, volume_id?, layer_range?: [z0,z1]}` | presets: `{key: {value, preset_type, preset, is_dirty}}`; objects: `{key: {value, is_set, inherited_from?: object|presets}}`; credential keys (`printhost_*`, `print_host*`) come back as `"<set>"`/`"<empty>"` (02 §6) | `PresetCollection::get_edited_preset().config`; `ModelObject/ModelVolume::config`, `layer_config_ranges` | R |
| `settings.set` | `values: {key: string|number|bool|array}, scope?: same as get, dry_run?: bool` | `{applied: {key: {previous, value}}, side_effects: [key]}` | presets: `Tab::apply_preset_config_values` (`Tab.cpp:1707`); per object/part/range: the keys `SettingsFactory::get_options` offers (plus `layer_height` for a range; `extruder` goes through `model.set_filament`), parsed with `set_deserialize_strict`, then `ObjectList::object_config_options_changed` and `Plater::changed_object` | M (presets: no snapshot, see 02 §8) |
| `settings.reset` | `keys: string[], scope?` | as `set` | presets: write the selected (saved) preset value through `apply_preset_config_values`; objects: erase key from `ModelConfig` | M |
| `settings.dirty` | `preset_type?` | `{type: {preset, keys}}` | `PresetCollection::current_dirty_options` (`Preset.hpp:898`) | R |
| `presets.list` | `preset_type: enum(print|filament|printer), compatible_only?: bool=true, limit?: int=1000` | `{presets: [{name, alias, inherits, is_system, is_user, is_project, is_default, is_compatible, is_selected}], truncated}` | `PresetCollection` iteration of visible presets | R |
| `presets.active` | – | `{printer, print, filaments: [{slot, name, color}], dirty: {printer, print, filament}}` | `PresetBundle::filament_presets`, `project_config` `filament_colour` and collections | R |
| `presets.select` | `preset_type, name: string, filament_slot?: int=1, on_unsaved?: enum(fail|transfer|discard)=fail` | `{selected, changed}` | printer and filament: the sidebar `PlaterPresetComboBox`'s own `wxEVT_COMBOBOX`, so `Plater::priv::on_select_preset` and `Tab::select_preset` (`Tab.cpp:7537`) run unchanged; print: `Tab::select_preset`, as the print tab's `TabPresetComboBox` calls it. Edits it would drop (its own type's, and dependent presets that become incompatible, as `Tab::select_preset` decides) are resolved first: `fail` returns `CONFLICT` with the keys, `discard` is `discard_current_changes`, `transfer` is `Tab::cache_config_diff` then discard (refused, as the dialog does, for printers and for a filament of another `filament_type`) | M (preset) |
| `presets.save` | `preset_type, name?: string (save as), detach?: bool=false, overwrite?: bool=false` | `{name}` | `Tab::save_preset(name, detach)` (`Tab.hpp:386`) after the Save dialog's `check_preset_name` (`SavePresetDialog.hpp:36`); another existing preset's name needs `overwrite` | M (preset) |
| `presets.discard_changes` | `preset_type?` (default all) | `{discarded: [type]}` | `PresetCollection::discard_current_changes`, then `GUI_App::load_current_presets` | M (preset) |
| `presets.compare` | `preset_type, a: string, b: string` | `{differences: [{key, a, b}]}` | `DynamicPrintConfig::diff` on the two presets' configs | R |
| `presets.delete` | `preset_type, name` | `{deleted}` | `PresetCollection::delete_preset` (`Preset.hpp:728`) of a user or project preset that is not selected and that nothing inherits; requires human confirmation | M (preset) |
| `filaments.set_count` | `count: int` | `{filaments}` | the sidebar's + and - buttons: `Sidebar::add_filament`, `delete_filament` (`Plater.hpp:219`) | M (preset) |
| `filaments.set_color` | `slot: int, color: "#RRGGBB"` | `{filaments}` | the colour picker's `PlaterPresetComboBox::sync_colour_config` (`filament_colour` in `project_config`, not a preset setting) and `EVT_FILAMENT_COLOR_CHANGED` | M (preset) |

## Project

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `project.new` | `discard_unsaved?: bool=false` | – | `Plater::new_project(skip_confirm, silent)` (`Plater.hpp:382`); `CONFLICT` while the project or its presets have unsaved changes, unless `discard_unsaved` | M (project separator) |
| `project.open` | `path: string, load?: enum(all|geometry_only)=all, discard_unsaved?: bool=false, trust_project_gcode?: bool=false` | `project_state` | `all`: `Plater::load_project` (`:384`), after the 3MF's presets are read with `Model::read_from_archive(LoadConfig)` and checked with `PresetBundle::validate_presets` and `different_settings_to_system` (load_project ignores the answers of its own "Modified G-code" prompts, so the check comes first): customized presets or changed code settings return `CONFIRMATION_REQUIRED` unless trusted, and are shown to the user when trusted. `geometry_only`: `load_files(LoadModel)`, one undo step | M |
| `project.save` | `path?: string (save as), overwrite?: bool=false` | `{path}` | `Plater::set_project_filename(path)` then `save_project(false)`; the old name is restored when the save fails | R (file only) |
| `project.state` | `include?: enum(objects|plates|presets|all)=all` | object tree (objects, volumes with type, instances with transform, per-object config keys, painted kinds `painted` and a digest of each kind's painted data `paint`), plates, active presets, dirty flags, project path | `Plater::model()`, `get_partplate_list` | R |

## Model

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `model.import` | `paths: string[], as_single_object?: bool=false, plate?: int, auto_arrange?: bool=true, repair?: bool=true` | `{objects: [{object_id, name, volumes, bbox}]}` | `Plater::load_files(paths, LoadStrategy::LoadModel, ask_multi=false)` (`Plater.hpp:462`), prompt rules for the import dialogs | M |
| `model.delete` | `object_ids: int[]` or `all: true` | – | select + `Plater::remove_selected` (the Delete key; `delete_object_from_model` leaves the object list entries behind), `all`: `delete_all_objects_from_model` (`:564`) | M |
| `model.duplicate` | `object_id, count: int=1, arrange?: bool=true` | `{instance_ids}` | select + `Plater::increase_instances(count)` (`:567`) | M |
| `model.clone` | `object_ids, count?: int=1` | `{object_ids}` | select + `Selection::clone(count)` (`Plater::clone_selection` only opens the Clone dialog) | M |
| `model.fill_plate` | `object_id` | `{instance_ids}` | `Plater::fill_bed_with_instances` (`:571`) | M |
| `model.transform` | `target: {object_id, instance_id?} | {volume_id}, translate?: [x,y,z], rotate_deg?: [x,y,z], scale?: number|[x,y,z], size_mm?: [x,y,z], mirror?: enum(x|y|z), mode?: enum(absolute|relative)=relative` | `{object}` | the Selection's `mirror/rotate/scale/translate` then `GLCanvas3D::do_mirror/do_rotate/do_scale/do_move`, as the manipulation panel does; objects stay on the bed (`changed_object` always drops them), so there is no `drop_to_bed` | M |
| `model.lay_flat` | `object_id, face?: enum(largest|lowest_cg)=largest` or `normal: [x,y,z]` (world) | `{face: {normal_object, area_mm2}, rotation_deg, object}` | the Lay on face gizmo's candidate faces, `lay_on_face_planes` (`LayOnFace.hpp`): `largest` is `find_largest_plane`, `normal` is `find_plane_by_normal` after the instance rotation, `lowest_cg` the face nearest to the centre of mass; then select + `Selection::flattening_rotate` and `GLCanvas3D::do_rotate`, as a click on the face does. No face (a sphere) is `PRECONDITION_FAILED` | M |
| `model.auto_orient` | `object_ids?: int[] (default all)` | rotations | select + `Plater::orient()` (`:740`), job waited | M |
| `model.arrange` | `plate?: int|"all"` | positions | `Plater::arrange()` (`:739`) with the arrange settings the GUI's arrange dialog keeps (no spacing or rotation input), job waited | M |
| `model.split` | `object_id, into?: enum(objects|parts)=objects` | new ids | select + `Plater::split_object()` (`:785`; the `split_object(obj_idx)` overload is declared but not defined), `split_volume` (`:786`) | M |
| `model.merge` | `object_ids` | `{object_id}` | select + `ObjectList::merge(true)` | M |
| `model.rename` | `object_id|volume_id, name` | – | the object list's rename: `ObjectDataViewModel::SetName`, then `ObjectList::update_name_in_model` | M |
| `model.set_printable` | `object_id, instance_id?, printable: bool` | – | `ModelInstance::printable` + `changed_object` | M |
| `model.add_part` | `object_id, type: enum(part|negative|modifier|support_enforcer|support_blocker), shape: {primitive: enum(box|cylinder|sphere|slab|cone|disc|torus), size?: [x,y,z]} | {path: string}` | `{volume_id, object}` | primitive: `ObjectList::load_generic_subobject(type_name, ModelVolumeType, interactive=false)` (`GUI_ObjectList.hpp:322`), placed as the menu places it, `size` scales its bounding box; file: `ObjectList::load_modifier` (`:320`) and the rest of `load_subobject` without its file dialog. Place it afterwards with `model.transform` and its `volume_id` | M |
| `model.delete_part` | `volume_id` | – | select + `Plater::remove_selected` (the Delete key); the last solid part and the solid and negative parts of a cut object are refused with `PRECONDITION_FAILED` | M |
| `model.set_part_type` | `volume_id, type` | – | `ObjectList::change_part_type` without its dialog: the same checks, `ModelVolume::set_type`, `reorder_volumes_and_get_selection` | M |
| `model.height_ranges` | `object_id, ranges: [{z_min, z_max, settings?: {key: value}}]` (replaces) | `{object}` | `ModelObject::layer_config_ranges` from `get_default_layer_config` plus the settings, then the object list's layer items rebuilt (`GetLayerRootItem`, `add_layer_root_item`) | M |
| `model.set_filament` | `object_id|volume_id, slot: int` | – | select + `ObjectList::set_extruder_for_selected_items` (`:500`) | M |
| `model.cut` | `object_id, instance_id?, plane: {point: [x,y,z], normal: [x,y,z]} | {z: number}` (world, normal towards the upper part), `keep: enum(upper|lower|both)=both, connectors?: enum(none)` | `{objects: [{object_id, name, bbox}]}` | what `GLGizmoCut3D::perform_cut` does with the gizmo's defaults (keep both as objects, upper part placed on its cut, no connectors, `keep_painting` from the preferences): `update_object_cut_id`, `Cut::perform_with_plane` with the gizmo's cut matrix, `Plater::apply_cut_object_to_model`, `synchronize_model_after_cut` (`Plater::cut` is declared but not defined). A plane with all of the object on one side, or a zero normal, is `INVALID_ARGUMENT` | M |
| `model.add_text` | `object_id?` (none = new object), `text: string, font?: string, height_mm: number, depth_mm: number, type: enum(part|negative|modifier)=part, placement: {point: [x,y,z], normal: [x,y,z]} | {on_plate: [x,y]}` | `{volume_id}` | placeholder, M6: text volumes built by `GLGizmoEmboss` jobs *(no non-interactive API identified)* | M |
| `model.edit_text` | `volume_id`, any `model.add_text` field | – | placeholder, M6 | M |
| `model.export_stl` | `path, object_ids?: int[], separate?: bool, overwrite?: bool=false` | `{paths}` | `Plater::export_stl` (`:599`) with its `path` argument (upstream-hooks.md) | R (file only) |

## Painting (semantic gizmo equivalents)

The painting tools write `ModelVolume::{supported_facets, seam_facets, mmu_segmentation_facets,
fuzzy_skin_facets}` through a `TriangleSelector` holding the part's current paint, as the painting
gizmos do: an open gizmo is closed first (it keeps its own copy of the paint), then
`FacetsAnnotation::set`, `ObjectList::update_info_items`, for color
`PartPlateList::notify_instance_update`, and `Plater::changed_object`. The rule logic is
`src/aislicer/GizmoLogic.cpp`, unit-tested without a GUI.

```
target:  {object_id, volume_ids?: int[] (at most 1000)}
rule:    one of (world coordinates, where the object's first instance is)
  {overhang: {max_angle_deg: 0..90}}                      facets whose normal is within the angle of -Z
                                                          (inclusive; the gizmo's overhang highlight)
  {height:   {z_min, z_max}}                              facets crossing the slab, split at its faces
                                                          (the gizmo's height range brush, select_patch
                                                          with a HeightRange cursor)
  {box:      {min: [x,y,z], max: [x,y,z]}}                facets with all three corners inside
  {normal:   {direction: [x,y,z], tolerance_deg: 0..180}} facets whose normal is within the angle
  {facets:   {indices: int[] (1..100000 items)}}          original-mesh facet indices
  {seed:     {point: [x,y,z], angle_deg: 0..180}}         smart fill: from the facet nearest to the
                                                          point (within 1 mm), across edges whose
                                                          facets bend at most angle_deg
  {all: true}
combine: enum(add|replace|subtract) = add
  add       the matched area gets the state, over whatever it had
  replace   this kind of paint is cleared from the target parts first, then add
  subtract  this kind of paint is cleared from the matched area, whatever its state
```

Rules other than `height` set whole facets of the original mesh (`TriangleSelector::set_facet`),
which also drops finer brush strokes inside those facets. Coordinates are bounded to +/-100000 mm.
Only solid parts can be painted, as in the gizmos; a modifier, negative volume or support
enforcer/blocker in `volume_ids` is `INVALID_ARGUMENT`, a part of another object `NOT_FOUND`. A
rule that matches nothing changes nothing and takes no undo step: the result is
`{facets_painted: 0, area_mm2: 0}` with a warning diagnostic. `facets_painted` and `area_mm2`
describe the area the rule matched (original-mesh facets with some of it, and its world area).

| Tool | Extra input | Output | |
|---|---|---|---|
| `paint.supports` | `state: enum(enforce|block|clear)` | `{facets_painted, area_mm2}` | M |
| `paint.seam` | `state: enum(enforce|block|clear)` | same | M |
| `paint.color` | `slot: 0..32` (0 clears to the part's own filament); a slot above the filament count is `INVALID_ARGUMENT`, a slot with one filament `PRECONDITION_FAILED` (the gizmo needs two) | same | M |
| `paint.fuzzy_skin` | `state: enum(enable|clear)` | same | M |
| `paint.clear` | `target, kind: enum(supports|seam|color|fuzzy_skin|all)` | `{cleared: [kind]}`; nothing to clear takes no undo step | M |
| `paint.stats` | `target` | per kind and state (`enforce`/`block`, `enable`, color slots as `"2"`): `{facets, area_mm2}`, in total and per part (`volumes`) | R |

## Plates

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `plates.list` | – | `{plates: [{index, name, object_ids, locked, sliced, printable, settings: {bed_type, print_sequence, first_layer_print_sequence, other_layers_print_sequence, spiral_mode}}], current_plate}` (the same entries as `project.state`'s `plates`) | `PartPlateList`, `PartPlate::is_slice_result_valid`, `is_slice_result_ready_for_print` and the plate settings getters | R |
| `plates.add` | `name?` | `{index}` | `Plater::add_plate` (the toolbar's Add plate; it selects the new plate), then `Plater::rename_plate`; `PRECONDITION_FAILED` at the plate cap (`can_add_plate`) | M |
| `plates.delete` | `index` | `{plates}` | `Plater::delete_plate(index)`, which deletes the plate's objects too; the last plate is refused (`can_delete_plate`) | M |
| `plates.select` | `index` | `{current_plate}` | `Plater::select_plate`, as a click on the plate; a switch is one undo step (02 §8) | M |
| `plates.move_objects` | `object_ids, to_plate` | `{plates}` | each instance moved by the difference of the plate origins (`PartPlate::get_origin`), through `Selection::translate` and `GLCanvas3D::do_move`, as dragging it onto the other plate does; plate membership follows the position. An instance on no plate is refused | M |
| `plates.set_settings` | `index, name?, bed_type?: enum(default|<curr_bed_type values>), print_sequence?: enum(default|by layer|by object), first_layer_print_sequence?: slot[], other_layers_print_sequence?: [{from_layer, to_layer, sequence: slot[]}], spiral_mode?: enum(default|off)` | the plate's `plates.list` entry | new public `Plater::apply_plate_settings`, the Plate Settings dialog's OK handler moved out of `open_platesettings_dialog` (upstream-hooks.md); fields left out keep their value; bed types the printer model lists as unsupported are refused, as the dialog leaves them out. Turning spiral mode on is not offered: the plate's `set_spiral_vase_mode` asks the person to change related settings (`show_spiral_mode_settings_dialog`) | M |

All plate tools except `plates.list` return `BUSY` while slicing runs (the GUI's plate buttons are
disabled then).

## Slicing

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `slice.start` | `plate?: int|"all"` (default current) | job status (`{job_id, state, ...}`, `all: true` for all plates) immediately | the Slice button's `EVT_GLTOOLBAR_SLICE_PLATE` (`on_action_slice_plate`, then `Plater::reslice()`); all: the Slice all button's `EVT_GLTOOLBAR_SLICE_ALL` (`on_action_slice_all`). Slice all goes plate by plate: the Plater's completion handler starts the next plate, and the job ends when `Plater::is_background_process_slicing()` is false after a completion | M (no snapshot) |
| `slice.status` | `job_id?` | `{state, progress_pct, status_text, plate}` | `BackgroundSlicingProcess::state()` (`:195`), `EVT_SLICING_UPDATE` | R |
| `slice.wait` | `job_id?, timeout_ms?=600000` | final status, and the `slice.result` payload (`result`); for all plates every plate's (`results`, `{plate, sliced: false}` for a plate that is not sliced). A slice of all plates that left a plate with objects unsliced ends as `error` | EventHub waiter on `EVT_PROCESS_COMPLETED` | R |
| `slice.cancel` | `job_id?, timeout_ms?` | final job status | `BackgroundSlicingProcess::stop()` on the UI thread when it is not idle, as the slicing notification's Cancel does (`Plater::priv::init_notification_manager`); repeated until the job has ended, because slice all is idle for a moment between plates | M (no snapshot) |
| `slice.result` | `plate?: int` | `{printable, warnings: [{code, message, level}], errors, stats: {time_s, time_silent_s?, filament: [{slot, length_m, volume_cm3, weight_g, cost}], total_weight_g, total_cost, layers, per_feature_time_s: {role: s}}}` | `PartPlate::get_slice_result()` (`PartPlate.hpp:716`), `is_slice_result_ready_for_print` (`:684`), `GCodeProcessorResult::warnings` (`GCodeProcessor.hpp:398`), `PrintEstimatedStatistics` (`:85`), `PrintStatistics` (`Print.hpp:960`), `Plater::get_slice_warning_string` (`Plater.hpp:456`) | R |

| `slice.compare` | `a, b` (`.gcode` paths), `keys?: string[]` (≤ 200) | `{a, b: {path, time_s, layers, filament_mm[], filament_cm3[], filament_g, cost}, delta: {time_s, time_pct, layers, filament_mm, filament_g} (b - a), settings: [{key, a, b}] (the keys whose values differ, null where a file lacks one), keys_compared}` | `src/aislicer/SliceCompare.cpp`: the statistics and the config block OrcaSlicer writes into the G-code, read from the first 64 KiB and the last 1 MiB of each file (16 MiB when the config block is longer); both paths go through `check_read_path`. Default `keys`: the settings that change time, material use and strength. After orcaslicer-mcp's `compare_slices`, which slices variants itself; this one compares files the agent exported | R |

## Output

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `export.gcode` | `path: string, plate?: int, overwrite?: bool=false` | `{path, bytes}` | new public `Plater::export_gcode_to(path, plate)` wrapping `Plater::priv::export_gcode(output_path, removable)`, the call `Plater::export_gcode` (`Plater.cpp:19995`) makes after its file dialog; wait for `EVT_EXPORT_FINISHED` | R (file only) |
| `export.3mf` | `path` (`.3mf`), `overwrite?` | `{path, bytes}` | `Plater::export_3mf_copy`: the project save's layout (`SplitModel | ShareMesh | Silence`) without changing the project's name or dirty state. A project 3MF always holds every plate; the GUI has no single-plate project export, so there is no `plate` input | R (file only) |
| `export.sliced_3mf` | `path` (`.3mf`), `plate?: int|"all"` (default current), `overwrite?` | `{path, bytes, plate}` | new public `Plater::export_gcode_3mf_to(path, export_all)`, the part of `export_gcode_3mf` after its file dialog (strategy `Silence | SplitModel | WithGcode | SkipModel`, plus `WithStatistics` when the preference asks; upstream-hooks.md). Refused unless the plate is `is_slice_result_ready_for_export`, or for all `PartPlateList::is_all_slice_result_ready_for_export`, the conditions the GUI enables these exports on | R (file only) |
| `export.toolpaths_obj` | `path` (`.obj`; the `.mtl` goes next to it), `overwrite?` | `{path, bytes}` | `GLCanvas3D::export_toolpaths_to_obj` on the preview canvas, after `Plater::export_toolpaths_to_obj`'s own checks (FFF, preview loaded) and `has_toolpaths_to_export`; the current plate's toolpaths | R (file only) |

## Rendering (returns MCP image content, PNG)

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `render.model` | `plate?: int, camera?: enum(iso|top|bottom|front|rear|left|right)=iso | {eye: [x,y,z], target: [x,y,z]}, width?: int=1024, height?: int=768, show_bed?: bool=true, highlight?: {object_ids}` | PNG image + `{camera}` | `GLCanvas3D::render_offscreen` with the plater `Camera`: `select_view` for presets, `Camera::look_at(eye, target, up)` for a free camera, zoomed with `zoom_to_box` to fit the objects seen from that direction; `highlight` sets the drawn volumes' `GLVolume::selected` flags (the selection look) for that one picture | R |
| `render.preview` | `plate?: int, layers?: {from: int, to: int} | {z_from_mm, z_to_mm}, view_type?: enum(summary|feature_type|color_print|speed|height|width|volumetric_flow|layer_time|fan_speed|temperature|tool)=feature_type, camera?, width?, height?, show_travel?: bool=false, legend?: bool=true` | PNG image + legend as JSON | `GCodeViewer::set_layers_z_range` (`GCodeViewer.hpp:575`), `set_view_type` (`:531`, `libvgcode::EViewType`), preview canvas (`Plater::get_preview_canvas3D`, `Plater.hpp:728`), new `CanvasCapture` | R |
| `render.paint` | `object_id, kind: enum(supports|seam|color|fuzzy_skin), camera?, width?, height?` | PNG + `{object_id, kind, camera}` | the object selected and its painting gizmo opened (`GLGizmosManager::open_gizmo`) with snapshots suppressed, so the gizmo draws the paint inside the scene (`GLCanvas3D::_render_objects`), then `render_offscreen` framed on the object; the gizmo is closed and the selection restored afterwards. An open gizmo is closed. `color` with one filament is `PRECONDITION_FAILED` (the gizmo is not offered) | R |

Rendering tools switch the visible tab (3D view or preview) and restore it afterwards, because the
capture uses the canvas's GL context. Images are capped at 2048 x 2048.

## Printer

Printers are the printer presets that have a connection (`print_host`), as the printer's Connection
dialog stores it; the user sets them up in the GUI and the agent cannot change them (02 §6). Every
result of these tools passes the secret scrubber (02 §6, "Printing").

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `printer.list` | – | `{printers: [{name, preset, selected, host_type, host_url_redacted, can_upload, can_start, can_start_print, canvas, signed_in?}]}` | printer presets with a `print_host` (the selected one with its unsaved edits, as `Plater::send_gcode_legacy` sends); `PrintHost::get_print_host` (`PrintHost.hpp:90`). `preset` is the system preset it inherits from. `host_url_redacted` has user info and query values replaced by `***`. `can_start`: `start: true` works (the host's post-upload actions include StartPrint); `can_start_print`: `printer.start_print` works; `canvas`: an Elegoo Centauri Carbon 2, whose filaments come from CANVAS trays. `host_type` `elegoo_cloud`: a printer reached through the Elegoo account (02 §6), with `canvas` true, an empty `host_url_redacted` (its `print_host` is a serial number) and `signed_in`, whether AISlicer has an Elegoo session; only the person can sign in | R |
| `printer.test` | `name` | `{ok, message}` | `PrintHost::test` (`PrintHost.hpp:65`), off the UI thread. CC2: the request ElegooLink's test makes (`GET /system/info` with the access code), made by AISlicer with a 5 s connect and 10 s total timeout and without the test's app config write; UDP discovery runs first, and a printer in cloud mode fails at once with a message that names LAN-only mode (02 §6) | R |
| `printer.upload` | `name, plate?: int, filename?: string(1..255), group?: string(..255), storage?: string(..255), start?: bool=false, slot_map?: [{filament: 1..32, canvas_id: 0..15, tray_id: 0..15}] (..32), timeout_ms?` | `{job_id, slot_map?}` | the selected printer only (G-code is sliced for it; another is `PRECONDITION_FAILED`); the plate must be sliced. The plate is written to a temporary file as Export G-code does (`Plater::export_gcode_to`; a `.gcode.3mf` with `plateindex` when the printer has `use_3mf`), then `PrintHostJobQueue::upload_job` runs on an AISlicer thread. `filename` is one path component and a valid Windows file name (no `<>:"|?*`, trailing dot or space, or device name such as `CON`); the extension is added when missing; it defaults to the name Export G-code suggests. `start: true` asks the person first (`confirm_with_human`, showing printer, file, estimated time and filament); a refusal or no answer within the call's timeout returns `CONFIRMATION_DECLINED` with `details.job_id`, and the file is uploaded without starting. CC2: the upload is `ElegooLink`'s; the start is MQTT method 1020 (`Cc2Lan`, DECISIONS.md #22) after the upload, with the job in state `starting`; with a CANVAS connected the trays are read (method 2005) before the question and the mapping is shown in it: `slot_map` as given (every filament the plate uses, a loaded tray each, no tray twice), or AISlicer's match by type and colour (`PRECONDITION_FAILED` with `unmatched_filaments` and the trays when a filament has none). `print_layout` follows the plate's bed type (Textured PEI: textured). A CC2 in cloud mode is refused before anything is written, with or without `start` (02 §6). `elegoo_cloud`: the upload goes through the Elegoo account; with `start: true` the trays are read through the cloud before the question and mapped as for the CC2, and the host starts the print over RTM after the upload only when the person said Yes | M (`AI: printer.upload` only when `plate` switches the current plate) |
| `printer.upload_status` | `job_id` | `{job_id, printer, filename, state: queued|uploading|starting|finished|error|cancelled, progress_pct, start, started, error?}` | the upload job table (`PrinterLogic.hpp`); progress from curl's upload progress | R |
| `printer.cancel_upload` | `job_id` | the job's status | stops the upload through its progress callback; `CONFLICT` once the upload is done | M |
| `printer.start_print` | `name, remote_filename: string(1..1024), slot_map?, plate_type?: enum(textured|smooth)=textured, timeout_ms?` | `{started, slot_map?}` | always human-confirmed first (`CONFIRMATION_DECLINED` otherwise); Moonraker: `Moonraker::start_print` (`POST /printer/print/start`). CC2: the file's `color_map` (method 1046; a missing file is `NOT_FOUND`) gives the filaments to map, then as in `printer.upload`. `elegoo_cloud`: the same through the cloud (`getFileDetail`, `getCanvasStatus`, `startPrint`). Other hosts: `PRECONDITION_FAILED` | M |
| `printer.slots` | `name` | `{canvas_connected, trays: [{canvas_id, tray_id, status: empty|preloaded|loaded|error, filament_type, filament_name, color, usable}], plate?, proposed_slot_map?, unmatched_filaments?}` | CC2 only: MQTT method 2005, or the cloud's `getCanvasStatus` for `elegoo_cloud`. For the selected printer with a sliced current plate, the map `printer.upload` would use without `slot_map` | R |
| `printer.status` | `name` | `{online, state, progress_pct?, file?, layer?, total_layers?, remaining_s?}` | `elegoo_cloud` only (others: `PRECONDITION_FAILED`): the account's printer list and `getPrinterStatus`; `state` is idle, printing, preheating, leveling, homing, receiving_file, updating, emergency_stop, error, offline, unknown or busy | R |

At most four uploads run at once (`BUSY` beyond). `canvas_id` and `tray_id` are the printer's own
0-based numbers; the confirmation dialog shows them 1-based, as the printer's screen does.

## Not exposed as tools

- Account login, cloud, Bambu device page: out of scope (01-feasibility.md). The Elegoo cloud for
  the CC2 is deferred (DECISIONS.md #23); the CC2 is reached over the local network only.
- Application preferences (`AppConfig`): only `app.info` reads a safe subset; the agent cannot change
  preferences, MCP auth, the path allowlist or the confirmation rules.

## Milestone 1 tools: full JSON Schema

```json
{
  "model.import": {
    "type": "object",
    "required": ["paths"],
    "properties": {
      "paths": {"type": "array", "minItems": 1, "items": {"type": "string"}},
      "as_single_object": {"type": "boolean", "default": false},
      "plate": {"type": "integer", "minimum": 0},
      "auto_arrange": {"type": "boolean", "default": true},
      "repair": {"type": "boolean", "default": true},
      "timeout_ms": {"type": "integer", "minimum": 1000}
    },
    "additionalProperties": false
  },
  "settings.set": {
    "type": "object",
    "required": ["values"],
    "properties": {
      "values": {"type": "object", "minProperties": 1,
                 "additionalProperties": {"type": ["string", "number", "boolean", "array"]}},
      "scope": {"oneOf": [
        {"type": "object", "required": ["preset_type"], "properties": {
          "preset_type": {"enum": ["print", "filament", "printer"]},
          "filament_slot": {"type": "integer", "minimum": 1}}, "additionalProperties": false},
        {"type": "object", "required": ["object_id"], "properties": {
          "object_id": {"type": "integer"}, "volume_id": {"type": "integer"},
          "layer_range": {"type": "array", "items": {"type": "number"}, "minItems": 2, "maxItems": 2}},
          "additionalProperties": false}]},
      "dry_run": {"type": "boolean", "default": false},
      "timeout_ms": {"type": "integer", "minimum": 1000}
    },
    "additionalProperties": false
  },
  "slice.start": {
    "type": "object",
    "properties": {"plate": {"oneOf": [{"type": "integer", "minimum": 0}, {"const": "all"}]}},
    "additionalProperties": false
  },
  "slice.wait": {
    "type": "object",
    "properties": {"job_id": {"type": "string"}, "timeout_ms": {"type": "integer", "default": 600000}},
    "additionalProperties": false
  },
  "export.gcode": {
    "type": "object",
    "required": ["path"],
    "properties": {
      "path": {"type": "string"},
      "plate": {"type": "integer", "minimum": 0},
      "overwrite": {"type": "boolean", "default": false}
    },
    "additionalProperties": false
  },
  "render.preview": {
    "type": "object",
    "properties": {
      "plate": {"type": "integer", "minimum": 0},
      "layers": {"oneOf": [
        {"type": "object", "required": ["from", "to"], "properties": {
          "from": {"type": "integer", "minimum": 1}, "to": {"type": "integer", "minimum": 1}}},
        {"type": "object", "required": ["z_from_mm", "z_to_mm"], "properties": {
          "z_from_mm": {"type": "number"}, "z_to_mm": {"type": "number"}}}]},
      "view_type": {"enum": ["summary", "feature_type", "color_print", "speed", "height", "width",
                              "volumetric_flow", "layer_time", "fan_speed", "temperature", "tool"],
                    "default": "feature_type"},
      "camera": {"oneOf": [
        {"enum": ["iso", "top", "bottom", "front", "rear", "left", "right"]},
        {"type": "object", "required": ["eye", "target"], "properties": {
          "eye": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3},
          "target": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3}}}]},
      "width": {"type": "integer", "minimum": 64, "maximum": 2048, "default": 1024},
      "height": {"type": "integer", "minimum": 64, "maximum": 2048, "default": 768},
      "show_travel": {"type": "boolean", "default": false}
    },
    "additionalProperties": false
  }
}
```

What M1 implements of these schemas (each tool's `rpc.describe` entry is the exact contract):

- `model.import`: `paths` and `timeout_ms`. `as_single_object`, `plate`, `auto_arrange` and `repair`
  come later.
- `settings.*`: preset scope only, `scope: {preset_type}`; without a scope each key goes to the
  preset that owns it. Values are the JSON form of `settings.describe` (`"15%"` or `15` for a percent)
  or Orca's serialized text as a string. Range (`min`/`max`) and Orca's strict parser are checked for
  the whole batch before anything is written.
- `slice.start`: `plate` as an integer, or `"all"` since M3. `slice.wait` returns the `slice.result`
  payload under `result` when the job finished (`results`, one per plate, for all plates).
- `export.gcode`: needs a sliced plate (`PRECONDITION_FAILED` otherwise) and waits for the file;
  returns `{path, bytes, plate}`.
- `render.model` and `render.preview`: drawn offscreen with `GLCanvas3D::render_offscreen`
  ([spike](spikes/preview-capture.md)), from a camera preset or, since M3, a free camera
  `{eye, target}`; `render.model` frames the current plate's objects and takes `highlight` (M3),
  `render.preview` frames the toolpaths of the chosen layers. `render.preview` refuses an unsliced
  plate (`PRECONDITION_FAILED`) rather than show the Preview tab, which would start slicing.
  `plate`, `show_bed`, `show_travel` and the legend come later.
- `app.info` also reports `dialogs: {answered, shown}`.
