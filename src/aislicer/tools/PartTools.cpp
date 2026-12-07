// SPDX-License-Identifier: AGPL-3.0-only
// model.* tools on the parts and height ranges of one object (docs/plan/03-tool-catalog.md, "Model").
// Each goes through the object list function the matching menu entry calls, so the list, the 3D view
// and the plate stay in step; each call is one undo step named "AI: <tool>".
#include "Tools.hpp"

#include "ModelAccess.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../PathPolicy.hpp"
#include "../Registry.hpp"

#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Config.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/GLCanvas3D.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/GUI_ObjectList.hpp>
#include <slic3r/GUI/ObjectDataViewModel.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <wx/arrstr.h>
#include <wx/dataview.h>
#include <wx/string.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

// The object list's Add Part / Add Modifier menu primitives (GUI_Factories.cpp), by their names in
// ObjectList::load_generic_subobject.
const std::pair<const char*, const char*> PRIMITIVES[] = {
    {"box", "Cube"}, {"cylinder", "Cylinder"}, {"sphere", "Sphere"}, {"slab", "Slab"},
    {"cone", "Cone"}, {"disc", "Disc"},         {"torus", "Torus"},
};

json primitive_enum()
{
    json out = json::array();
    for (const auto& [name, _] : PRIMITIVES)
        out.push_back(name);
    return out;
}

std::string primitive_name(const std::string& name)
{
    for (const auto& [ours, upstream] : PRIMITIVES)
        if (name == ours)
            return upstream;
    throw ToolError("INVALID_ARGUMENT", "Unknown primitive \"" + name + "\"");
}

size_t solid_parts(const ModelObject& o)
{
    return size_t(std::count_if(o.volumes.begin(), o.volumes.end(), [](const ModelVolume* v) { return v->is_model_part(); }));
}

wxDataViewItem volume_item(size_t obj_idx, size_t vol_idx)
{
    GUI::ObjectDataViewModel& model = *GUI::wxGetApp().obj_list()->GetModel();
    return model.GetItemByVolumeId(int(obj_idx), model.get_real_volume_index_in_ui(int(obj_idx), int(vol_idx)));
}

ModelVolume* added_volume(const ModelObject& o, const std::set<std::size_t>& before)
{
    for (ModelVolume* v : o.volumes)
        if (before.count(v->id().id) == 0)
            return v;
    throw ToolError("INTERNAL", "The object list added no part");
}

// Scales a new part so that its bounding box in world coordinates has `size` (mm).
void resize_part(GUI::Plater& p, size_t obj_idx, ModelVolume& v, const Vec3d& size)
{
    const ModelObject& o    = *p.model().objects[obj_idx];
    const Vec3d        now  = v.mesh().transformed_bounding_box(o.instances.front()->get_matrix() * v.get_matrix()).size();
    const Vec3d        part = v.get_scaling_factor();
    v.set_scaling_factor(part.cwiseProduct(size.cwiseQuotient(now.cwiseMax(Vec3d(1e-6, 1e-6, 1e-6)))));
    p.changed_object(int(obj_idx));
}

