// SPDX-License-Identifier: AGPL-3.0-only
// The semantic gizmo tools (docs/plan/03-tool-catalog.md, "Painting", model.cut, model.lay_flat):
// what the painting, cut and lay-on-face gizmos do, chosen by a rule instead of the mouse. The rule
// logic is in GizmoLogic.cpp; this file applies it to the model as the gizmos do, one undo step per
// call. render.paint is in RenderTools.cpp.
#include "Tools.hpp"

#include "ModelAccess.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../GizmoLogic.hpp"
#include "../Registry.hpp"

#include <libslic3r/AppConfig.hpp>
#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/CutUtils.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/LayOnFace.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/ObjectID.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/TriangleMesh.hpp>
#include <libslic3r/TriangleSelector.hpp>
#include <libslic3r/libslic3r.h>
#include <slic3r/GUI/GLCanvas3D.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/GUI_ObjectList.hpp>
#include <slic3r/GUI/Gizmos/GLGizmosManager.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/Selection.hpp>

#include <chrono>
#include <cstddef>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::GUI {
// Defined in GLGizmoCut.cpp without a header; the cut gizmo calls them around a cut (perform_cut).
void update_object_cut_id(CutObjectBase& cut_id, ModelObjectCutAttributes attributes, const int dowels_count);
void synchronize_model_after_cut(Model& model, const CutObjectBase& cut_id);
} // namespace Slic3r::GUI

namespace Slic3r::AISlicer {

namespace {

enum class Kind { Supports, Seam, Color, FuzzySkin };

const std::map<std::string, Kind>& kinds()
{
    static const std::map<std::string, Kind> m = {
        {"supports", Kind::Supports}, {"seam", Kind::Seam}, {"color", Kind::Color}, {"fuzzy_skin", Kind::FuzzySkin}};
    return m;
}

FacetsAnnotation& facets_of(ModelVolume& v, Kind kind)
{
    switch (kind) {
    case Kind::Supports: return v.supported_facets;
    case Kind::Seam: return v.seam_facets;
    case Kind::Color: return v.mmu_segmentation_facets;
    default: return v.fuzzy_skin_facets;
    }
}

json vec3(const Vec3d& v) { return json::array({v.x(), v.y(), v.z()}); }
Vec3d to_vec3(const json& a) { return {a[0].get<double>(), a[1].get<double>(), a[2].get<double>()}; }
json direction_property()
{
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1e5}, {"maximum", 1e5}}}};
}

json target_property()
{
    return {{"type", "object"},
            {"required", {"object_id"}},
            {"properties", {{"object_id", id_property("object")}, {"volume_ids", ids_property("part")}}},
            {"additionalProperties", false}};
}

struct Target
{
    size_t                    object_idx = 0;
    ModelObject*              object     = nullptr;
    std::vector<ModelVolume*> volumes;
};

// The parts `target` names, or all solid parts of the object. Only solid parts can be painted, as
// in the painting gizmos (they skip modifiers, negative volumes and support enforcers/blockers).
Target resolve(GUI::Plater& p, const json& target)
{
    Target t;
    t.object_idx = object_index(p.model(), target["object_id"]);
    t.object     = p.model().objects[t.object_idx];
    if (!target.contains("volume_ids")) {
        for (ModelVolume* v : t.object->volumes)
            if (v->is_model_part())
                t.volumes.push_back(v);
        return t;
    }
    std::set<size_t> seen;
    for (const json& id : target["volume_ids"]) {
        const VolumeRef v = find_volume(p.model(), id);
        if (v.object != t.object)
            throw ToolError("NOT_FOUND", "Part " + std::to_string(id.get<size_t>()) + " is not a part of object " +
                                             std::to_string(target["object_id"].get<size_t>()));
        if (!v.volume->is_model_part())
            throw ToolError("INVALID_ARGUMENT", "Part " + std::to_string(id.get<size_t>()) + " is a " +
                                                    volume_type_name(int(v.volume->type())) + "; only solid parts can be painted");
        if (seen.insert(v.volume_idx).second)
            t.volumes.push_back(v.volume);
    }
    return t;
}

// Paint rules are evaluated where the first instance puts the part.
Transform3d world_of(const ModelObject& o, const ModelVolume& v) { return o.instances.front()->get_matrix() * v.get_matrix(); }

