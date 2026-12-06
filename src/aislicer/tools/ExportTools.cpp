// SPDX-License-Identifier: AGPL-3.0-only
// export.3mf, export.sliced_3mf and export.toolpaths_obj (docs/plan/03-tool-catalog.md, "Output").
// export.gcode is in SliceTools.cpp, next to the slicing job it waits like.
#include "Tools.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../EventHub.hpp"
#include "../PathPolicy.hpp"
#include "../Registry.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/BackgroundSlicingProcess.hpp>
#include <slic3r/GUI/GLCanvas3D.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <string>

namespace Slic3r::AISlicer {

namespace {

json overwrite_property() { return {{"type", "boolean"}, {"default", false}}; }

// RPC thread: the checked target, which must end in `extension`.
boost::filesystem::path target(const json& args, const char* extension)
{
    const std::string path = args["path"];
    if (!boost::algorithm::iends_with(path, extension))
        throw ToolError("INVALID_ARGUMENT", std::string("The file name must end in ") + extension);
    return check_write_path(default_path_policy(data_dir()), path, args.value("overwrite", false));
}

// UI thread: {path, bytes} of a file the export just wrote.
// Upstream Orca's Plater::export_3mf_copy, which ElegooSlicer lacks, on the public export_3mf(): the
// project save's layout plus Silence, so the project's file name and dirty state stay. With no design
// info, export_3mf() writes the signed-in account's user id as the designer; an empty one keeps it out.
bool export_3mf_copy(GUI::Plater& p, const boost::filesystem::path& path)
{
    Model&                                 model       = p.model();
    const std::shared_ptr<ModelDesignInfo> design_info = model.design_info;
    if (design_info == nullptr)
        model.design_info = std::make_shared<ModelDesignInfo>();
    Slic3r::ScopeGuard restore([&model, design_info]() { model.design_info = design_info; });
    return p.export_3mf(path, SaveStrategy::SplitModel | SaveStrategy::ShareMesh | SaveStrategy::Silence) == 0;
}

json written(const boost::filesystem::path& path)
{
    boost::system::error_code ec;
    const auto                bytes = boost::filesystem::file_size(path, ec);
    if (ec)
        throw ToolError("INTERNAL", "The export did not write " + path.string() + "; see the diagnostics");
    return {{"path", path.string()}, {"bytes", bytes}};
}

void refuse_while_slicing(GUI::Plater& p)
{
    if (job_status(JobKind::Slice).running() || job_status(JobKind::Export).running() || p.background_process().running())
        throw ToolError("BUSY", "Slicing or an export is running; wait for it first");
}

ToolDef project_3mf_tool()
{
    ToolDef t;
    t.name        = "export.3mf";
    t.title       = "Export project as 3MF";
    t.description = "Write a copy of the project, every plate with its objects and settings, to a .3mf file. The project's "
                    "own file name and unsaved state stay as they are (project.save saves the project itself). An existing "
                    "file is replaced only with overwrite: true.";
    t.read_only    = false;
    t.destructive  = true; // may replace a file
    t.input_schema = {{"type", "object"},
                      {"required", {"path"}},
                      {"properties", {{"path", path_property()}, {"overwrite", overwrite_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const boost::filesystem::path path = target(args, ".3mf");
        ToolResult                    r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                if (p.model().objects.empty())
                    throw ToolError("PRECONDITION_FAILED", "The project has no objects");
                AutomationScope scope(ctx);
                if (!export_3mf_copy(p, path))
                    throw ToolError("INTERNAL", "Writing " + path.string() + " failed; see the diagnostics");
                return written(path);
            },
            ctx, timeout_of(args, std::chrono::minutes(2)));
        return r;
    };
    return t;
}

ToolDef sliced_3mf_tool()
{
    ToolDef t;
    t.name        = "export.sliced_3mf";
    t.title       = "Export sliced file";
    t.description = "Write a sliced plate, or every plate (plate: \"all\"), as a .gcode.3mf file with its G-code, as Export "
                    "plate sliced file and Export all sliced file do. The plates must be sliced. An existing file is "
                    "replaced only with overwrite: true.";
    t.read_only    = false;
    t.destructive  = true;
    t.input_schema = {{"type", "object"},
                      {"required", {"path"}},
                      {"properties",
                       {{"path", path_property()},
                        {"plate", {{"oneOf", {plate_property(), {{"const", "all"}}}}}},
                        {"overwrite", overwrite_property()},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const boost::filesystem::path path = target(args, ".3mf");
        ToolResult                    r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                refuse_while_slicing(p);
                const bool all   = args.value("plate", json()) == "all";
                const int  index = use_plate(p, args, ctx, "export.sliced_3mf");
                // The conditions under which the GUI enables these two exports (MainFrame::get_enable_print_status).
                if (all ? !p.get_partplate_list().is_all_slice_result_ready_for_export() :
                          !p.get_partplate_list().get_curr_plate()->is_slice_result_ready_for_export())
                    throw ToolError("PRECONDITION_FAILED", all ? "Not every plate with objects is sliced; call slice.start with plate: \"all\"" :
                                                                 "Plate " + std::to_string(index) + " is not sliced; call slice.start first");
                AutomationScope scope(ctx);
                if (p.export_gcode_3mf_to(path, all) < 0)
                    throw ToolError("INTERNAL", "Writing " + path.string() + " failed; see the diagnostics");
                json out = written(path);
                if (all)
                    out["plate"] = "all";
                else
                    out["plate"] = index;
                return out;
            },
            ctx, timeout_of(args, std::chrono::minutes(5)));
        return r;
    };
    return t;
}

ToolDef toolpaths_tool()
{
    ToolDef t;
    t.name        = "export.toolpaths_obj";
    t.title       = "Export toolpaths as OBJ";
    t.description = "Write the toolpaths the preview shows for the current plate as an .obj file with its .mtl, as Export "
                    "toolpaths as OBJ does. The plate must be sliced and loaded in the preview (slice.start does that). "
                    "An existing file is replaced only with overwrite: true.";
    t.read_only    = false;
    t.destructive  = true;
    t.input_schema = {{"type", "object"},
                      {"required", {"path"}},
                      {"properties", {{"path", path_property()}, {"overwrite", overwrite_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const boost::filesystem::path path = target(args, ".obj");
        // The exporter writes the materials next to the file (GCodeViewer.cpp, ToolpathsObjExporter).
        check_write_path(default_path_policy(data_dir()), boost::filesystem::path(path).replace_extension(".mtl").string(),
                         args.value("overwrite", false));
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                refuse_while_slicing(p);
                // Plater::export_toolpaths_to_obj's own conditions, plus toolpaths to write.
                if (p.printer_technology() != ptFFF || !p.is_preview_loaded() || !p.has_toolpaths_to_export())
                    throw ToolError("PRECONDITION_FAILED", "The preview shows no toolpaths; slice the plate with slice.start first");
                AutomationScope scope(ctx);
                p.get_preview_canvas3D()->export_toolpaths_to_obj(path.string().c_str());
                return written(path);
            },
            ctx, timeout_of(args, std::chrono::minutes(2)));
        return r;
    };
    return t;
}

} // namespace

void register_export_tools(Registry& registry)
{
    registry.add(project_3mf_tool());
    registry.add(sliced_3mf_tool());
    registry.add(toolpaths_tool());
}

} // namespace Slic3r::AISlicer