json add_part(GUI::Plater& p, const json& args, CallContext& ctx)
{
    const size_t      obj_idx = object_index(p.model(), args["object_id"]);
    const std::string type    = args["type"];
    const json&       shape   = args["shape"];
    ModelObject&      o       = *p.model().objects[obj_idx];
    const auto        vtype   = ModelVolumeType(parse_volume_type(type));
    if (o.is_cut() && (vtype == ModelVolumeType::MODEL_PART || vtype == ModelVolumeType::NEGATIVE_VOLUME))
        throw ToolError("PRECONDITION_FAILED", "The object is a part of a cut; add only modifiers and support volumes to it");
    std::string file;
    if (shape.contains("path"))
        file = check_read_path(default_path_policy(data_dir()), shape["path"].get<std::string>()).string();
    const std::string primitive = shape.contains("primitive") ? primitive_name(shape["primitive"]) : std::string();

    std::set<std::size_t> before;
    for (const ModelVolume* v : o.volumes)
        before.insert(v->id().id);
    GUI::ObjectList& list = *GUI::wxGetApp().obj_list();
    {
        // The object's own list entry, as a right-click on it selects it: the menu functions read
        // ObjectList::get_selected_obj_idx, which a selection of several instances leaves unset.
        GUI::Plater::SuppressSnapshots quiet(&p);
        list.select_item(list.GetModel()->GetItemById(int(obj_idx)));
    }
    if (list.get_selected_obj_idx() != int(obj_idx))
        throw ToolError("INTERNAL", "The object list did not select the object");

    AutomationScope scope(ctx, "model.add_part");
    if (!primitive.empty())
        list.load_generic_subobject(primitive, vtype); // ElegooSlicer's takes the default size, no dialog
    else {
        // ObjectList::load_subobject without its file dialog.
        wxArrayString files;
        files.Add(wxString::FromUTF8(file));
        std::vector<ModelVolume*> volumes;
        list.load_modifier(files, o, volumes, vtype);
        if (volumes.empty())
            throw ToolError("INVALID_ARGUMENT", "No part could be read from " + file);
        const wxDataViewItemArray items = list.reorder_volumes_and_get_selection(int(obj_idx), [&volumes](const ModelVolume* v) {
            return std::find(volumes.begin(), volumes.end(), v) != volumes.end();
        });
        if (vtype == ModelVolumeType::MODEL_PART)
            p.canvas3D()->update_instance_printable_state_for_object(obj_idx);
        list.select_items(items);
        list.selection_changed();
        list.notify_instance_updated(int(obj_idx));
    }
    ModelVolume* v = added_volume(o, before);
    if (shape.contains("size"))
        resize_part(p, obj_idx, *v, {shape["size"][0].get<double>(), shape["size"][1].get<double>(), shape["size"][2].get<double>()});
    return {{"volume_id", v->id().id}, {"object", object_json(o)}};
}

