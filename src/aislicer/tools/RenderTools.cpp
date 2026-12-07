// SPDX-License-Identifier: AGPL-3.0-only
// render.model and render.preview (docs/plan/03-tool-catalog.md, "Rendering";
// docs/plan/spikes/preview-capture.md). Both draw a canvas offscreen with a camera preset and
// restore the camera, the visible tab and the preview's layer range and view type afterwards.
#include "ModelAccess.hpp"
#include "Tools.hpp"

#include "../Dispatcher.hpp"
#include "../Registry.hpp"

#include <cmath>
#include <cstddef>
#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <slic3r/GUI/3DScene.hpp>
#include <libslic3r/GCode/ThumbnailData.hpp>
#include <libslic3r/GCode/Thumbnails.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libvgcode/include/Types.hpp>
#include <slic3r/GUI/Camera.hpp>
#include <slic3r/GUI/GCodeViewer.hpp>
#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/GLCanvas3D.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/GUI_ObjectList.hpp>
#include <slic3r/GUI/Gizmos/GLGizmosManager.hpp>
#include <slic3r/GUI/MainFrame.hpp>
#include <slic3r/GUI/Selection.hpp>
#include <slic3r/GUI/Notebook.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <boost/beast/core/detail/base64.hpp>
#include <wx/string.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

const json CAMERAS = json::array({"iso", "top", "bottom", "front", "rear", "left", "right"});

const std::map<std::string, libvgcode::EViewType>& view_types()
{
    static const std::map<std::string, libvgcode::EViewType> m = {
        {"summary", libvgcode::EViewType::Summary},
        {"feature_type", libvgcode::EViewType::FeatureType},
        {"color_print", libvgcode::EViewType::ColorPrint},
        {"speed", libvgcode::EViewType::Speed},
        {"height", libvgcode::EViewType::Height},
        {"width", libvgcode::EViewType::Width},
        {"volumetric_flow", libvgcode::EViewType::VolumetricFlowRate},
        {"layer_time", libvgcode::EViewType::LayerTimeLinear},
        {"fan_speed", libvgcode::EViewType::FanSpeed},
        {"temperature", libvgcode::EViewType::Temperature},
        {"tool", libvgcode::EViewType::Tool}};
    return m;
}

json size_properties()
{
    return {{"width", {{"type", "integer"}, {"minimum", 64}, {"maximum", 2048}, {"default", 1024}}},
            {"height", {{"type", "integer"}, {"minimum", 64}, {"maximum", 2048}, {"default", 768}}}};
}

Image encode_png(std::vector<unsigned char>& rgba, unsigned w, unsigned h)
{
    for (size_t i = 3; i < rgba.size(); i += 4)
        rgba[i] = 255; // the scene's clear alpha is not meant to be seen through
    ThumbnailData data;
    data.set(w, h);
    data.pixels = std::move(rgba);
    const auto png = GCodeThumbnails::compress_thumbnail(data, GCodeThumbnailsFormat::PNG);
    if (png == nullptr || png->data == nullptr || png->size == 0)
        throw ToolError("INTERNAL", "PNG encoding failed");
    std::string b64(boost::beast::detail::base64::encoded_size(png->size), '\0');
    b64.resize(boost::beast::detail::base64::encode(b64.data(), png->data, png->size));
    return {"image/png", std::move(b64)};
}

bool canvas_shown(GUI::Plater& p, bool preview) { return preview ? p.is_preview_shown() : p.is_view3D_shown(); }

// Selects a tab as a click would, keeping the tab bar and the canvas in step. The Prepare and
// Preview tabs post the canvas switch to the Plater, so drawing happens in a later UI call.
void select_tab(int page) { GUI::wxGetApp().mainframe->select_tab(size_t(page)); } // ElegooSlicer selects tabs by index

// The `camera` input: a preset name, or a free camera at `eye` looking at `target` (mm, world).
json camera_property()
{
    const json point = {{"type", "array"}, {"items", {{"type", "number"}, {"minimum", -100000}, {"maximum", 100000}}}, {"minItems", 3}, {"maxItems", 3}};
    return {{"oneOf",
             json::array({{{"enum", CAMERAS}},
                          {{"type", "object"},
                           {"required", {"eye", "target"}},
                           {"properties", {{"eye", point}, {"target", point}}},
                           {"additionalProperties", false}}})},
            {"default", "iso"}};
}

Vec3d to_vec3(const json& a) { return {a[0].get<double>(), a[1].get<double>(), a[2].get<double>()}; }

// RPC thread: INVALID_ARGUMENT for a free camera whose eye is its target.
void check_camera(const json& camera)
{
    if (camera.is_object() && (to_vec3(camera["eye"]) - to_vec3(camera["target"])).norm() < 1e-3)
        throw ToolError("INVALID_ARGUMENT", "The camera's eye and target are the same point");
}

