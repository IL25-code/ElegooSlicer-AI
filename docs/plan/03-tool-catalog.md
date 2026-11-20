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
| `project.undo` | `steps?: int=1` | undo/redo labels | `Plater::undo` (`Plater.hpp:651`); `BUSY` while a job runs | M (no new snapshot) |
| `project.redo` | `steps?: int=1` | undo/redo labels | `Plater::redo` (`:652`); `BUSY` while a job runs | M (no new snapshot) |
| `project.history` | – | undo/redo labels | `Plater::undo_redo_string_getter` (`:655`) | R |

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
| `project.state` | `include?: enum(objects|plates|presets|all)=all` | object tree (objects, volumes with type, instances with transform, per-object config keys, painted flags), plates, active presets, dirty flags, project path | `Plater::model()`, `get_partplate_list` | R |

## Model

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `model.import` | `paths: string[], as_single_object?: bool=false, plate?: int, auto_arrange?: bool=true, repair?: bool=true` | `{objects: [{object_id, name, volumes, bbox}]}` | `Plater::load_files(paths, LoadStrategy::LoadModel, ask_multi=false)` (`Plater.hpp:462`), prompt rules for the import dialogs | M |
| `model.delete` | `object_ids: int[]` or `all: true` | – | select + `Plater::remove_selected` (the Delete key; `delete_object_from_model` leaves the object list entries behind), `all`: `delete_all_objects_from_model` (`:564`) | M |
| `model.duplicate` | `object_id, count: int=1, arrange?: bool=true` | `{instance_ids}` | select + `Plater::increase_instances(count)` (`:567`) | M |
| `model.clone` | `object_ids, count?: int=1` | `{object_ids}` | select + `Selection::clone(count)` (`Plater::clone_selection` only opens the Clone dialog) | M |
| `model.fill_plate` | `object_id` | `{instance_ids}` | `Plater::fill_bed_with_instances` (`:571`) | M |
| `model.transform` | `target: {object_id, instance_id?} | {volume_id}, translate?: [x,y,z], rotate_deg?: [x,y,z], scale?: number|[x,y,z], size_mm?: [x,y,z], mirror?: enum(x|y|z), mode?: enum(absolute|relative)=relative` | `{object}` | the Selection's `mirror/rotate/scale/translate` then `GLCanvas3D::do_mirror/do_rotate/do_scale/do_move`, as the manipulation panel does; objects stay on the bed (`changed_object` always drops them), so there is no `drop_to_bed` | M |
| `model.lay_flat` | `object_id, face?: enum(largest|lowest_cg)=largest` or `normal: [x,y,z]` | new rotation | new code (rotation from chosen face normal), same result as the flatten gizmo | M |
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
| `model.cut` | `object_id, instance_id?, plane: {point: [x,y,z], normal: [x,y,z]} | {z: number}, keep: enum(upper|lower|both)=both, connectors?: none` | new object ids | `Plater::cut(obj_idx, instance_idx, plane_points, ModelObjectCutAttributes)` (`:576`) | M |
| `model.add_text` | `object_id?` (none = new object), `text: string, font?: string, height_mm: number, depth_mm: number, type: enum(part|negative|modifier)=part, placement: {point: [x,y,z], normal: [x,y,z]} | {on_plate: [x,y]}` | `{volume_id}` | placeholder, M6: text volumes built by `GLGizmoEmboss` jobs *(no non-interactive API identified)* | M |
| `model.edit_text` | `volume_id`, any `model.add_text` field | – | placeholder, M6 | M |
| `model.export_stl` | `path, object_ids?: int[], separate?: bool, overwrite?: bool=false` | `{paths}` | `Plater::export_stl` (`:599`) with its `path` argument (upstream-hooks.md) | R (file only) |

## Painting (semantic gizmo equivalents)

All painting tools share one input shape and write `ModelVolume::{supported_facets, seam_facets,
mmu_segmentation_facets, fuzzy_skin_facets}` (`Model.hpp:933-942`) through a `TriangleSelector`
(`TriangleSelector::set_facet`, `TriangleSelector.hpp:393`), then call `Plater::changed_object`.

