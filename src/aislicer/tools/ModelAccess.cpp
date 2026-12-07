// SPDX-License-Identifier: AGPL-3.0-only
#include "ModelAccess.hpp"

#include "Tools.hpp"

#include "../GizmoLogic.hpp"
#include "../PlateSettings.hpp"
#include "../Registry.hpp"
#include "../SettingsSchema.hpp"

#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Config.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/libslic3r.h>
#include <slic3r/GUI/3DScene.hpp>
#include <slic3r/GUI/GLCanvas3D.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/GUI_Factories.hpp>
#include <slic3r/GUI/GUI_ObjectList.hpp>
#include <slic3r/GUI/MainFrame.hpp>
#include <slic3r/GUI/ObjectDataViewModel.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/Selection.hpp>

#include <wx/dataview.h>
#include <wx/string.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

const std::pair<ModelVolumeType, const char*> VOLUME_TYPES[] = {
    {ModelVolumeType::MODEL_PART, "part"},
    {ModelVolumeType::NEGATIVE_VOLUME, "negative"},
    {ModelVolumeType::PARAMETER_MODIFIER, "modifier"},
    {ModelVolumeType::SUPPORT_ENFORCER, "support_enforcer"},
    {ModelVolumeType::SUPPORT_BLOCKER, "support_blocker"},
};

json vec3(const Vec3d& v) { return json::array({v.x(), v.y(), v.z()}); }

double degrees(double rad)
{
    const double d = rad * 180. / PI;
    return std::abs(d) < 1e-9 ? 0. : d;
}

json transform_json(const Geometry::Transformation& t)
{
    const Vec3d r = t.get_rotation();
    json        matrix = json::array();
    const auto& m      = t.get_matrix().matrix();
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 4; ++col)
            matrix.push_back(m(row, col));
    return {{"offset", vec3(t.get_offset())},
            {"rotation_deg", json::array({degrees(r.x()), degrees(r.y()), degrees(r.z())})},
            {"scale", vec3(t.get_scaling_factor())},
            {"mirror", vec3(t.get_mirror())},
            {"matrix", matrix}};
}

} // namespace

json config_json(const DynamicPrintConfig& config)
{
    json out = json::object();
    for (const std::string& key : config.keys()) {
        const ConfigOptionDef* def = print_config_def.get(key);
        const ConfigOption*    opt = config.option(key);
        out[key]                   = def != nullptr ? to_json(*def, *opt) : json(opt->serialize());
    }
    return out;
}

