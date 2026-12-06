// SPDX-License-Identifier: AGPL-3.0-only
// plates.* (docs/plan/03-tool-catalog.md, "Plates").
#include "ModelAccess.hpp"
#include "Tools.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../EventHub.hpp"
#include "../PlateSettings.hpp"
#include "../Registry.hpp"

#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <slic3r/GUI/BackgroundSlicingProcess.hpp>
#include <slic3r/GUI/GLCanvas3D.hpp>
#include <slic3r/GUI/GUI_Geometry.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/Selection.hpp>

#include <chrono>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

json index_property() { return {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000}, {"description", "0-based plate index"}}; }
json name_property() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", 255}}; }
// A print order of filament slots (1-based), as the plate settings' drag list holds it.
json slots_property() { return {{"type", "array"}, {"maxItems", 64}, {"items", {{"type", "integer"}, {"minimum", 1}, {"maximum", 64}}}}; }

// UI thread. The plate list may not change while a slice runs (the GUI greys its plate buttons out).
GUI::PartPlate& plate_at(GUI::Plater& p, int index)
{
    if (job_status(JobKind::Slice).running() || p.background_process().running())
        throw ToolError("BUSY", "Slicing is running; wait for it with slice.wait or stop it with slice.cancel");
    GUI::PartPlateList& plates = p.get_partplate_list();
    if (index >= plates.get_plate_count())
        throw ToolError("NOT_FOUND", "There is no plate " + std::to_string(index) + "; this project has " +
                                         std::to_string(plates.get_plate_count()) + " plate(s), numbered from 0");
    return *plates.get_plate(index);
}

json plate_entry(GUI::Plater& p, int index) { return plates_json(p).at(size_t(index)); }

