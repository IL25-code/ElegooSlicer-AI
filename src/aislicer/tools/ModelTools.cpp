// SPDX-License-Identifier: AGPL-3.0-only
// model.* tools on whole objects and instances (docs/plan/03-tool-catalog.md, "Model"). Parts and
// height ranges are in PartTools.cpp. Each mutating call is one undo step named "AI: <tool>": ids are
// resolved before the step is opened, so a refused call leaves no empty step behind.
#include "Tools.hpp"

#include "ModelAccess.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../EventHub.hpp"
#include "../PathPolicy.hpp"
#include "../Registry.hpp"

#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Format/bbs_3mf.hpp> // LoadStrategy, SaveStrategy
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/Utils.hpp>
#include <libslic3r/libslic3r.h>
#include <slic3r/GUI/GLCanvas3D.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/GUI_Geometry.hpp>
#include <slic3r/GUI/GUI_ObjectList.hpp>
#include <slic3r/GUI/Jobs/Job.hpp>
#include <slic3r/GUI/Jobs/Worker.hpp>
#include <slic3r/GUI/ObjectDataViewModel.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/Selection.hpp>

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include <wx/dataview.h>
#include <wx/string.h>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

json vec3(const Vec3d& v) { return json::array({v.x(), v.y(), v.z()}); }
Vec3d to_vec3(const json& j) { return {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()}; }
json vec3_property(double min, double max)
{
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", min}, {"maximum", max}}}};
}

json import_object_json(const ModelObject& o)
{
    json j = {{"object_id", o.id().id}, {"name", o.name}, {"volumes", o.volumes.size()}, {"instances", o.instances.size()}};
    if (!o.instances.empty()) {
        const BoundingBoxf3 bb = o.instance_bounding_box(0);
        j["bbox"]              = {{"min", vec3(bb.min)}, {"max", vec3(bb.max)}};
    }
    return j;
}

// Where every instance of the listed objects (all when empty) is now.
json placements(const Model& model, const std::set<size_t>& only = {})
{
    json out = json::array();
    for (size_t o = 0; o < model.objects.size(); ++o) {
        if (!only.empty() && only.count(o) == 0)
            continue;
        const ModelObject* obj = model.objects[o];
        for (size_t i = 0; i < obj->instances.size(); ++i) {
            const Geometry::Transformation& t = obj->instances[i]->get_transformation();
            const Vec3d                     r = t.get_rotation() * (180. / PI);
            out.push_back({{"object_id", obj->id().id},
                           {"instance_id", obj->instances[i]->id().id},
                           {"plate", GUI::wxGetApp().plater()->get_partplate_list().find_instance(int(o), int(i))},
                           {"offset", vec3(t.get_offset())},
                           {"rotation_deg", vec3(r)}});
        }
    }
    return out;
}

std::set<std::size_t> object_ids_of(const Model& model)
{
    std::set<std::size_t> ids;
    for (const ModelObject* o : model.objects)
        ids.insert(o->id().id);
    return ids;
}

// Objects the call added, in model order.
json added_objects(const Model& model, const std::set<std::size_t>& before)
{
    json ids = json::array();
    for (const ModelObject* o : model.objects)
        if (before.count(o->id().id) == 0)
            ids.push_back(o->id().id);
    return ids;
}