namespace {

json bbox_json(const BoundingBoxf3& bb) { return {{"min", vec3(bb.min)}, {"max", vec3(bb.max)}}; }

json volume_json(const ModelVolume& v)
{
    // `paint`: a digest per painted kind, so a client can see that undo and redo restore the paint exactly.
    json painted = json::array(), paint = json::object();
    const std::pair<const char*, const FacetsAnnotation*> kinds[] = {
        {"supports", &v.supported_facets}, {"seam", &v.seam_facets}, {"color", &v.mmu_segmentation_facets}, {"fuzzy_skin", &v.fuzzy_skin_facets}};
    for (const auto& [kind, facets] : kinds)
        if (!facets->empty()) {
            painted.push_back(kind);
            paint[kind] = paint_digest(facets->get_data());
        }
    return {{"volume_id", v.id().id},
            {"name", v.name},
            {"type", volume_type_name(int(v.type()))},
            {"filament", v.extruder_id()},
            {"facets", v.mesh().facets_count()},
            {"transform", transform_json(v.get_transformation())},
            {"config", config_json(v.config.get())},
            {"painted", painted},
            {"paint", paint}};
}

// The plate an instance lies on, or -1.
int plate_of(size_t object_idx, size_t instance_idx)
{
    GUI::PartPlateList& plates = GUI::wxGetApp().plater()->get_partplate_list();
    return plates.find_instance(int(object_idx), int(instance_idx));
}

std::string item_type_name(GUI::ItemType t)
{
    switch (t) {
    case GUI::itPlate: return "plate";
    case GUI::itObject: return "object";
    case GUI::itVolume: return "part";
    case GUI::itInstanceRoot: return "instances";
    case GUI::itInstance: return "instance";
    case GUI::itSettings: return "settings";
    case GUI::itLayerRoot: return "layers";
    case GUI::itLayer: return "layer";
    case GUI::itInfo: return "info";
    default: return "other";
    }
}

json list_items(const GUI::ObjectDataViewModel& model, const wxDataViewItem& parent)
{
    json               out = json::array();
    wxDataViewItemArray children;
    model.GetChildren(parent, children);
    for (const wxDataViewItem& item : children) {
        const GUI::ItemType type = model.GetItemType(item);
        json j = {{"type", item_type_name(type)}, {"name", std::string(model.GetName(item).ToUTF8().data())}};
        if (type == GUI::itObject || type == GUI::itVolume)
            j["filament"] = model.GetExtruderNumber(item);
        // The settings icon the list shows on an item with its own settings (NEW_OBJECT_SETTING).
        if (type == GUI::itObject || type == GUI::itVolume || type == GUI::itLayer)
            j["has_settings"] = static_cast<const GUI::ObjectDataViewModelNode*>(item.GetID())->IsActionEnabled();
        if (type == GUI::itObject || type == GUI::itInstance)
            j["printable"] = model.IsPrintable(item);
        if (type == GUI::itLayer) {
            const t_layer_height_range range = model.GetLayerRangeByItem(item);
            j["range"]                       = json::array({range.first, range.second});
        }
        if (type == GUI::itObject) {
            const int idx = model.GetObjectIdByItem(item);
            const Model& m = GUI::wxGetApp().plater()->model();
            if (idx >= 0 && size_t(idx) < m.objects.size())
                j["object_id"] = m.objects[idx]->id().id;
        }
        json kids = list_items(model, item);
        if (!kids.empty())
            j["children"] = std::move(kids);
        out.push_back(std::move(j));
    }
    return out;
}

GUI::GLCanvas3D& view3d_canvas(GUI::Plater& p)
{
    show_3d_view(p);
    return *p.canvas3D();
}

void sync_selection(GUI::Plater& p)
{
    GUI::wxGetApp().obj_list()->update_selections();
    p.canvas3D()->set_as_dirty();
}

} // namespace

size_t object_index(const Model& model, std::size_t object_id)
{
    for (size_t i = 0; i < model.objects.size(); ++i)
        if (model.objects[i]->id().id == object_id)
            return i;
    throw ToolError("NOT_FOUND", "There is no object " + std::to_string(object_id) + "; project.state lists the objects",
                    {{"object_id", object_id}});
}

VolumeRef find_volume(const Model& model, std::size_t volume_id)
{
    for (size_t i = 0; i < model.objects.size(); ++i)
        for (size_t v = 0; v < model.objects[i]->volumes.size(); ++v)
            if (model.objects[i]->volumes[v]->id().id == volume_id)
                return {i, v, model.objects[i], model.objects[i]->volumes[v]};
    throw ToolError("NOT_FOUND", "There is no part " + std::to_string(volume_id) + "; project.state lists the parts",
                    {{"volume_id", volume_id}});
}

InstanceRef find_instance(const Model& model, std::size_t object_id, std::size_t instance_id)
{
    const size_t idx = object_index(model, object_id);
    ModelObject* o   = model.objects[idx];
    for (size_t i = 0; i < o->instances.size(); ++i)
        if (o->instances[i]->id().id == instance_id)
            return {idx, i, o, o->instances[i]};
    throw ToolError("NOT_FOUND", "Object " + std::to_string(object_id) + " has no instance " + std::to_string(instance_id),
                    {{"object_id", object_id}, {"instance_id", instance_id}});
}

std::vector<size_t> object_indices(const Model& model, const json& ids)
{
    std::vector<size_t> out;
    for (const json& id : ids) {
        const size_t idx = object_index(model, id.get<std::size_t>());
        if (std::find(out.begin(), out.end(), idx) == out.end())
            out.push_back(idx);
    }
    return out;
}

json id_property(const char* what)
{
    return {{"type", "integer"}, {"minimum", 0}, {"description", std::string("Id of the ") + what + ", as project.state lists it"}};
}

json ids_property(const char* what)
{
    return {{"type", "array"}, {"minItems", 1}, {"maxItems", 1000}, {"items", id_property(what)}};
}