// Points the camera as `camera` says; the zoom frames `box` from that direction.
void aim(GUI::Camera& camera, const json& spec, const BoundingBoxf3& box)
{
    if (spec.is_string()) {
        camera.select_view(spec.get<std::string>());
        if (box.defined)
            camera.zoom_to_box(box);
        return;
    }
    const Vec3d eye = to_vec3(spec["eye"]), target = to_vec3(spec["target"]);
    // Looking straight up or down, Z cannot be the up direction.
    const Vec3d up = std::abs((eye - target).normalized().z()) > 0.999 ? Vec3d::UnitY() : Vec3d::UnitZ();
    camera.look_at(eye, target, up);
    if (box.defined) {
        camera.zoom_to_box(box); // also moves the target to the box centre, so aim again
        camera.look_at(eye, target, up);
    }
}

// Draws `canvas` framed on `box` from `camera_spec`, then puts the user's camera back.
Image capture(GUI::Plater& p, GUI::GLCanvas3D& canvas, const json& camera_spec, const BoundingBoxf3& box, unsigned w, unsigned h)
{
    GUI::Camera&      camera = p.get_camera();
    const GUI::Camera saved  = camera;
    camera.set_viewport(0, 0, w, h);
    aim(camera, camera_spec, box);
    std::vector<unsigned char> rgba;
    const bool                 ok = canvas.render_offscreen(w, h, rgba);
    camera                        = saved;
    canvas.set_as_dirty();
    canvas.request_extra_frame();
    if (!ok)
        throw ToolError("PRECONDITION_FAILED", "The 3D view could not be drawn (no OpenGL context yet?)");
    return encode_png(rgba, w, h);
}