```
target:  {object_id, volume_ids?: int[]}
rule:    one of
  {overhang: {max_angle_deg: number}}               facets whose normal is within angle of -Z
  {height:   {z_min: number, z_max: number}}         facets intersecting the slab (world Z)
  {box:      {min: [x,y,z], max: [x,y,z]}}           facets inside an axis-aligned box
  {normal:   {direction: [x,y,z], tolerance_deg}}    facets facing a direction
  {facets:   {indices: int[]}}                       explicit original-mesh facet ids
  {seed:     {point: [x,y,z], angle_deg: number}}    smart fill from a surface point (seed_fill_select_triangles, :356)
  {all: true}
combine: enum(replace|add|subtract) = add
```

| Tool | Extra input | Output | |
|---|---|---|---|
| `paint.supports` | `state: enum(enforce|block|clear)` | `{facets_painted, area_mm2}` | M |
| `paint.seam` | `state: enum(enforce|block|clear)` | same | M |
| `paint.color` | `slot: int` (0 clears) | same | M |
| `paint.fuzzy_skin` | `state: enum(enable|clear)` | same | M |
| `paint.clear` | `kind: enum(supports|seam|color|fuzzy_skin|all)` | – | M |
| `paint.stats` | `target` | per kind: painted facet count and area | R |

## Plates

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `plates.list` | – | `[{index, name, object_ids, sliced, printable, settings_overrides}]` | `PartPlateList` (`Plater.hpp:848`) | R |
| `plates.add` | `name?` | `{index}` | `Plater::add_plate` (`:880`) | M |
| `plates.delete` | `index` | – | `Plater::delete_plate` (`:882`) | M |
| `plates.select` | `index` | – | `Plater::select_plate` (`:873`) | R (selection) |
| `plates.move_objects` | `object_ids, to_plate` | – | PartPlateList instance assignment *(unverified)* | M |
| `plates.set_settings` | `index, values: {bed_type?, print_sequence?, first_layer_print_sequence?, spiral_mode?, ...}` | – | plate config (dialog `open_platesettings_dialog`, `Plater.hpp:472`, replaced by arguments) *(fields unverified)* | M |

## Slicing

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `slice.start` | `plate?: int|"all"` (default current) | `{job_id}` immediately | `Plater::reslice()` (`Plater.hpp:614`); all: `on_action_slice_all` (`Plater.cpp:14109`) via `EVT_GLTOOLBAR_SLICE_ALL` | M (no snapshot) |
| `slice.status` | `job_id?` | `{state, progress_pct, status_text, plate}` | `BackgroundSlicingProcess::state()` (`:195`), `EVT_SLICING_UPDATE` | R |
| `slice.wait` | `job_id?, timeout_ms?=600000` | final status, and the `slice.result` payload | EventHub waiter on `EVT_PROCESS_COMPLETED` | R |
| `slice.cancel` | `job_id?` | `{state}` | `BackgroundSlicingProcess::stop()` (`:150`) on UI thread | M (no snapshot) |
| `slice.result` | `plate?: int` | `{printable, warnings: [{code, message, level}], errors, stats: {time_s, time_silent_s?, filament: [{slot, length_m, volume_cm3, weight_g, cost}], total_weight_g, total_cost, layers, per_feature_time_s: {role: s}}}` | `PartPlate::get_slice_result()` (`PartPlate.hpp:716`), `is_slice_result_ready_for_print` (`:684`), `GCodeProcessorResult::warnings` (`GCodeProcessor.hpp:398`), `PrintEstimatedStatistics` (`:85`), `PrintStatistics` (`Print.hpp:960`), `Plater::get_slice_warning_string` (`Plater.hpp:456`) | R |

## Output

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `export.gcode` | `path: string, plate?: int, overwrite?: bool=false` | `{path, bytes}` | new public `Plater::export_gcode_to(path, plate)` wrapping `Plater::priv::export_gcode(output_path, removable)`, the call `Plater::export_gcode` (`Plater.cpp:19995`) makes after its file dialog; wait for `EVT_EXPORT_FINISHED` | R (file only) |
| `export.3mf` | `path, plate?: int (default all), overwrite?` | `{path}` | `Plater::export_3mf(path, SaveStrategy, plate_idx)` (`Plater.hpp:604`) | R (file only) |
| `export.sliced_3mf` | `path, plate?: int|"all", overwrite?` | `{path}` | path the `export_gcode_3mf` (`:585`) handler uses after its file dialog *(strategy flag unverified)* | R (file only) |
| `export.toolpaths_obj` | `path` | `{path}` | `GLCanvas3D::export_toolpaths_to_obj` (`GLCanvas3D.hpp:1519`) | R (file only) |