// Runs `start` (which queues an arrange, orient or fill job) on the UI thread inside the call's undo
// step, then waits on this thread until the Plater's job worker is idle again. Dialogs the job opens
// are answered meanwhile, like those of a slicing job.
json run_plater_job(CallContext& ctx, const std::string& tool, std::chrono::milliseconds timeout,
                    const std::function<void(GUI::Plater&)>& start, const std::function<json(GUI::Plater&)>& result)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::shared_ptr<GUI::Plater::SuppressSnapshots> quiet;
    run_on_ui(
        [&] {
            GUI::Plater& p = plater();
            if (!p.get_ui_job_worker().is_idle())
                throw ToolError("BUSY", "Another arrange, orient or fill job is running");
            if (job_status(JobKind::Slice).running() || job_status(JobKind::Export).running())
                throw ToolError("BUSY", "Slicing or an export is running; wait for it with slice.wait");
            AutomationScope scope(ctx, tool);
            set_background_hold(true);
            start(p);
            // The job's finalize step runs after this undo step closes (fill takes "Add selected to
            // list" there); snapshots stay off until the job ends, so it stays part of the step.
            quiet = std::make_shared<GUI::Plater::SuppressSnapshots>(&p);
            return json();
        },
        ctx, timeout);
    // The hold and the snapshot suppression end with the job, also when the wait fails. Posted, so
    // they run on the UI thread before any later call.
    // shortcut: after TIMEOUT or CANCELLED the job keeps running unsuppressed, so a snapshot its
    // finalize takes becomes a second undo step; release only once idle if that shows up in practice.
    Slic3r::ScopeGuard release([&quiet] {
        set_background_hold(job_status(JobKind::Slice).running() || job_status(JobKind::Export).running());
        if (quiet)
            GUI::wxGetApp().CallAfter([q = std::move(quiet)]() mutable { q.reset(); });
    });
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0)
            throw ToolError("TIMEOUT", "The " + tool + " job is still running");
        if (run_on_ui([] { return json(plater().get_ui_job_worker().is_idle()); }, ctx, left).get<bool>())
            break;
        if (ctx.is_cancelled())
            throw ToolError("CANCELLED", "The wait was cancelled; the job keeps running");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    for (json& d : take_background_diagnostics())
        ctx.diagnostics.push_back(std::move(d));
    return run_on_ui([&] { return result(plater()); }, ctx, std::chrono::seconds(30));
}