void show_3d_view(GUI::Plater& p)
{
    GUI::MainFrame* frame = GUI::wxGetApp().mainframe;
    if (frame == nullptr || p.is_view3D_shown())
        return;
    frame->select_tab(size_t(GUI::MainFrame::tp3DEditor));
    // The tab bar only posts the canvas switch; make it now, so the caller works on the 3D view and its selection.
    p.select_view_3D("3D");
}

void select_objects(GUI::Plater& p, const std::vector<size_t>& object_idxs)
{
    // Selecting only addresses the items: no "Selection-Add" undo step of its own.
    GUI::Plater::SuppressSnapshots quiet(&p);
    GUI::Selection&                sel = view3d_canvas(p).get_selection();
    sel.clear();
    for (size_t idx : object_idxs)
        sel.add_object(unsigned(idx), false);
    sync_selection(p);
}

void select_instance(GUI::Plater& p, size_t object_idx, size_t instance_idx)
{
    GUI::Plater::SuppressSnapshots quiet(&p);
    GUI::Selection&                sel = view3d_canvas(p).get_selection();
    sel.clear();
    sel.add_instance(unsigned(object_idx), unsigned(instance_idx), true);
    sync_selection(p);
}

void select_volume(GUI::Plater& p, size_t object_idx, size_t volume_idx)
{
    GUI::Plater::SuppressSnapshots quiet(&p);
    GUI::Selection&                sel = view3d_canvas(p).get_selection();
    sel.clear();
    sel.add_volume(unsigned(object_idx), unsigned(volume_idx), 0, true);
    sync_selection(p);
}

std::string volume_type_name(int type)
{
    for (const auto& [t, name] : VOLUME_TYPES)
        if (int(t) == type)
            return name;
    return "other";
}

json volume_type_property()
{
    json names = json::array();
    for (const auto& entry : VOLUME_TYPES)
        names.push_back(entry.second);
    return {{"type", "string"}, {"enum", std::move(names)}};
}

int parse_volume_type(const std::string& name)
{
    for (const auto& [t, n] : VOLUME_TYPES)
        if (name == n)
            return int(t);
    throw ToolError("INVALID_ARGUMENT", "Unknown part type \"" + name + "\"");
}

json object_json(const ModelObject& o)
{
    const Model* model = o.get_model();
    size_t       idx   = 0;
    while (model != nullptr && idx < model->objects.size() && model->objects[idx] != &o)
        ++idx;
    json volumes = json::array();
    for (const ModelVolume* v : o.volumes)
        volumes.push_back(volume_json(*v));
    json instances = json::array();
    for (size_t i = 0; i < o.instances.size(); ++i) {
        const ModelInstance* inst = o.instances[i];
        instances.push_back({{"instance_id", inst->id().id},
                             {"printable", inst->printable},
                             {"plate", plate_of(idx, i)},
                             {"transform", transform_json(inst->get_transformation())}});
    }
    json ranges = json::array();
    for (const auto& [range, config] : o.layer_config_ranges)
        ranges.push_back({{"z_min", range.first}, {"z_max", range.second}, {"settings", config_json(config.get())}});
    json j = {{"object_id", o.id().id},
              {"name", o.name},
              {"printable", o.printable},
              {"config", config_json(o.config.get())},
              {"volumes", volumes},
              {"instances", instances},
              {"height_ranges", ranges}};
    if (!o.instances.empty())
        j["bbox"] = bbox_json(o.instance_bounding_box(0));
    return j;
}

json model_json(const Model& model)
{
    json out = json::array();
    for (const ModelObject* o : model.objects)
        out.push_back(object_json(*o));
    return out;
}

json object_list_json()
{
    GUI::ObjectList* list = GUI::wxGetApp().obj_list();
    if (list == nullptr || list->GetModel() == nullptr)
        return json::array();
    return list_items(*list->GetModel(), wxDataViewItem(nullptr));
}

json active_presets()
{
    const PresetBundle& b       = *GUI::wxGetApp().preset_bundle;
    json                filaments = json::array();
    const auto*         colours = b.project_config.option<ConfigOptionStrings>("filament_colour");
    for (size_t i = 0; i < b.filament_presets.size(); ++i)
        filaments.push_back({{"slot", i + 1},
                             {"name", b.filament_presets[i]},
                             {"color", colours != nullptr && i < colours->values.size() ? colours->values[i] : std::string()}});
    return {{"printer", b.printers.get_edited_preset().name},
            {"print", b.prints.get_edited_preset().name},
            {"filaments", filaments},
            {"dirty",
             {{"printer", b.printers.current_is_dirty()},
              {"print", b.prints.current_is_dirty()},
              {"filament", b.filaments.current_is_dirty()}}}};
}