ToolDef add_part_tool()
{
    ToolDef t;
    t.name        = "model.add_part";
    t.title       = "Add a part or modifier";
    t.description = "Add a part, negative part, modifier, support enforcer or support blocker to an object, as the object "
                    "list's Add Part and Add Modifier menus do, as one undo step. The shape is a built-in primitive "
                    "(placed at the object's front left corner, as in the GUI) or a model file. size scales the new "
                    "part to that bounding box in mm. Use model.transform with its volume_id to place it.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {
        {"type", "object"},
        {"required", {"object_id", "type", "shape"}},
        {"properties",
         {{"object_id", id_property("object")},
          {"type", volume_type_property()},
          {"shape",
           {{"oneOf",
             {{{"type", "object"},
               {"required", {"primitive"}},
               {"properties",
                {{"primitive", {{"enum", primitive_enum()}}},
                 {"size",
                  {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", 0.01}, {"maximum", 10000}}}}}}},
               {"additionalProperties", false}},
              {{"type", "object"},
               {"required", {"path"}},
               {"properties", {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 4096}}}}},
               {"additionalProperties", false}}}}}},
          {"timeout_ms", timeout_property()}}},
        {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui([&] { return add_part(plater(), args, ctx); }, ctx, timeout_of(args, std::chrono::minutes(2)));
        return r;
    };
    return t;
}

ToolDef delete_part_tool()
{
    ToolDef t;
    t.name        = "model.delete_part";
    t.title       = "Delete a part";
    t.description = "Delete one part, modifier or support volume of an object, as Delete on it in the object list does, as "
                    "one undo step. The last solid part of an object cannot be deleted; delete the object instead.";
    t.read_only    = false;
    t.destructive  = true;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"volume_id"}},
                      {"properties", {{"volume_id", id_property("part")}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&    p  = plater();
                const VolumeRef v  = find_volume(p.model(), args["volume_id"]);
                const auto      id = v.volume->id().id;
                if (v.volume->is_model_part() && solid_parts(*v.object) == 1)
                    throw ToolError("PRECONDITION_FAILED", "This is the object's last solid part; delete the object with model.delete");
                if (v.object->is_cut() && (v.volume->is_model_part() || v.volume->is_negative_volume()))
                    throw ToolError("PRECONDITION_FAILED", "The object is a part of a cut; its solid and negative parts cannot be deleted");
                select_volume(p, v.object_idx, v.volume_idx);
                AutomationScope scope(ctx, "model.delete_part");
                p.remove_selected();
                for (const ModelVolume* left : v.object->volumes)
                    if (left->id().id == id)
                        throw ToolError("INTERNAL", "The part was not deleted");
                return json{{"object", object_json(*v.object)}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef set_part_type_tool()
{
    ToolDef t;
    t.name        = "model.set_part_type";
    t.title       = "Change a part's type";
    t.description = "Make a part a solid part, negative part, modifier, support enforcer or support blocker, as the object "
                    "list's Change Type does, as one undo step. The last solid part of an object keeps its type; text "
                    "and SVG parts cannot become support volumes.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"volume_id", "type"}},
                      {"properties", {{"volume_id", id_property("part")}, {"type", volume_type_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&    p    = plater();
                const VolumeRef v    = find_volume(p.model(), args["volume_id"]);
                const auto      type = ModelVolumeType(parse_volume_type(args["type"]));
                ModelVolume*    vol  = v.volume;
                // The checks of ObjectList::change_part_type.
                if (vol->type() == ModelVolumeType::MODEL_PART && type != ModelVolumeType::MODEL_PART && solid_parts(*v.object) == 1)
                    throw ToolError("PRECONDITION_FAILED", "The type of the object's last solid part cannot be changed");
                if ((vol->is_svg() || vol->is_text()) &&
                    (type == ModelVolumeType::SUPPORT_BLOCKER || type == ModelVolumeType::SUPPORT_ENFORCER))
                    throw ToolError("INVALID_ARGUMENT", "A text or SVG part cannot become a support volume");
                if (vol->type() == type)
                    return json{{"object", object_json(*v.object)}};
                GUI::ObjectList& list = *GUI::wxGetApp().obj_list();
                select_volume(p, v.object_idx, v.volume_idx);
                AutomationScope scope(ctx, "model.set_part_type");
                vol->set_type(type);
                const wxDataViewItemArray sel = list.reorder_volumes_and_get_selection(int(v.object_idx),
                                                                                       [vol](const ModelVolume* m) { return m == vol; });
                if (!sel.IsEmpty())
                    list.select_item(sel.front());
                return json{{"object", object_json(*v.object)}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

json height_ranges(GUI::Plater& p, const json& args, CallContext& ctx)
{
    const size_t obj_idx = object_index(p.model(), args["object_id"]);
    ModelObject& o       = *p.model().objects[obj_idx];

    // Everything is checked before the object changes.
    std::vector<std::pair<t_layer_height_range, DynamicPrintConfig>> ranges;
    for (const json& r : args["ranges"]) {
        const t_layer_height_range z = {r["z_min"].get<double>(), r["z_max"].get<double>()};
        if (z.second <= z.first)
            throw ToolError("INVALID_ARGUMENT", "A height range needs z_max above z_min");
        ranges.emplace_back(z, model_settings(r.value("settings", json::object()), ModelSettingsKind::LayerRange));
    }
    std::sort(ranges.begin(), ranges.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 1; i < ranges.size(); ++i)
        if (ranges[i].first.first < ranges[i - 1].first.second)
            throw ToolError("INVALID_ARGUMENT", "Height ranges overlap");

    GUI::ObjectList&          list   = *GUI::wxGetApp().obj_list();
    GUI::ObjectDataViewModel& model  = *list.GetModel();
    const wxDataViewItem      object = model.GetItemById(int(obj_idx));
    if (!object.IsOk())
        throw ToolError("INTERNAL", "The object list has no entry for this object");
    select_objects(p, {obj_idx});

    AutomationScope scope(ctx, "model.height_ranges");
    // As the object list does: drop the layer items with the ranges, then rebuild them from the new ranges.
    if (const wxDataViewItem root = model.GetLayerRootItem(object); root.IsOk())
        model.Delete(root);
    o.layer_config_ranges.clear();
    for (const auto& [z, settings] : ranges) {
        DynamicPrintConfig config = list.get_default_layer_config(int(obj_idx));
        config.apply(settings);
        o.layer_config_ranges[z].assign_config(config);
    }
    if (!ranges.empty())
        list.add_layer_root_item(object);
    p.changed_object(int(obj_idx));
    return {{"object", object_json(o)}};
}

ToolDef height_ranges_tool()
{
    ToolDef t;
    t.name        = "model.height_ranges";
    t.title       = "Set height range settings";
    t.description = "Replace an object's height ranges (the object list's Height Range Modifier): each range of Z in mm "
                    "gets its own layer height and per-part settings. An empty list removes them. One undo step.";
    t.read_only    = false;
    t.input_schema = {
        {"type", "object"},
        {"required", {"object_id", "ranges"}},
        {"properties",
         {{"object_id", id_property("object")},
          {"ranges",
           {{"type", "array"},
            {"maxItems", 100},
            {"items",
             {{"type", "object"},
              {"required", {"z_min", "z_max"}},
              {"properties",
               {{"z_min", {{"type", "number"}, {"minimum", 0}, {"maximum", 10000}}},
                {"z_max", {{"type", "number"}, {"minimum", 0}, {"maximum", 10000}}},
                {"settings", {{"type", "object"}, {"maxProperties", 500}}}}},
              {"additionalProperties", false}}}}},
          {"timeout_ms", timeout_property()}}},
        {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui([&] { return height_ranges(plater(), args, ctx); }, ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef set_filament_tool()
{
    ToolDef t;
    t.name        = "model.set_filament";
    t.title       = "Set the filament of an object or part";
    t.description = "Print an object, or one part or modifier of it, with filament slot `slot` (1-based), as the object "
                    "list's filament column does, as one undo step. For a part, 0 means the object's filament.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"slot"}},
                      {"properties",
                       {{"object_id", id_property("object")},
                        {"volume_id", id_property("part")},
                        {"slot", {{"type", "integer"}, {"minimum", 0}, {"maximum", 64}}},
                        {"timeout_ms", timeout_property()}}},
                      {"oneOf", {{{"required", {"object_id"}}}, {{"required", {"volume_id"}}}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p     = plater();
                const int    slot  = args["slot"];
                const size_t slots = p.get_extruder_colors_from_plater_config().size();
                if (size_t(slot) > slots)
                    throw ToolError("INVALID_ARGUMENT", "There are " + std::to_string(slots) + " filament slots", {{"slots", slots}});
                GUI::ObjectList& list = *GUI::wxGetApp().obj_list();
                ModelObject*     o    = nullptr;
                if (args.contains("volume_id")) {
                    const VolumeRef v = find_volume(p.model(), args["volume_id"]);
                    if (!v.volume->is_model_part() && !v.volume->is_modifier())
                        throw ToolError("INVALID_ARGUMENT", "Only solid parts and modifiers have a filament");
                    if (v.object->volumes.size() < 2)
                        throw ToolError("INVALID_ARGUMENT", "A single-part object has no part entry; set the object's filament");
                    o = v.object;
                    select_volume(p, v.object_idx, v.volume_idx);
                    GUI::Plater::SuppressSnapshots quiet(&p);
                    list.select_item(volume_item(v.object_idx, v.volume_idx));
                } else {
                    if (slot == 0)
                        throw ToolError("INVALID_ARGUMENT", "An object needs a filament slot from 1");
                    const size_t idx = object_index(p.model(), args["object_id"]);
                    o                = p.model().objects[idx];
                    select_objects(p, {idx});
                }
                AutomationScope scope(ctx, "model.set_filament");
                list.set_extruder_for_selected_items(slot);
                return json{{"object", object_json(*o)}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

} // namespace

void register_part_tools(Registry& registry)
{
    registry.add(add_part_tool());
    registry.add(delete_part_tool());
    registry.add(set_part_type_tool());
    registry.add(height_ranges_tool());
    registry.add(set_filament_tool());
}

} // namespace Slic3r::AISlicer