// A painting gizmo keeps its own copy of the paint and writes it back on its next stroke, so an
// open gizmo is closed before the model changes under it.
void close_gizmos(GUI::Plater& p) { p.canvas3D()->get_gizmos_manager().reset_all_states(); }

// What the painting gizmos' update_model_object does after a stroke, and the model change notice.
void paint_changed(GUI::Plater& p, size_t object_idx, Kind kind)
{
    GUI::wxGetApp().obj_list()->update_info_items(object_idx);
    if (kind == Kind::Color)
        p.get_partplate_list().notify_instance_update(int(object_idx), 0);
    p.changed_object(int(object_idx));
}

json area_json(const PaintArea& a) { return {{"facets", a.facets}, {"area_mm2", a.area_mm2}}; }

// paint.supports, paint.seam, paint.color, paint.fuzzy_skin.
ToolDef paint_tool(const std::string& kind_name, const std::string& title, const std::string& what, json extra_property,
                   const std::string& extra_name)
{
    const Kind kind = kinds().at(kind_name);
    ToolDef    t;
    t.name        = "paint." + kind_name;
    t.title       = title;
    t.description = what +
                    " on the facets a rule selects, as one undo step. Rules (world coordinates, where the first instance is): "
                    "overhang (normal within max_angle_deg of straight down, the gizmo's overhang highlight), height (facets "
                    "crossing the slab z_min..z_max, split at its faces as the height range brush does), box (facets fully "
                    "inside), normal (normal within tolerance_deg of direction), facets (original-mesh facet indices, at most "
                    "100000), seed (smart fill from the facet at point, across edges bending at most angle_deg), all. The other "
                    "rules paint whole facets. combine: add (default) paints over the matched area, replace first clears this "
                    "kind of paint from the parts, subtract clears this kind of paint from the matched area whatever its state. "
                    "Only solid parts can be painted; without volume_ids all of the object's solid parts are. A rule that "
                    "matches nothing changes nothing and takes no undo step (facets_painted 0 and a warning).";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"target", "rule", extra_name}},
                      {"properties",
                       {{"target", target_property()},
                        {"rule", paint_rule_property()},
                        {"combine", paint_combine_property()},
                        {extra_name, std::move(extra_property)},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [kind, tool = t.name, extra_name](const json& args, CallContext& ctx) {
        const PaintCombine combine = parse_paint_combine(args.value("combine", std::string("add")));
        ToolResult         r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&        p     = plater();
                const Target        t     = resolve(p, args["target"]);
                EnforcerBlockerType state = EnforcerBlockerType::NONE;
                if (kind == Kind::Color) {
                    const int slot  = args["slot"];
                    const int slots = GUI::wxGetApp().filaments_cnt();
                    if (slot > slots)
                        throw ToolError("INVALID_ARGUMENT",
                                        "Filament slot " + std::to_string(slot) + " does not exist; there are " + std::to_string(slots),
                                        {{"slots", slots}});
                    // The color painting gizmo is offered only with more than one filament.
                    if (slot > 0 && slots < 2)
                        throw ToolError("PRECONDITION_FAILED", "Color painting needs at least two filaments; add one with filaments.set_count");
                    state = EnforcerBlockerType(slot);
                } else {
                    const std::string s = args[extra_name];
                    state = s == "enforce" || s == "enable" ? EnforcerBlockerType::ENFORCER :
                            s == "block"                    ? EnforcerBlockerType::BLOCKER :
                                                              EnforcerBlockerType::NONE;
                }
                // Painted on copies first, so a refused rule leaves the model and the undo stack alone.
                std::vector<std::unique_ptr<TriangleSelector>> selectors;
                PaintArea                                      matched;
                for (ModelVolume* v : t.volumes) {
                    const Transform3d world = world_of(*t.object, *v);
                    selectors.push_back(std::make_unique<TriangleSelector>(v->mesh()));
                    selectors.back()->deserialize(facets_of(*v, kind).get_data(), false);
                    paint_rule(*selectors.back(), v->mesh().its, world, args["rule"], state, combine);
                    const PaintArea a = rule_area(v->mesh(), world, args["rule"]);
                    matched.facets += a.facets;
                    matched.area_mm2 += a.area_mm2;
                }
                if (matched.facets == 0) {
                    ctx.diagnostics.push_back({{"kind", "warning"}, {"message", "The rule matched no facet; nothing was painted"}});
                    return json{{"facets_painted", 0}, {"area_mm2", 0.}};
                }
                // The painting gizmos work in the 3D view, and undo too (Plater::can_undo).
                show_3d_view(p);
                AutomationScope scope(ctx, tool);
                close_gizmos(p);
                bool updated = false;
                for (size_t i = 0; i < t.volumes.size(); ++i)
                    updated |= facets_of(*t.volumes[i], kind).set(*selectors[i]);
                if (updated)
                    paint_changed(p, t.object_idx, kind);
                return json{{"facets_painted", matched.facets}, {"area_mm2", matched.area_mm2}};
            },
            ctx, timeout_of(args, std::chrono::minutes(1)));
        return r;
    };
    return t;
}