// Runs `draw` on the UI thread with the needed canvas shown (a hidden canvas has no GL surface),
// then returns to the tab the user had.
ToolResult render_with(bool preview, CallContext& ctx, const std::function<ToolResult(GUI::Plater&)>& draw)
{
    int user_tab = -1; // the person's tab before the switch; -1: no switch
    json     content;
    Image    image;
    // The tab switch reaches the canvas through posted events, and a switch posted by an earlier call
    // (the previous render returning to the user's tab) may still be on its way, so each try asks for
    // the tab in one UI call and draws in the next one if the canvas is shown by then.
    for (int attempt = 0;; ++attempt) {
        run_on_ui(
            [&] {
                // Showing the Preview tab slices an unsliced plate (Plater::priv::set_current_panel).
                if (preview && !plater().get_partplate_list().get_curr_plate()->is_slice_result_valid())
                    throw ToolError("PRECONDITION_FAILED", "The plate is not sliced; call slice.start first");
                if (!canvas_shown(plater(), preview)) {
                    if (user_tab < 0)
                        user_tab = GUI::wxGetApp().mainframe->m_tabpanel->GetSelection();
                    select_tab(preview ? GUI::MainFrame::tpPreview : GUI::MainFrame::tp3DEditor);
                }
                return json();
            },
            ctx);
        const bool drawn = run_on_ui(
                               [&] {
                                   GUI::Plater& p = plater();
                                   if (!canvas_shown(p, preview))
                                       return json(false);
                                   Slic3r::ScopeGuard restore([&] {
                                       if (user_tab >= 0)
                                           select_tab(user_tab);
                                   });
                                   ToolResult r = draw(p);
                                   content      = std::move(r.content);
                                   image        = std::move(r.images.front());
                                   return json(true);
                               },
                               ctx)
                               .get<bool>();
        if (drawn)
            break;
        if (attempt == 40) {
            run_on_ui([&] { if (user_tab >= 0) select_tab(user_tab); return json(); }, ctx);
            throw ToolError("PRECONDITION_FAILED", std::string("AISlicer did not switch to the ") + (preview ? "Preview" : "Prepare") + " tab");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ToolResult r;
    r.content = std::move(content);
    r.images.push_back(std::move(image));
    return r;
}

ToolDef model_tool()
{
    ToolDef t;
    t.name        = "render.model";
    t.title       = "Render the plate";
    t.description = "PNG picture of the current plate's objects and bed in the 3D view, from a camera preset or a free "
                    "camera ({eye, target} in mm), framed on the objects. highlight.object_ids draws those objects as "
                    "selected and the others as not. The user's view and selection are left as they were.";
    json props      = size_properties();
    props["camera"] = camera_property();
    props["highlight"] = {{"type", "object"},
                          {"required", {"object_ids"}},
                          {"properties", {{"object_ids", ids_property("object")}}},
                          {"additionalProperties", false}};
    t.input_schema  = {{"type", "object"}, {"properties", props}, {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const unsigned w      = args.value("width", 1024);
        const unsigned h      = args.value("height", 768);
        const json     camera = args.value("camera", json("iso"));
        check_camera(camera);
        return render_with(false, ctx, [&](GUI::Plater& p) {
            GUI::GLCanvas3D& canvas = *p.get_view3D_canvas3D();
            BoundingBoxf3    box    = canvas.volumes_bounding_box(true);
            if (!box.defined)
                box = p.get_partplate_list().get_curr_plate()->get_bounding_box();
            // The highlight is the selection look, set on the drawn volumes only for this picture.
            std::vector<std::pair<GLVolume*, bool>> saved;
            Slic3r::ScopeGuard                      unmark([&] {
                for (const auto& [volume, selected] : saved)
                    volume->selected = selected;
            });
            if (args.contains("highlight")) {
                const std::vector<size_t> idxs = object_indices(p.model(), args["highlight"]["object_ids"]);
                for (GLVolume* v : canvas.get_volumes().volumes) {
                    saved.emplace_back(v, bool(v->selected));
                    v->selected = std::find(idxs.begin(), idxs.end(), size_t(v->object_idx())) != idxs.end();
                }
            }
            ToolResult r;
            r.images.push_back(capture(p, canvas, camera, box, w, h));
            r.content = {{"camera", camera}, {"width", w}, {"height", h}};
            if (args.contains("highlight"))
                r.content["highlight"] = args["highlight"];
            return r;
        });
    };
    return t;
}

ToolDef paint_tool()
{
    static const std::map<std::string, GUI::GLGizmosManager::EType> gizmos = {{"supports", GUI::GLGizmosManager::FdmSupports},
                                                                             {"seam", GUI::GLGizmosManager::Seam},
                                                                             {"color", GUI::GLGizmosManager::MmSegmentation},
                                                                             {"fuzzy_skin", GUI::GLGizmosManager::FuzzySkin}};
    ToolDef t;
    t.name        = "render.paint";
    t.title       = "Render an object's painting";
    t.description = "PNG picture of one object with one kind of painting drawn as its painting gizmo draws it (supports "
                    "and seams: enforcers and blockers in the gizmo's colours; color: each filament's colour; fuzzy skin: "
                    "the painted area), framed on the object, from a camera preset or a free camera. The gizmo is opened "
                    "only for the picture: an open gizmo is closed, and the selection, camera, visible tab and undo history "
                    "are left as they were.";
    json props         = size_properties();
    props["camera"]    = camera_property();
    props["object_id"] = id_property("object");
    props["kind"]      = {{"enum", {"supports", "seam", "color", "fuzzy_skin"}}};
    t.input_schema     = {{"type", "object"}, {"required", {"object_id", "kind"}}, {"properties", props}, {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const unsigned    w      = args.value("width", 1024);
        const unsigned    h      = args.value("height", 768);
        const json        camera = args.value("camera", json("iso"));
        const std::string kind   = args["kind"];
        check_camera(camera);
        return render_with(false, ctx, [&](GUI::Plater& p) {
            const size_t idx = object_index(p.model(), args["object_id"]);
            if (kind == "color" && GUI::wxGetApp().filaments_cnt() < 2)
                throw ToolError("PRECONDITION_FAILED", "Color painting needs at least two filaments; add one with filaments.set_count");
            GUI::GLCanvas3D&                canvas = *p.get_view3D_canvas3D();
            GUI::GLGizmosManager&           gm     = canvas.get_gizmos_manager();
            GUI::Selection&                 sel    = canvas.get_selection();
            const GUI::Selection::EMode     mode   = sel.get_mode();
            const std::vector<unsigned int> saved(sel.get_volume_idxs().begin(), sel.get_volume_idxs().end());
            // Opening and closing a painting gizmo takes undo snapshots; this picture takes none.
            GUI::Plater::SuppressSnapshots quiet(&p);
            gm.reset_all_states();
            sel.clear();
            sel.add_instance(unsigned(idx), 0, true);
            Slic3r::ScopeGuard restore([&] {
                gm.reset_all_states();
                sel.clear();
                if (!saved.empty())
                    sel.add_volumes(mode, saved, true);
                GUI::wxGetApp().obj_list()->update_selections();
                canvas.set_as_dirty();
            });
            // An open painting gizmo draws the painting inside the scene (GLCanvas3D::_render_objects).
            const GUI::GLGizmosManager::EType type = gizmos.at(kind);
            if (!gm.open_gizmo(type) || gm.get_current_type() != type)
                throw ToolError("PRECONDITION_FAILED", "The " + kind + " painting gizmo could not be opened for this object");
            ToolResult r;
            r.images.push_back(capture(p, canvas, camera, p.model().objects[idx]->instance_bounding_box(0), w, h));
            r.content = {{"object_id", args["object_id"]}, {"kind", kind}, {"camera", camera}, {"width", w}, {"height", h}};
            return r;
        });
    };
    return t;
}

// Layer indexes (0-based, inclusive) for the `layers` argument.
std::array<unsigned, 2> layer_range(const GUI::GCodeViewer& viewer, const json& args)
{
    const unsigned count = unsigned(viewer.get_layers_zs().size());
    if (!args.contains("layers"))
        return {0, count - 1};
    const json& l = args["layers"];
    if (l.contains("from")) {
        const unsigned from = l["from"], to = l["to"];
        if (from > to || from > count)
            throw ToolError("INVALID_ARGUMENT", "Layers " + std::to_string(from) + " to " + std::to_string(to) +
                                                    " do not exist; the plate has layers 1 to " + std::to_string(count));
        return {from - 1, std::min(to, count) - 1};
    }
    const double             z0 = l["z_from_mm"], z1 = l["z_to_mm"];
    const std::vector<double> zs = viewer.get_layers_zs();
    const auto first = std::lower_bound(zs.begin(), zs.end(), z0 - 1e-4);
    const auto last  = std::upper_bound(zs.begin(), zs.end(), z1 + 1e-4);
    if (first >= last)
        throw ToolError("INVALID_ARGUMENT", "No layer lies between those heights");
    return {unsigned(first - zs.begin()), unsigned(last - zs.begin()) - 1};
}

ToolDef preview_tool()
{
    ToolDef t;
    t.name        = "render.preview";
    t.title       = "Render the sliced preview";
    t.description = "PNG picture of the sliced toolpaths of the current plate, optionally only some layers (1-based, "
                    "inclusive) or heights, coloured by a view type, from a camera preset. The user's view is left as it was.";
    json props          = size_properties();
    props["camera"]     = camera_property();
    props["view_type"]  = {{"enum", json::array()}, {"default", "feature_type"}};
    for (const auto& [name, type] : view_types())
        props["view_type"]["enum"].push_back(name);
    props["layers"] = {{"oneOf",
                        json::array({{{"type", "object"},
                                      {"required", {"from", "to"}},
                                      {"properties", {{"from", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000000}}}, {"to", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000000}}}}},
                                      {"additionalProperties", false}},
                                     {{"type", "object"},
                                      {"required", {"z_from_mm", "z_to_mm"}},
                                      {"properties", {{"z_from_mm", {{"type", "number"}}}, {"z_to_mm", {{"type", "number"}}}}},
                                      {"additionalProperties", false}}})}};
    t.input_schema = {{"type", "object"}, {"properties", props}, {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const unsigned    w      = args.value("width", 1024);
        const unsigned    h      = args.value("height", 768);
        const json        camera = args.value("camera", json("iso"));
        const std::string view   = args.value("view_type", std::string("feature_type"));
        check_camera(camera);
        return render_with(true, ctx, [&](GUI::Plater& p) {
            GUI::GLCanvas3D& canvas = *p.get_preview_canvas3D();
            GUI::GCodeViewer& viewer = canvas.get_gcode_viewer();
            if (!viewer.has_data() || viewer.get_layers_zs().size() == 0)
                throw ToolError("PRECONDITION_FAILED", "The preview has no toolpaths; slice the plate first");
            const std::array<unsigned, 2> range     = layer_range(viewer, args);
            const std::array<size_t, 2>   old_range = viewer.get_layers_z_range();
            const libvgcode::EViewType    old_view  = viewer.get_view_type();
            viewer.set_view_type(view_types().at(view));
            viewer.set_layers_z_range(range);
            ToolResult r;
            try {
                r.images.push_back(capture(p, canvas, camera, viewer.get_paths_bounding_box(), w, h));
            } catch (...) {
                viewer.set_view_type(old_view);
                viewer.set_layers_z_range({unsigned(old_range[0]), unsigned(old_range[1])});
                throw;
            }
            viewer.set_view_type(old_view);
            viewer.set_layers_z_range({unsigned(old_range[0]), unsigned(old_range[1])});
            const std::vector<double> zs = viewer.get_layers_zs();
            r.content = {{"camera", camera},
                         {"view_type", view},
                         {"layers", {{"from", range[0] + 1}, {"to", range[1] + 1}, {"count", zs.size()}}},
                         {"width", w},
                         {"height", h}};
            if (range[1] < zs.size()) {
                r.content["layers"]["z_from_mm"] = zs[range[0]];
                r.content["layers"]["z_to_mm"]   = zs[range[1]];
            }
            return r;
        });
    };
    return t;
}

} // namespace

void register_render_tools(Registry& registry)
{
    registry.add(model_tool());
    registry.add(paint_tool());
    registry.add(preview_tool());
}

} // namespace Slic3r::AISlicer