PlateSettings plate_settings_of(const GUI::PartPlate& plate)
{
    const PrintSequence seq = plate.get_print_seq();
    PlateSettings       s;
    s.bed_type                    = plate.get_bed_type();
    s.first_layer_print_sequence  = plate.get_first_layer_print_sequence();
    s.other_layers_print_sequence = plate.get_other_layers_print_sequence();
    s.print_sequence              = seq == PrintSequence::ByLayer ? 1 : seq == PrintSequence::ByObject ? 2 : 0;
    s.spiral_mode                 = !plate.has_spiral_mode_config() ? 0 : plate.get_spiral_vase_mode() ? 1 : 2;
    return s;
}

json plates_json(GUI::Plater& p)
{
    GUI::PartPlateList& plates = p.get_partplate_list();
    json                list   = json::array();
    for (int i = 0; i < plates.get_plate_count(); ++i) {
        GUI::PartPlate* plate = plates.get_plate(i);
        json            ids   = json::array();
        for (size_t o = 0; o < p.model().objects.size(); ++o)
            for (size_t inst = 0; inst < p.model().objects[o]->instances.size(); ++inst)
                if (plate->contain_instance(int(o), int(inst))) {
                    ids.push_back(p.model().objects[o]->id().id);
                    break;
                }
        const json settings = plate_settings_json(plate_settings_of(*plate));
        list.push_back({{"index", i},
                        {"name", plate->get_plate_name()},
                        {"object_ids", ids},
                        {"locked", plate->is_locked()},
                        {"sliced", plate->is_slice_result_valid()},
                        {"printable", plate->is_slice_result_ready_for_print()},
                        {"settings", settings}});
    }
    return list;
}

json project_state(GUI::Plater& p, const std::string& include)
{
    const bool all = include == "all";
    json       out = {{"project",
                       {{"name", std::string(p.get_project_name().ToUTF8().data())},
                        {"path", std::string(p.get_project_filename(".3mf").ToUTF8().data())},
                        {"dirty", p.is_project_dirty()}}}};
    if (all || include == "objects") {
        out["objects"]     = model_json(p.model());
        out["object_list"] = object_list_json();
    }
    if (all || include == "plates") {
        out["plates"]        = plates_json(p);
        out["current_plate"] = p.get_partplate_list().get_curr_plate_index();
    }
    if (all || include == "presets")
        out["presets"] = active_presets();
    return out;
}

json undo_history(GUI::Plater& p)
{
    json lists[2] = {json::array(), json::array()};
    for (int kind = 0; kind < 2; ++kind) {
        const char* text = nullptr;
        for (int i = 0; p.undo_redo_string_getter(kind == 0, i, &text); ++i)
            lists[kind].push_back(text);
    }
    return {{"undo", lists[0]}, {"redo", lists[1]}};
}

bool is_model_setting(const std::string& key, ModelSettingsKind kind)
{
    // The keys the object list's "Add settings" offers for this kind of item (SettingsFactory::get_bundle).
    if (kind == ModelSettingsKind::LayerRange && key == "layer_height")
        return true;
    const std::vector<std::string> keys = GUI::SettingsFactory::get_options(kind != ModelSettingsKind::Object);
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

DynamicPrintConfig model_settings(const json& values, ModelSettingsKind kind)
{
    DynamicPrintConfig out;
    for (const auto& [key, value] : values.items()) {
        const ConfigOptionDef& def = setting_def(key); // unknown keys fail here
        if (!is_model_setting(key, kind))
            throw ToolError("INVALID_ARGUMENT",
                            "\"" + key + "\" cannot be set per " +
                                (kind == ModelSettingsKind::Object ? "object" : kind == ModelSettingsKind::Part ? "part" : "height range"),
                            {{"key", key}});
        try {
            out.set_deserialize_strict(key, from_json(def, value));
        } catch (const ConfigurationError& e) {
            throw ToolError("INVALID_ARGUMENT", e.what(), {{"key", key}, {"schema", value_schema(def)}});
        }
        check_range(def, *out.option(key));
    }
    return out;
}

} // namespace Slic3r::AISlicer