json kind_enum(bool with_all)
{
    json e = json::array();
    for (const auto& [name, kind] : kinds())
        e.push_back(name);
    if (with_all)
        e.push_back("all");
    return {{"enum", e}};
}

ToolDef clear_tool()
{
    ToolDef t;
    t.name        = "paint.clear";
    t.title       = "Clear painting";
    t.description = "Remove one kind of painting (or all) from an object's solid parts, or the listed ones, as the gizmos' "
                    "Erase all does, as one undo step. When there is nothing to clear nothing changes and no undo step is taken.";
    t.read_only    = false;
    t.destructive  = true;
    t.input_schema = {{"type", "object"},
                      {"required", {"target", "kind"}},
                      {"properties", {{"target", target_property()}, {"kind", kind_enum(true)}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const std::string which = args["kind"];
        ToolResult        r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&      p = plater();
                const Target      t = resolve(p, args["target"]);
                std::vector<Kind> clear;
                json              cleared = json::array();
                for (const auto& [name, kind] : kinds())
                    if (which == "all" || which == name)
                        for (ModelVolume* v : t.volumes)
                            if (!facets_of(*v, kind).empty()) {
                                clear.push_back(kind);
                                cleared.push_back(name);
                                break;
                            }
                if (clear.empty())
                    return json{{"cleared", cleared}};
                show_3d_view(p);
                AutomationScope scope(ctx, "paint.clear");
                close_gizmos(p);
                for (Kind kind : clear) {
                    for (ModelVolume* v : t.volumes)
                        if (!facets_of(*v, kind).empty())
                            facets_of(*v, kind).reset();
                    paint_changed(p, t.object_idx, kind);
                }
                return json{{"cleared", cleared}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef stats_tool()
{
    ToolDef t;
    t.name        = "paint.stats";
    t.title       = "Painting statistics";
    t.description = "Painted area per kind and state on an object's solid parts (or the listed ones): the number of "
                    "original-mesh facets carrying some of it and its area in mm² where the first instance is, in total "
                    "and per part. Color states are filament slots.";
    t.input_schema = {{"type", "object"},
                      {"required", {"target"}},
                      {"properties", {{"target", target_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                const Target t = resolve(p, args["target"]);
                using States   = std::vector<std::pair<std::string, EnforcerBlockerType>>;
                const States two  = {{"enforce", EnforcerBlockerType::ENFORCER}, {"block", EnforcerBlockerType::BLOCKER}};
                const States fuzz = {{"enable", EnforcerBlockerType::FUZZY_SKIN}};
                json         totals = json::object(), volumes = json::array();
                for (const auto& [name, kind] : kinds())
                    totals[name] = json::object();
                for (ModelVolume* v : t.volumes) {
                    const Transform3d world = world_of(*t.object, *v);
                    json              vol   = {{"volume_id", v->id().id}};
                    for (const auto& [name, kind] : kinds()) {
                        const TriangleSelector::TriangleSplittingData& data = facets_of(*v, kind).get_data();
                        States list = kind == Kind::FuzzySkin ? fuzz : two;
                        if (kind == Kind::Color) {
                            list.clear();
                            for (EnforcerBlockerType s : TriangleSelector::extract_used_facet_states(data))
                                if (s != EnforcerBlockerType::NONE)
                                    list.emplace_back(std::to_string(int(s)), s);
                        }
                        TriangleSelector selector(v->mesh());
                        selector.deserialize(data, false);
                        vol[name] = json::object();
                        for (const auto& [state_name, state] : list) {
                            const PaintArea a     = painted_area(selector, world, state);
                            vol[name][state_name] = area_json(a);
                            json& sum = totals[name][state_name];
                            if (sum.is_null())
                                sum = area_json(PaintArea());
                            sum["facets"]   = sum["facets"].get<size_t>() + a.facets;
                            sum["area_mm2"] = sum["area_mm2"].get<double>() + a.area_mm2;
                        }
                    }
                    volumes.push_back(std::move(vol));
                }
                totals["volumes"] = std::move(volumes);
                return totals;
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef lay_flat_tool()
{
    ToolDef t;
    t.name        = "model.lay_flat";
    t.title       = "Lay an object on a face";
    t.description = "Rotate an object so one face of its convex hull lies on the plate, with the Lay on face gizmo's "
                    "candidate faces and rotation, as one undo step. face: largest (default; the gizmo's largest face) or "
                    "lowest_cg (the face nearest to the centre of mass); or normal: the face whose outward normal points "
                    "most nearly along this world direction now. The other instances get the same rotation, as in the gizmo.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"object_id"}},
                      {"properties",
                       {{"object_id", id_property("object")},
                        {"face", {{"enum", {"largest", "lowest_cg"}}, {"default", "largest"}}},
                        {"normal", direction_property()},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        if (args.contains("face") && args.contains("normal"))
            throw ToolError("INVALID_ARGUMENT", "Pass face or normal, not both");
        Vec3d normal = Vec3d::Zero();
        if (args.contains("normal")) {
            normal = to_vec3(args["normal"]);
            if (normal.norm() < 1e-9)
                throw ToolError("INVALID_ARGUMENT", "The normal is a zero vector");
            normal.normalize();
        }
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&                      p      = plater();
                const size_t                      idx    = object_index(p.model(), args["object_id"]);
                ModelObject&                      o      = *p.model().objects[idx];
                const Transform3d                 inst   = o.instances.front()->get_matrix_no_offset();
                const std::vector<LayOnFacePlane> planes = lay_on_face_planes(o, inst);
                const int chosen = lay_flat_plane(planes, inst, args.value("face", std::string("largest")),
                                                  args.contains("normal") ? &normal : nullptr,
                                                  mesh_centroid(o.raw_indexed_triangle_set()));
                if (chosen < 0)
                    throw ToolError("PRECONDITION_FAILED", "The object has no face large enough to lay it on");
                const LayOnFacePlane& face = planes[size_t(chosen)];
                select_instance(p, idx, 0);
                GUI::GLCanvas3D& canvas = *p.canvas3D();
                AutomationScope  scope(ctx, "model.lay_flat");
                close_gizmos(p);
                // What GLGizmoFlatten::on_mouse does on a click on the face.
                canvas.get_selection().setup_cache();
                canvas.get_selection().flattening_rotate(face.normal);
                canvas.do_rotate("");
                const Geometry::Transformation& tr = o.instances.front()->get_transformation();
                return json{{"face", {{"normal_object", vec3(face.normal)}, {"area_mm2", face.area}}},
                            {"rotation_deg", vec3(tr.get_rotation() * (180. / PI))},
                            {"object", object_json(o)}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef cut_tool()
{
    ToolDef t;
    t.name        = "model.cut";
    t.title       = "Cut an object by a plane";
    t.description = "Cut an object in two by a plane, as the Cut gizmo's Perform cut does with its default options (no "
                    "connectors, parts kept as objects, the upper part placed on its cut face), as one undo step. plane: "
                    "{z} (horizontal at world height z) or {point, normal} in world coordinates, the normal towards the upper "
                    "part. keep: both (default), upper or lower. The plane is taken where the instance (default the first) "
                    "is. Returns the new objects. A plane that does not cross the object is refused.";
    t.read_only    = false;
    t.destructive  = true;
    t.idempotent   = false;
    const json point = direction_property();
    t.input_schema = {{"type", "object"},
                      {"required", {"object_id", "plane"}},
                      {"properties",
                       {{"object_id", id_property("object")},
                        {"instance_id", id_property("instance")},
                        {"plane",
                         {{"oneOf",
                           json::array({{{"type", "object"},
                                         {"required", {"z"}},
                                         {"properties", {{"z", {{"type", "number"}, {"minimum", -1e5}, {"maximum", 1e5}}}}},
                                         {"additionalProperties", false}},
                                        {{"type", "object"},
                                         {"required", {"point", "normal"}},
                                         {"properties", {{"point", point}, {"normal", point}}},
                                         {"additionalProperties", false}}})}}},
                        {"keep", {{"enum", {"both", "upper", "lower"}}, {"default", "both"}}},
                        {"connectors", {{"enum", {"none"}}, {"default", "none"}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const CutPlane    plane = parse_cut_plane(args["plane"]);
        const std::string keep  = args.value("keep", std::string("both"));
        ToolResult        r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p    = plater();
                size_t       idx  = 0;
                size_t       inst = 0;
                if (args.contains("instance_id")) {
                    const InstanceRef i = find_instance(p.model(), args["object_id"], args["instance_id"]);
                    idx                 = i.object_idx;
                    inst                = i.instance_idx;
                } else
                    idx = object_index(p.model(), args["object_id"]);
                ModelObject* mo = p.model().objects[idx];
                if (!plane_crosses(mo->raw_indexed_triangle_set(), mo->instances[inst]->get_matrix(), plane))
                    throw ToolError("INVALID_ARGUMENT", "The plane does not cut the object: all of it lies on one side");
                std::set<std::size_t> before;
                for (const ModelObject* o : p.model().objects)
                    before.insert(o->id().id);
                select_instance(p, idx, inst);
                AutomationScope scope(ctx, "model.cut");
                close_gizmos(p);
                // GLGizmoCut3D::perform_cut with the gizmo's default options and no connectors.
                // (enum_bitmask::operator|= does not compile, so the bits are or-ed by hand.)
                ModelObjectCutAttributes attributes = ModelObjectCutAttribute::PlaceOnCutUpper;
                if (keep != "lower")
                    attributes = attributes | ModelObjectCutAttribute::KeepUpper;
                if (keep != "upper")
                    attributes = attributes | ModelObjectCutAttribute::KeepLower;
                if (mo->cut_id.id().invalid())
                    attributes = attributes | ModelObjectCutAttribute::InvalidateCutInfo;
                if (GUI::wxGetApp().app_config->get_bool("keep_painting"))
                    attributes = attributes | ModelObjectCutAttribute::KeepPaint;
                GUI::update_object_cut_id(mo->cut_id, attributes, 0);
                Cut                    cut(mo, int(inst), cut_matrix(plane, mo->instances[inst]->get_offset()), attributes);
                const ModelObjectPtrs& new_objects = cut.perform_with_plane();
                const CutObjectBase    cut_id      = mo->cut_id;
                p.apply_cut_object_to_model(idx, new_objects);
                GUI::synchronize_model_after_cut(p.model(), cut_id);
                json objects = json::array();
                for (const ModelObject* o : p.model().objects)
                    if (before.count(o->id().id) == 0) {
                        const BoundingBoxf3 bb = o->instance_bounding_box(0);
                        objects.push_back({{"object_id", o->id().id},
                                           {"name", o->name},
                                           {"bbox", {{"min", vec3(bb.min)}, {"max", vec3(bb.max)}}}});
                    }
                return json{{"objects", objects}};
            },
            ctx, timeout_of(args, std::chrono::minutes(1)));
        return r;
    };
    return t;
}

} // namespace

void register_paint_tools(Registry& registry)
{
    const json enforce = {{"enum", {"enforce", "block", "clear"}}};
    registry.add(paint_tool("supports", "Paint supports", "Paint support enforcers or blockers (or clear them)", enforce, "state"));
    registry.add(paint_tool("seam", "Paint seams", "Paint seam enforcers or blockers (or clear them)", enforce, "state"));
    registry.add(paint_tool("color", "Paint filament colors",
                            "Paint a filament slot (1-based; 0 clears back to the part's own filament), as the color painting gizmo does",
                            {{"type", "integer"}, {"minimum", 0}, {"maximum", int(EnforcerBlockerType::ExtruderMax)}}, "slot"));
    registry.add(paint_tool("fuzzy_skin", "Paint fuzzy skin", "Paint fuzzy skin (or clear it)", {{"enum", {"enable", "clear"}}}, "state"));
    registry.add(clear_tool());
    registry.add(stats_tool());
    registry.add(lay_flat_tool());
    registry.add(cut_tool());
}

} // namespace Slic3r::AISlicer