ToolDef list_tool()
{
    ToolDef t;
    t.name         = "plates.list";
    t.title        = "List plates";
    t.description  = "The plates of the project: name, objects, whether sliced and printable, and the plate settings.";
    t.input_schema = {{"type", "object"}, {"properties", {{"timeout_ms", timeout_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [] {
                GUI::Plater& p = plater();
                return json{{"plates", plates_json(p)}, {"current_plate", p.get_partplate_list().get_curr_plate_index()}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef add_tool()
{
    ToolDef t;
    t.name         = "plates.add";
    t.title        = "Add plate";
    t.description  = "Add an empty plate and make it the current one, as Add plate does, as one undo step.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"}, {"properties", {{"name", name_property()}, {"timeout_ms", timeout_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                plate_at(p, 0); // BUSY while slicing
                if (!p.can_add_plate())
                    throw ToolError("PRECONDITION_FAILED", "No more plates can be added");
                AutomationScope scope(ctx, "plates.add");
                const int       index = p.add_plate();
                if (index < 0)
                    throw ToolError("PRECONDITION_FAILED", "No more plates can be added");
                if (args.contains("name"))
                    p.rename_plate(index, args["name"]);
                return json{{"index", index}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef delete_tool()
{
    ToolDef t;
    t.name        = "plates.delete";
    t.title       = "Delete plate";
    t.description = "Delete a plate and the objects on it, as Delete plate does, as one undo step. The last plate cannot be deleted.";
    t.read_only    = false;
    t.destructive  = true;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"index"}},
                      {"properties", {{"index", index_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p     = plater();
                const int    index = args["index"];
                plate_at(p, index);
                if (!p.can_delete_plate())
                    throw ToolError("PRECONDITION_FAILED", "The only plate cannot be deleted");
                AutomationScope scope(ctx, "plates.delete");
                p.delete_plate(index);
                return json{{"plates", plates_json(p)}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef select_tool()
{
    ToolDef t;
    t.name         = "plates.select";
    t.title        = "Select plate";
    t.description  = "Make a plate the current one, as clicking it does. Tools without a plate argument work on the current plate.";
    t.input_schema = {{"type", "object"},
                      {"required", {"index"}},
                      {"properties", {{"index", index_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                plate_at(p, args["index"]);
                AutomationScope scope(ctx);
                return json{{"current_plate", use_plate(p, json{{"plate", args["index"]}}, ctx, "plates.select")}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef move_objects_tool()
{
    ToolDef t;
    t.name        = "plates.move_objects";
    t.title       = "Move objects to a plate";
    t.description = "Move objects (all their instances) to another plate, as dragging them there does, keeping their "
                    "position relative to the plate, as one undo step.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"object_ids", "to_plate"}},
                      {"properties", {{"object_ids", ids_property("object")}, {"to_plate", index_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&        p      = plater();
                const int           to     = args["to_plate"];
                GUI::PartPlate&     target = plate_at(p, to);
                GUI::PartPlateList& plates = p.get_partplate_list();
                // Where each instance goes, all checked before anything moves.
                std::vector<std::pair<std::pair<size_t, size_t>, Vec3d>> moves;
                for (const size_t o : object_indices(p.model(), args["object_ids"]))
                    for (size_t i = 0; i < p.model().objects[o]->instances.size(); ++i) {
                        const int from = plates.find_instance(int(o), int(i));
                        if (from < 0)
                            throw ToolError("PRECONDITION_FAILED", "Object " + std::to_string(p.model().objects[o]->id().id) +
                                                                       " lies outside every plate; move it onto one with model.transform first");
                        if (from != to)
                            moves.push_back({{o, i}, target.get_origin() - plates.get_plate(from)->get_origin()});
                    }
                show_3d_view(p);
                AutomationScope scope(ctx, "plates.move_objects");
                GUI::GLCanvas3D& canvas = *p.canvas3D();
                GUI::Selection&  sel    = canvas.get_selection();
                for (const auto& [instance, delta] : moves) {
                    select_instance(p, instance.first, instance.second);
                    GUI::TransformationType type;
                    type.set_relative();
                    sel.setup_cache();
                    sel.translate(delta, type);
                    canvas.do_move("");
                }
                return json{{"plates", plates_json(p)}};
            },
            ctx, timeout_of(args, std::chrono::seconds(60)));
        return r;
    };
    return t;
}

ToolDef set_settings_tool()
{
    ToolDef t;
    t.name        = "plates.set_settings";
    t.title       = "Set plate settings";
    t.description = "Change a plate's name and plate settings, as the Plate Settings dialog does, as one undo step. Fields "
                    "left out keep their value. \"default\" means the print settings' value; an empty print order means "
                    "Auto. Spiral mode can be turned off or left to the print settings here; turning it on asks the person "
                    "to change related settings, so do that in the print settings (settings.set spiral_mode).";
    t.read_only = false;
    const json other_layers = {
        {"type", "array"},
        {"maxItems", 64},
        {"items",
         {{"type", "object"},
          {"required", {"from_layer", "to_layer", "sequence"}},
          {"properties",
           {{"from_layer", {{"type", "integer"}, {"minimum", 2}, {"maximum", 100000}}},
            {"to_layer", {{"type", "integer"}, {"minimum", 2}, {"maximum", 100000}}},
            {"sequence", slots_property()}}},
          {"additionalProperties", false}}}};
    json bed_types = json::array({"default"});
    for (const std::string& v : print_config_def.get("curr_bed_type")->enum_values)
        bed_types.push_back(v);
    t.input_schema = {{"type", "object"},
                      {"required", {"index"}},
                      {"properties",
                       {{"index", index_property()},
                        {"name", name_property()},
                        {"bed_type", {{"enum", bed_types}}},
                        {"print_sequence", {{"enum", {"default", "by layer", "by object"}}}},
                        {"first_layer_print_sequence", slots_property()},
                        {"other_layers_print_sequence", other_layers},
                        {"spiral_mode", {{"enum", {"default", "off"}}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&    p     = plater();
                const int       index = args["index"];
                GUI::PartPlate& plate = plate_at(p, index);
                const size_t    filaments = GUI::wxGetApp().preset_bundle->filament_presets.size();
                // The current values with the arguments over them, all checked before anything changes.
                std::vector<std::string> unsupported;
                if (const VendorProfile::PrinterModel* pm = p.get_curr_printer_model())
                    unsupported = pm->not_support_bed_types;
                const PlateSettings s = apply_plate_settings_args(plate_settings_of(plate), args, filaments, unsupported);
                AutomationScope scope(ctx, "plates.set_settings"); // folds the plate switch into this step
                use_plate(p, json{{"plate", index}}, ctx, "plates.set_settings");
                p.apply_plate_settings(s.bed_type, s.first_layer_print_sequence, s.other_layers_print_sequence, s.print_sequence,
                                       s.spiral_mode);
                if (args.contains("name"))
                    p.rename_plate(index, args["name"]);
                return plate_entry(p, index);
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

} // namespace

void register_plate_tools(Registry& registry)
{
    registry.add(list_tool());
    registry.add(add_tool());
    registry.add(delete_tool());
    registry.add(select_tool());
    registry.add(move_objects_tool());
    registry.add(set_settings_tool());
}

} // namespace Slic3r::AISlicer