## Rendering (returns MCP image content, PNG)

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `render.model` | `plate?: int, camera?: enum(iso|top|bottom|front|rear|left|right)=iso | {eye: [x,y,z], target: [x,y,z]}, width?: int=1024, height?: int=768, show_bed?: bool=true, highlight?: {object_ids}` | PNG image + `{camera}` | `Camera` + `select_view` (`Plater.hpp:507`) for presets; `GLCanvas3D::render_thumbnail_framebuffer` (`GLCanvas3D.hpp:1321`) for plate renders; new `CanvasCapture` for free cameras | R |
| `render.preview` | `plate?: int, layers?: {from: int, to: int} | {z_from_mm, z_to_mm}, view_type?: enum(summary|feature_type|color_print|speed|height|width|volumetric_flow|layer_time|fan_speed|temperature|tool)=feature_type, camera?, width?, height?, show_travel?: bool=false, legend?: bool=true` | PNG image + legend as JSON | `GCodeViewer::set_layers_z_range` (`GCodeViewer.hpp:575`), `set_view_type` (`:531`, `libvgcode::EViewType`), preview canvas (`Plater::get_preview_canvas3D`, `Plater.hpp:728`), new `CanvasCapture` | R |
| `render.paint` | `object_id, kind: enum(supports|seam|color|fuzzy_skin), camera?` | PNG | painting overlay rendered by entering the gizmo view state *(approach unverified)* | R |

Rendering tools switch the visible tab (3D view or preview) and restore it afterwards, because the
capture uses the canvas's GL context. Images are capped at 2048 x 2048.

## Printer

| Tool | Input | Output | Wraps | |
|---|---|---|---|---|
| `printer.list` | – | `[{name, preset, host_type, host_url_redacted, can_upload, can_start}]` | physical printers in `PresetBundle`, `PrintHost::get_print_host` (`PrintHost.hpp:90`); API keys never returned | R |
| `printer.test` | `name` | `{ok, message}` | `PrintHost::test` (`PrintHost.hpp:65`) | R |
| `printer.upload` | `name, plate?: int, filename?: string, group?: string, storage?: string, start?: bool=false` | `{job_id}` | `PrintHostJob` built as in `Plater::send_gcode_legacy` (`Plater.cpp:21508`), `PrintHostJobQueue::enqueue` (`PrintHost.hpp:155`); `post_action = StartPrint` only after human confirmation | M (no snapshot) |
| `printer.upload_status` | `job_id` | `{state, progress_pct, error}` | `PrintHostJobQueue` events | R |
| `printer.cancel_upload` | `job_id` | – | `PrintHostJobQueue::cancel` (`PrintHost.hpp:156`) | M |
| `printer.start_print` | `name, remote_filename` | `{started}` | host-specific start *(not all PrintHost subclasses expose start-only; unverified)*; always human-confirmed | M |

## Not exposed as tools

- Account login, cloud, Bambu device page: out of scope (01-feasibility.md).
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
- `slice.start`: `plate` as an integer (no `"all"` yet). `slice.wait` returns the `slice.result`
  payload under `result` when the job finished.
- `export.gcode`: needs a sliced plate (`PRECONDITION_FAILED` otherwise) and waits for the file;
  returns `{path, bytes, plate}`.
- `render.model` and `render.preview`: `camera` presets only, drawn offscreen with
  `GLCanvas3D::render_offscreen` ([spike](spikes/preview-capture.md)); `render.model` frames the
  current plate's objects, `render.preview` the toolpaths of the chosen layers. `render.preview`
  refuses an unsliced plate (`PRECONDITION_FAILED`) rather than show the Preview tab, which would
  start slicing. `plate`, `show_travel` and the legend come later.
- `app.info` also reports `dialogs: {answered, shown}`.