ToolDef import_tool()
{
    ToolDef t;
    t.name        = "model.import";
    t.title       = "Import model files";
    t.description = "Add the objects of STL, STEP, OBJ, 3MF or other model files to the plate, as File > Import does, "
                    "as one undo step named \"AI: model.import\". Paths are absolute or start with ~/ and must lie in "
                    "the home folder outside hidden folders. Only geometry is loaded, not a project's settings.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"paths"}},
                      {"properties",
                       {{"paths", {{"type", "array"}, {"minItems", 1}, {"maxItems", 100}, {"items", path_property()}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const PathPolicy                     policy = default_path_policy(data_dir());
        std::vector<boost::filesystem::path> paths;
        for (const std::string p : args["paths"])
            paths.push_back(check_read_path(policy, p));

        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&        p = plater();
                AutomationScope     scope(ctx, "model.import");
                std::vector<size_t> loaded = p.load_files(paths, LoadStrategy::LoadModel, /*ask_multi=*/false);
                if (loaded.empty())
                    throw ToolError("INVALID_ARGUMENT", "No object was loaded from the files", {{"diagnostics", ctx.diagnostics}});
                json objects = json::array();
                for (size_t idx : loaded)
                    if (idx < p.model().objects.size())
                        objects.push_back(import_object_json(*p.model().objects[idx]));
                return json{{"objects", objects}};
            },
            ctx, timeout_of(args, std::chrono::minutes(2)));
        return r;
    };
    return t;
}

ToolDef delete_tool()
{
    ToolDef t;
    t.name        = "model.delete";
    t.title       = "Delete objects";
    t.description = "Delete objects from the project, as Delete in the object list does, as one undo step. Pass object_ids, or all: true.";
    t.read_only    = false;
    t.destructive  = true;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"properties", {{"object_ids", ids_property("object")}, {"all", {{"const", true}}}, {"timeout_ms", timeout_property()}}},
                      {"oneOf", {{{"required", {"object_ids"}}}, {{"required", {"all"}}}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                if (args.contains("all")) {
                    const size_t    n = p.model().objects.size();
                    AutomationScope scope(ctx, "model.delete");
                    p.delete_all_objects_from_model();
                    return json{{"deleted", n}};
                }
                const std::vector<size_t> idxs = object_indices(p.model(), args["object_ids"]);
                select_objects(p, idxs);
                AutomationScope scope(ctx, "model.delete");
                // The Delete key: Plater::delete_object_from_model leaves the object list entries behind.
                p.remove_selected();
                return json{{"deleted", idxs.size()}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef duplicate_tool()
{
    ToolDef t;
    t.name        = "model.duplicate";
    t.title       = "Add instances";
    t.description = "Add instances (copies sharing the object's settings) of an object, as the + button does, as one undo step. "
                    "With arrange: true (default) the plate is arranged afterwards, as Arrange does.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"object_id"}},
                      {"properties",
                       {{"object_id", id_property("object")},
                        {"count", {{"type", "integer"}, {"minimum", 1}, {"maximum", 100}, {"default", 1}}},
                        {"arrange", {{"type", "boolean"}, {"default", true}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const std::size_t     id    = args["object_id"];
        const int             count = args.value("count", 1);
        std::set<std::size_t> before;
        ToolResult            r;
        r.content = run_plater_job(
            ctx, "model.duplicate", timeout_of(args, std::chrono::minutes(2)),
            [&](GUI::Plater& p) {
                const size_t idx = object_index(p.model(), id);
                for (const ModelInstance* i : p.model().objects[idx]->instances)
                    before.insert(i->id().id);
                select_objects(p, {idx});
                p.increase_instances(size_t(count));
                if (args.value("arrange", true)) {
                    p.set_prepare_state(GUI::Job::PREPARE_STATE_DEFAULT);
                    p.arrange();
                }
            },
            [&](GUI::Plater& p) {
                const size_t idx = object_index(p.model(), id);
                json         ids = json::array();
                for (const ModelInstance* i : p.model().objects[idx]->instances)
                    if (before.count(i->id().id) == 0)
                        ids.push_back(i->id().id);
                return json{{"instance_ids", ids}, {"placements", placements(p.model(), {idx})}};
            });
        return r;
    };
    return t;
}

ToolDef clone_tool()
{
    ToolDef t;
    t.name        = "model.clone";
    t.title       = "Clone objects";
    t.description = "Copy objects as new, independent objects, as Clone does (count copies of each), as one undo step.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"object_ids"}},
                      {"properties",
                       {{"object_ids", ids_property("object")},
                        {"count", {{"type", "integer"}, {"minimum", 1}, {"maximum", 100}, {"default", 1}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&                p      = plater();
                const std::vector<size_t>   idxs   = object_indices(p.model(), args["object_ids"]);
                const std::set<std::size_t> before = object_ids_of(p.model());
                select_objects(p, idxs);
                AutomationScope scope(ctx, "model.clone");
                // What the Clone dialog does once confirmed (CloneDialog.cpp), without the dialog.
                p.canvas3D()->get_selection().clone(args.value("count", 1));
                return json{{"object_ids", added_objects(p.model(), before)}};
            },
            ctx, timeout_of(args, std::chrono::minutes(1)));
        return r;
    };
    return t;
}

ToolDef fill_plate_tool()
{
    ToolDef t;
    t.name        = "model.fill_plate";
    t.title       = "Fill plate with instances";
    t.description = "Fill the object's plate with as many instances of it as fit, as Fill bed with copies does, as one undo step.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"object_id"}},
                      {"properties", {{"object_id", id_property("object")}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const std::size_t     id = args["object_id"];
        std::set<std::size_t> before;
        ToolResult            r;
        r.content = run_plater_job(
            ctx, "model.fill_plate", timeout_of(args, std::chrono::minutes(5)),
            [&](GUI::Plater& p) {
                const size_t idx = object_index(p.model(), id);
                for (const ModelInstance* i : p.model().objects[idx]->instances)
                    before.insert(i->id().id);
                select_objects(p, {idx});
                p.fill_bed_with_instances();
            },
            [&](GUI::Plater& p) {
                const size_t idx = object_index(p.model(), id);
                json         ids = json::array();
                for (const ModelInstance* i : p.model().objects[idx]->instances)
                    if (before.count(i->id().id) == 0)
                        ids.push_back(i->id().id);
                return json{{"instance_ids", ids}};
            });
        return r;
    };
    return t;
}

ToolDef arrange_tool()
{
    ToolDef t;
    t.name        = "model.arrange";
    t.title       = "Arrange";
    t.description = "Arrange objects, as Arrange does: all plates (default) or only the objects of one plate, as the plate's "
                    "arrange button does. Spacing and rotation follow the arrange settings of the GUI. One undo step.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"properties",
                       {{"plate", {{"oneOf", {{{"type", "integer"}, {"minimum", 0}, {"maximum", 1000}}, {{"const", "all"}}}}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_plater_job(
            ctx, "model.arrange", timeout_of(args, std::chrono::minutes(5)),
            [&](GUI::Plater& p) {
                if (p.model().objects.empty())
                    throw ToolError("PRECONDITION_FAILED", "There is nothing to arrange");
                const bool one_plate = args.contains("plate") && args["plate"].is_number();
                if (one_plate) {
                    const int index = args["plate"];
                    if (index >= p.get_partplate_list().get_plate_count())
                        throw ToolError("NOT_FOUND", "There is no plate " + std::to_string(index));
                    p.select_plate(index);
                }
                show_3d_view(p);
                p.set_prepare_state(one_plate ? GUI::Job::PREPARE_STATE_MENU : GUI::Job::PREPARE_STATE_DEFAULT);
                p.arrange();
            },
            [](GUI::Plater& p) { return json{{"placements", placements(p.model())}}; });
        return r;
    };
    return t;
}

ToolDef orient_tool()
{
    ToolDef t;
    t.name        = "model.auto_orient";
    t.title       = "Auto orient";
    t.description = "Rotate objects to the orientation that prints best, as Auto orient does, as one undo step. Default: all objects.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"properties", {{"object_ids", ids_property("object")}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        std::set<size_t> only;
        ToolResult       r;
        r.content = run_plater_job(
            ctx, "model.auto_orient", timeout_of(args, std::chrono::minutes(5)),
            [&](GUI::Plater& p) {
                if (p.model().objects.empty())
                    throw ToolError("PRECONDITION_FAILED", "There is nothing to orient");
                std::vector<size_t> idxs;
                if (args.contains("object_ids"))
                    idxs = object_indices(p.model(), args["object_ids"]);
                else
                    for (size_t i = 0; i < p.model().objects.size(); ++i)
                        idxs.push_back(i);
                only = {idxs.begin(), idxs.end()};
                select_objects(p, idxs);
                p.orient();
            },
            [&](GUI::Plater& p) { return json{{"placements", placements(p.model(), only)}}; });
        return r;
    };
    return t;
}

// The transform the Move, Rotate and Scale panels apply (GizmoObjectManipulation.cpp), from arguments.
json transform(GUI::Plater& p, const json& args, CallContext& ctx)
{
    const json& target  = args["target"];
    size_t      obj_idx = 0;
    const bool  volume  = target.contains("volume_id");
    if (volume) {
        const VolumeRef v = find_volume(p.model(), target["volume_id"]);
        obj_idx           = v.object_idx;
        select_volume(p, v.object_idx, v.volume_idx);
    } else if (target.contains("instance_id")) {
        const InstanceRef i = find_instance(p.model(), target["object_id"], target["instance_id"]);
        obj_idx             = i.object_idx;
        select_instance(p, i.object_idx, i.instance_idx);
    } else {
        obj_idx = object_index(p.model(), target["object_id"]);
        select_objects(p, {obj_idx});
    }
    const bool absolute = args.value("mode", std::string("relative")) == "absolute";

    GUI::GLCanvas3D& canvas = *p.canvas3D();
    GUI::Selection&  sel    = canvas.get_selection();
    AutomationScope  scope(ctx, "model.transform");
    if (args.contains("mirror")) {
        const std::string axis = args["mirror"];
        sel.setup_cache();
        sel.mirror(axis == "x" ? X : axis == "y" ? Y : Z, GUI::TransformationType::World_Relative_Joint);
        canvas.do_mirror("");
    }
    if (args.contains("rotate_deg")) {
        GUI::TransformationType type;
        if (absolute) {
            type.set_local();
            type.set_absolute();
        } else
            type.set_relative();
        if (!volume && sel.is_single_full_instance())
            type.set_independent();
        sel.setup_cache();
        sel.rotate(to_vec3(args["rotate_deg"]) * (PI / 180.), type);
        canvas.do_rotate("");
    }
    if (args.contains("scale") || args.contains("size_mm")) {
        const Vec3d current = volume ? sel.get_first_volume()->get_volume_scaling_factor() :
                                       sel.get_first_volume()->get_instance_scaling_factor();
        Vec3d factor;
        if (args.contains("size_mm")) {
            const Vec3d size = to_vec3(args["size_mm"]);
            // A part's size is that of its mesh times its own scale; an object's is unscaled.
            const Vec3d now = volume ? sel.get_first_volume()->bounding_box().size().cwiseProduct(current) :
                                       sel.get_full_unscaled_instance_local_bounding_box().size();
            factor          = size.cwiseQuotient(now);
            if (volume)
                factor = factor.cwiseProduct(current);
        } else {
            factor = args["scale"].is_number() ? Vec3d(Vec3d::Ones() * args["scale"].get<double>()) : to_vec3(args["scale"]);
            if (!absolute)
                factor = factor.cwiseProduct(current);
        }
        GUI::TransformationType type;
        if (volume) {
            type.set_local();
            type.set_absolute();
        }
        sel.setup_cache();
        sel.scale(factor, type);
        canvas.do_scale("");
    }
    if (args.contains("translate")) {
        Vec3d delta = to_vec3(args["translate"]);
        if (absolute)
            delta -= volume ? sel.get_first_volume()->get_volume_offset() : sel.get_first_volume()->get_instance_offset();
        GUI::TransformationType type;
        type.set_relative();
        if (volume)
            type.set_instance();
        sel.setup_cache();
        sel.translate(delta, type);
        canvas.do_move("");
    }
    return {{"object", object_json(*p.model().objects[obj_idx])}};
}

ToolDef transform_tool()
{
    ToolDef t;
    t.name        = "model.transform";
    t.title       = "Move, rotate, scale or mirror";
    t.description = "Transform an object, one instance of it, or one part, as the Move, Rotate, Scale and Mirror tools do, as one "
                    "undo step. Objects use world coordinates in mm and degrees; a part moves in its object's coordinates. "
                    "mode: relative (default) adds to the current transform, absolute sets position, rotation or scale. "
                    "scale is a factor (1 = unchanged); size_mm sets the size along the object's own axes. Mirror, rotate, "
                    "scale and move are applied in that order. Objects stay on the bed, as in the GUI.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {
        {"type", "object"},
        {"required", {"target"}},
        {"properties",
         {{"target",
           {{"oneOf",
             {{{"type", "object"},
               {"required", {"object_id"}},
               {"properties", {{"object_id", id_property("object")}, {"instance_id", id_property("instance")}}},
               {"additionalProperties", false}},
              {{"type", "object"}, {"required", {"volume_id"}}, {"properties", {{"volume_id", id_property("part")}}}, {"additionalProperties", false}}}}}},
          {"translate", vec3_property(-10000, 10000)},
          {"rotate_deg", vec3_property(-3600, 3600)},
          {"scale", {{"oneOf", {{{"type", "number"}, {"minimum", 0.0001}, {"maximum", 10000}}, vec3_property(0.0001, 10000)}}}},
          {"size_mm", vec3_property(0.001, 10000)},
          {"mirror", {{"enum", {"x", "y", "z"}}}},
          {"mode", {{"enum", {"relative", "absolute"}}, {"default", "relative"}}},
          {"timeout_ms", timeout_property()}}},
        {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        if (args.contains("scale") && args.contains("size_mm"))
            throw ToolError("INVALID_ARGUMENT", "Pass scale or size_mm, not both");
        if (!(args.contains("translate") || args.contains("rotate_deg") || args.contains("scale") || args.contains("size_mm") ||
              args.contains("mirror")))
            throw ToolError("INVALID_ARGUMENT", "Nothing to do: pass translate, rotate_deg, scale, size_mm or mirror");
        ToolResult r;
        r.content = run_on_ui([&] { return transform(plater(), args, ctx); }, ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef split_tool()
{
    ToolDef t;
    t.name        = "model.split";
    t.title       = "Split";
    t.description = "Split an object made of separate shells into objects (into: objects, default) or into parts of the same "
                    "object (into: parts), as Split to objects and Split to parts do, as one undo step.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"object_id"}},
                      {"properties",
                       {{"object_id", id_property("object")},
                        {"into", {{"enum", {"objects", "parts"}}, {"default", "objects"}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&     p       = plater();
                const size_t     idx     = object_index(p.model(), args["object_id"]);
                const bool       objects = args.value("into", std::string("objects")) == "objects";
                GUI::ObjectList& list    = *GUI::wxGetApp().obj_list();
                select_objects(p, {idx});
                if (!list.is_splittable(objects))
                    throw ToolError("PRECONDITION_FAILED", "The object has a single shell and cannot be split");
                const std::set<std::size_t> before = object_ids_of(p.model());
                AutomationScope             scope(ctx, "model.split");
                if (objects) {
                    p.split_object(); // the selected object, as the menu does (split_object(int) has no definition)
                    return json{{"object_ids", added_objects(p.model(), before)}};
                }
                p.split_volume();
                json parts = json::array();
                for (const ModelVolume* v : p.model().objects[idx]->volumes)
                    parts.push_back(v->id().id);
                return json{{"volume_ids", parts}};
            },
            ctx, timeout_of(args, std::chrono::minutes(1)));
        return r;
    };
    return t;
}

ToolDef merge_tool()
{
    ToolDef t;
    t.name        = "model.merge";
    t.title       = "Merge objects";
    t.description = "Merge objects into one object whose parts they become, as Merge does, as one undo step.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"object_ids"}},
                      {"properties", {{"object_ids", ids_property("object")}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&              p    = plater();
                const std::vector<size_t> idxs = object_indices(p.model(), args["object_ids"]);
                if (idxs.size() < 2)
                    throw ToolError("INVALID_ARGUMENT", "Merging needs at least two objects");
                GUI::ObjectList& list = *GUI::wxGetApp().obj_list();
                select_objects(p, idxs);
                if (!list.can_merge_to_multipart_object())
                    throw ToolError("PRECONDITION_FAILED", "These objects cannot be merged");
                const std::set<std::size_t> before = object_ids_of(p.model());
                AutomationScope             scope(ctx, "model.merge");
                list.merge(/*to_multipart_object=*/true);
                const json added = added_objects(p.model(), before);
                if (added.size() != 1)
                    throw ToolError("INTERNAL", "The merge did not create one object; see the diagnostics", {{"diagnostics", ctx.diagnostics}});
                return json{{"object_id", added[0]}};
            },
            ctx, timeout_of(args, std::chrono::minutes(1)));
        return r;
    };
    return t;
}

ToolDef rename_tool()
{
    ToolDef t;
    t.name        = "model.rename";
    t.title       = "Rename";
    t.description = "Rename an object or a part, as Rename in the object list does, as one undo step.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"name"}},
                      {"properties",
                       {{"object_id", id_property("object")},
                        {"volume_id", id_property("part")},
                        {"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 255}}},
                        {"timeout_ms", timeout_property()}}},
                      {"oneOf", {{{"required", {"object_id"}}}, {{"required", {"volume_id"}}}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const std::string name = args["name"];
        // The characters the object list's rename refuses (ObjectList::rename_item).
        if (name.find_first_of("<>:/\\|?*\"") != std::string::npos)
            throw ToolError("INVALID_ARGUMENT", "A name cannot contain any of <>:/\\|?*\"");
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&              p     = plater();
                GUI::ObjectDataViewModel& model = *GUI::wxGetApp().obj_list()->GetModel();
                wxDataViewItem            item;
                if (args.contains("volume_id")) {
                    const VolumeRef v = find_volume(p.model(), args["volume_id"]);
                    if (v.object->volumes.size() < 2)
                        throw ToolError("INVALID_ARGUMENT", "A single-part object has no part entry; rename the object");
                    item = model.GetItemByVolumeId(int(v.object_idx), model.get_real_volume_index_in_ui(int(v.object_idx), int(v.volume_idx)));
                } else
                    item = model.GetObjectItem(p.model().objects[object_index(p.model(), args["object_id"])]);
                if (!item.IsOk())
                    throw ToolError("INTERNAL", "The object list has no entry for this item");
                AutomationScope scope(ctx, "model.rename");
                // The object list's rename: the entry's name first, then the model from it.
                model.SetName(wxString::FromUTF8(name), item);
                GUI::wxGetApp().obj_list()->update_name_in_model(item);
                return json{{"name", name}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef printable_tool()
{
    ToolDef t;
    t.name        = "model.set_printable";
    t.title       = "Set printable";
    t.description = "Mark an object (all its instances) or one instance as printable or not, as Printable in the object "
                    "list does, as one undo step. Unprintable instances are skipped when slicing.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"object_id", "printable"}},
                      {"properties",
                       {{"object_id", id_property("object")},
                        {"instance_id", id_property("instance")},
                        {"printable", {{"type", "boolean"}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&        p         = plater();
                const bool          printable = args["printable"];
                const size_t        idx       = object_index(p.model(), args["object_id"]);
                ModelObject*        o         = p.model().objects[idx];
                std::vector<size_t> instances;
                if (args.contains("instance_id"))
                    instances.push_back(find_instance(p.model(), args["object_id"], args["instance_id"]).instance_idx);
                else
                    for (size_t i = 0; i < o->instances.size(); ++i)
                        instances.push_back(i);
                AutomationScope scope(ctx, "model.set_printable");
                // ObjectList::toggle_printable_state, with the state given instead of toggled.
                GUI::ObjectList& list = *GUI::wxGetApp().obj_list();
                for (size_t i : instances) {
                    o->instances[i]->printable = printable;
                    list.update_printable_state(int(idx), int(i));
                }
                p.get_view3D_canvas3D()->update_instance_printable_state_for_objects({idx});
                p.update();
                p.reload_paint_after_background_process_apply();
                return json{{"printable", printable}, {"instances", instances.size()}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef export_stl_tool()
{
    ToolDef t;
    t.name        = "model.export_stl";
    t.title       = "Export STL";
    t.description = "Write objects as STL, as Export > Export all objects as STL does (object_ids: those objects only). "
                    "With separate: true each object goes to its own file in the folder given as path. Paths are absolute "
                    "or start with ~/, in the home folder outside hidden folders; an existing file is replaced only with "
                    "overwrite: true. Does not change the project.";
    t.destructive  = true;
    t.input_schema = {{"type", "object"},
                      {"required", {"path"}},
                      {"properties",
                       {{"path", path_property()},
                        {"object_ids", ids_property("object")},
                        {"separate", {{"type", "boolean"}, {"default", false}}},
                        {"overwrite", {{"type", "boolean"}, {"default", false}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const bool separate = args.value("separate", false);
        // A folder for separate files exists or is created; the files in it get new names, never replaced ones.
        const auto path = check_write_path(default_path_policy(data_dir()), args["path"], args.value("overwrite", false) || separate);
        if (separate)
            boost::filesystem::create_directories(path);
        else if (path.extension() != ".stl")
            throw ToolError("INVALID_ARGUMENT", "The path must end in .stl");
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                if (p.model().objects.empty())
                    throw ToolError("PRECONDITION_FAILED", "There is nothing to export");
                const bool only = args.contains("object_ids");
                if (only) {
                    const std::vector<size_t> idxs = object_indices(p.model(), args["object_ids"]);
                    // Upstream writes one selected object to a single file, which a folder path cannot take.
                    if (separate && idxs.size() < 2)
                        throw ToolError("INVALID_ARGUMENT", "separate: true needs two or more objects; export one object without it");
                    select_objects(p, idxs);
                }
                // An overwritten file is removed first, so a failed write is not mistaken for success.
                if (!separate && boost::filesystem::exists(path))
                    boost::filesystem::remove(path);
                std::set<std::string> before;
                if (separate)
                    for (const auto& entry : boost::filesystem::directory_iterator(path))
                        before.insert(entry.path().string());
                AutomationScope   scope(ctx);
                const std::string target = separate ? path.string() + "/" : path.string();
                p.export_stl(false, only, separate, GUI::FT_STL, wxString::FromUTF8(target));
                json files = json::array();
                if (separate) {
                    for (const auto& entry : boost::filesystem::directory_iterator(path))
                        if (before.count(entry.path().string()) == 0)
                            files.push_back(entry.path().string());
                } else if (boost::filesystem::exists(path))
                    files.push_back(path.string());
                if (files.empty())
                    throw ToolError("INTERNAL", "No STL was written; see the diagnostics", {{"diagnostics", ctx.diagnostics}});
                return json{{"paths", files}};
            },
            ctx, timeout_of(args, std::chrono::minutes(2)));
        return r;
    };
    return t;
}

} // namespace

void register_model_tools(Registry& registry)
{
    registry.add(import_tool());
    registry.add(delete_tool());
    registry.add(duplicate_tool());
    registry.add(clone_tool());
    registry.add(fill_plate_tool());
    registry.add(arrange_tool());
    registry.add(orient_tool());
    registry.add(transform_tool());
    registry.add(split_tool());
    registry.add(merge_tool());
    registry.add(rename_tool());
    registry.add(printable_tool());
    registry.add(export_stl_tool());
}

} // namespace Slic3r::AISlicer
