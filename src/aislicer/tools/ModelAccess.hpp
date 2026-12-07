// SPDX-License-Identifier: AGPL-3.0-only
// What the project, model and settings tools share: addressing objects, parts and instances by
// their stable ObjectID (docs/plan/03-tool-catalog.md, "Conventions"), selecting them the way a
// click in the 3D view does, and the project state document (project.state, the
// aislicer://project/state resource). Everything here runs on the UI thread.
#pragma once

#include "../PlateSettings.hpp"
#include "../Registry.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r {
class DynamicPrintConfig;
class Model;
class ModelObject;
class ModelVolume;
class ModelInstance;
namespace GUI {
class PartPlate;
class Plater;
} // namespace GUI
} // namespace Slic3r

namespace Slic3r::AISlicer {

struct VolumeRef
{
    size_t       object_idx;
    size_t       volume_idx;
    ModelObject* object;
    ModelVolume* volume;
};

struct InstanceRef
{
    size_t         object_idx;
    size_t         instance_idx;
    ModelObject*   object;
    ModelInstance* instance;
};

// Throw NOT_FOUND for an id that names no object, part or instance of the current project.
size_t      object_index(const Model& model, std::size_t object_id);
VolumeRef   find_volume(const Model& model, std::size_t volume_id);
InstanceRef find_instance(const Model& model, std::size_t object_id, std::size_t instance_id);
// The distinct object indices of `ids`, in order.
std::vector<size_t> object_indices(const Model& model, const json& ids);

// The JSON Schema of an object, part or instance id, and of a list of them.
json id_property(const char* what);
json ids_property(const char* what);

// Shows the 3D view (the Prepare tab), where the selection-based Plater functions work.
void show_3d_view(GUI::Plater& p);
// Replaces the selection in the 3D view and the object list, as clicking does.
void select_objects(GUI::Plater& p, const std::vector<size_t>& object_idxs);
void select_instance(GUI::Plater& p, size_t object_idx, size_t instance_idx);
void select_volume(GUI::Plater& p, size_t object_idx, size_t volume_idx);

// "part", "negative", "modifier", "support_enforcer", "support_blocker", or "other".
std::string volume_type_name(int type);
json        volume_type_property();
int         parse_volume_type(const std::string& name); // a ModelVolumeType

// project.state's `objects`: the model as the agent addresses it, with every transform.
json object_json(const ModelObject& o);
json model_json(const Model& model);
// project.state's `object_list`: what the object list panel shows, read from its own view model.
json object_list_json();
// presets.active, and project.state's `presets`: printer, print, filament per slot, dirty flags.
json active_presets();
// plates.list, and project.state's `plates`: each plate's objects, slice state and plate settings.
json plates_json(GUI::Plater& p);
// A plate's settings as the Plate Settings dialog shows them.
PlateSettings plate_settings_of(const GUI::PartPlate& plate);
// The project.state document. `include`: objects, plates, presets or all.
json project_state(GUI::Plater& p, const std::string& include = "all");
// project.history: the undo and redo labels, nearest first.
json undo_history(GUI::Plater& p);

// A config as {key: value} in the JSON form settings.describe shows.
json config_json(const DynamicPrintConfig& config);

enum class ModelSettingsKind { Object, Part, LayerRange };
// Whether the object list lets the user add `key` to this kind of item.
bool is_model_setting(const std::string& key, ModelSettingsKind kind);
// `values` ({key: value}) checked and parsed as settings.set does; throws INVALID_ARGUMENT on the
// first key the item cannot have or value that does not parse, before anything changes.
DynamicPrintConfig model_settings(const json& values, ModelSettingsKind kind);

} // namespace Slic3r::AISlicer
