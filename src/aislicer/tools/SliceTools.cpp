// SPDX-License-Identifier: AGPL-3.0-only
// slice.* and export.gcode (docs/plan/03-tool-catalog.md, "Slicing" and "Output").
#include "Tools.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../EventHub.hpp"
#include "../PathPolicy.hpp"
#include "../Registry.hpp"
#include "../SliceCompare.hpp"

#include <libslic3r/GCode/GCodeProcessor.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Print.hpp>
#include <libslic3r/PrintBase.hpp>
#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/BackgroundSlicingProcess.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <slic3r/GUI/Event.hpp>
#include <slic3r/GUI/FilamentMapDialog.hpp>
#include <slic3r/GUI/GCodeViewer.hpp>
#include <slic3r/GUI/GLCanvas3D.hpp>
#include <slic3r/GUI/GLToolbar.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/MainFrame.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

json plate_property() { return {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000}, {"description", "0-based plate index; default: the current plate"}}; }

int use_plate(GUI::Plater& p, const json& args, CallContext& ctx, const std::string& tool)
{
    GUI::PartPlateList& plates = p.get_partplate_list();
    if (args.contains("plate") && args["plate"].is_number()) {
        const int index = args["plate"];
        if (index >= plates.get_plate_count())
            throw ToolError("NOT_FOUND", "There is no plate " + std::to_string(index) + "; this project has " +
                                             std::to_string(plates.get_plate_count()) + " plate(s), numbered from 0");
        if (index != plates.get_curr_plate_index()) {
            AutomationScope scope(ctx, tool);
            p.select_plate(index);
        }
    }
    return plates.get_curr_plate_index();
}

namespace {

json job_id_property() { return {{"type", "integer"}, {"minimum", 0}}; }

} // namespace

json slice_result(GUI::Plater& p, int index)
{
    GUI::PartPlate* plate = p.get_partplate_list().get_plate(index);
    if (plate == nullptr)
        throw ToolError("NOT_FOUND", "There is no plate " + std::to_string(index));
    if (!plate->is_slice_result_valid())
        throw ToolError("PRECONDITION_FAILED", "Plate " + std::to_string(index) + " is not sliced; call slice.start");

    json out = {{"plate", index}, {"printable", plate->is_slice_result_ready_for_print()}};
    json warnings = json::array();
    if (const GCodeProcessorResult* r = plate->get_slice_result()) {
        for (const auto& w : r->warnings)
            warnings.push_back({{"code", w.error_code}, {"message", w.msg}, {"level", w.level}});
        out["time_s"] = r->print_statistics.modes[0].time;
    }
    out["warnings"] = warnings;

    PrintBase*            base   = nullptr;
    GCodeProcessorResult* result = nullptr;
    int                   pi     = -1;
    plate->get_print(&base, &result, &pi);
    if (const Print* print = dynamic_cast<const Print*>(base)) {
        const PrintStatistics& s = print->print_statistics();
        json filament = json::array();
        for (const auto& [extruder, length_mm] : s.filament_stats)
            filament.push_back({{"slot", extruder + 1}, {"length_m", length_mm / 1000.}});
        out["filament"]       = filament;
        out["total_weight_g"] = s.total_weight;
        out["total_cost"]     = s.total_cost;
    }
    // Layers as the preview counts them; only known once the preview has loaded this plate.
    GUI::GCodeViewer& viewer = p.get_preview_canvas3D()->get_gcode_viewer();
    if (index == p.get_partplate_list().get_curr_plate_index() && viewer.has_data())
        out["layers"] = viewer.get_layers_zs().size();
    out["sliced"] = true;
    return out;
}

namespace {

// UI thread. slice.result of every plate; a plate that is not sliced is {plate, sliced: false}.
json all_results(GUI::Plater& p)
{
    json out = json::array();
    for (int i = 0; i < p.get_partplate_list().get_plate_count(); ++i)
        out.push_back(p.get_partplate_list().get_plate(i)->is_slice_result_valid() ? slice_result(p, i) :
                                                                                    json{{"plate", i}, {"sliced", false}});
    return out;
}

ToolDef start_tool()
{
    ToolDef t;
    t.name        = "slice.start";
    t.title       = "Start slicing";
    t.description = "Slice a plate, as the Slice button does, or every plate (plate: \"all\"), as Slice all does, and "
                    "return at once with a job id. Follow it with slice.wait or slice.status. An already sliced, "
                    "unchanged plate finishes immediately.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"properties", {{"plate", {{"oneOf", {plate_property(), {{"const", "all"}}}}}}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                if (p.model().objects.empty())
                    throw ToolError("PRECONDITION_FAILED", "Nothing to slice; import a model first");
                if (job_status(JobKind::Slice).running() || p.background_process().running())
                    throw ToolError("BUSY", "Slicing is already running", job_status(JobKind::Slice).to_json());
                const bool      all   = args.value("plate", json()) == "all";
                const int       index = all ? 0 : use_plate(p, args, ctx, "slice.start");
                AutomationScope scope(ctx);
                begin_job(JobKind::Slice, index, {}, all);
                // A throw below must not leave the job running, or every later call would be BUSY.
                Slic3r::ScopeGuard failed([] { if (std::uncaught_exceptions() > 0) end_job(JobKind::Slice, "error", "Slicing failed to start"); });
                // What the Slice button does (MainFrame.cpp, m_slice_btn): leave gizmos, update, offer the
                // filament grouping dialog where it applies, slice through the Plater's handler (extruder
                // tables, reslice()), show the Preview tab. The event is processed here, not posted, so
                // the outcome is known before returning.
                p.exit_gizmo();
                p.update(true, true);
                bool force_grouping = false;
#ifdef __linux__
                PresetBundle* bundle = GUI::wxGetApp().preset_bundle; // get_printer_extruder_count() is not const
                force_grouping = bundle != nullptr && bundle->is_bbl_vendor() && bundle->get_printer_extruder_count() == 2;
#endif
                if (!GUI::try_pop_up_before_slice(all, &p, p.get_partplate_list().get_curr_plate(), force_grouping)) {
                    end_job(JobKind::Slice, "cancelled", "The filament grouping dialog before slicing was not confirmed");
                    return job_status(JobKind::Slice).to_json();
                }
                GUI::SimpleEvent evt(all ? GUI::EVT_GLTOOLBAR_SLICE_ALL : GUI::EVT_GLTOOLBAR_SLICE_PLATE, &p);
                p.GetEventHandler()->ProcessEvent(evt);
                GUI::wxGetApp().mainframe->select_tab(size_t(GUI::MainFrame::tpPreview));
                // Slice all may have queued the next plate instead of starting a sliced first one (Plater::reslice).
                if (!p.background_process().running() && !(all && p.is_background_process_slicing())) {
                    // reslice() returned without starting: nothing to do, or the plate cannot be sliced.
                    if (p.get_partplate_list().get_curr_plate()->is_slice_result_valid())
                        end_job(JobKind::Slice, "finished");
                    else {
                        const std::string why = p.background_process().validate().string;
                        end_job(JobKind::Slice, "error", why.empty() ? "Slicing did not start; see the diagnostics" : why);
                    }
                }
                return job_status(JobKind::Slice).to_json();
            },
            ctx);
        return r;
    };
    return t;
}

ToolDef status_tool()
{
    ToolDef t;
    t.name         = "slice.status";
    t.title        = "Slicing status";
    t.description  = "State (running, finished, cancelled, error), progress and status text of the latest slicing job.";
    t.input_schema = {{"type", "object"}, {"properties", {{"job_id", job_id_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext&) {
        const JobStatus s = job_status(JobKind::Slice);
        if (args.contains("job_id") && args["job_id"].get<std::uint64_t>() != s.job_id)
            throw ToolError("NOT_FOUND", "No such slicing job; the latest is " + std::to_string(s.job_id));
        ToolResult r;
        r.content = s.to_json();
        return r;
    };
    return t;
}

ToolDef wait_tool()
{
    ToolDef t;
    t.name         = "slice.wait";
    t.title        = "Wait for slicing";
    t.description  = "Wait until the slicing job ends and return its final status, with the slice.result payload when it "
                     "finished (result), or for a slice of all plates every plate's (results; an empty plate shows sliced: false).";
    t.input_schema = {{"type", "object"},
                      {"properties", {{"job_id", job_id_property()}, {"timeout_ms", {{"type", "integer"}, {"minimum", 1000}, {"maximum", 3600000}, {"default", 600000}}}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const JobStatus s = wait_job(JobKind::Slice, args.value("job_id", std::uint64_t(0)), timeout_of(args, std::chrono::minutes(10)), ctx);
        ToolResult r;
        r.content = s.to_json();
        if (s.state == "finished" && !s.all)
            r.content["result"] = run_on_ui([&] { return slice_result(plater(), s.plate); }, ctx);
        else if (s.all && s.state != "cancelled")
            r.content["results"] = run_on_ui([] { return all_results(plater()); }, ctx);
        return r;
    };
    return t;
}

ToolDef cancel_tool()
{
    ToolDef t;
    t.name         = "slice.cancel";
    t.title        = "Cancel slicing";
    t.description  = "Stop the running slicing job, as the Cancel button of the slicing progress does, and return its final "
                     "status once it has stopped.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"}, {"properties", {{"job_id", job_id_property()}, {"timeout_ms", timeout_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext& ctx) {
        const JobStatus s = job_status(JobKind::Slice);
        if (args.contains("job_id") && args["job_id"].get<std::uint64_t>() != s.job_id)
            throw ToolError("NOT_FOUND", "No such slicing job; the latest is " + std::to_string(s.job_id));
        const auto deadline = std::chrono::steady_clock::now() + timeout_of(args, std::chrono::seconds(10));
        // A slice of all plates is idle for a moment between plates, while the next one is queued, so
        // the stop is repeated until the job has ended.
        for (;;) {
            run_on_ui(
                [] {
                    // The progress notification's Cancel (Plater::priv::init_notification_manager).
                    BackgroundSlicingProcess& bg = plater().background_process();
                    if (!bg.idle())
                        bg.stop();
                    return json();
                },
                ctx);
            if (s.job_id == 0) { // no agent job: a slice the user started was stopped
                ToolResult r;
                r.content = s.to_json();
                return r;
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            try {
                ToolResult r;
                r.content = wait_job(JobKind::Slice, s.job_id, std::min(left, std::chrono::milliseconds(500)), ctx).to_json();
                return r;
            } catch (const ToolError& e) {
                if (e.code() != "TIMEOUT" || left <= std::chrono::milliseconds(500))
                    throw;
            }
        }
    };
    return t;
}

ToolDef result_tool()
{
    ToolDef t;
    t.name         = "slice.result";
    t.title        = "Slicing result";
    t.description  = "Printability, warnings, print time, filament use and layer count of a sliced plate.";
    t.input_schema = {{"type", "object"}, {"properties", {{"plate", plate_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                return slice_result(p, args.contains("plate") ? args["plate"].get<int>() : p.get_partplate_list().get_curr_plate_index());
            },
            ctx);
        return r;
    };
    return t;
}

ToolDef compare_tool()
{
    ToolDef t;
    t.name        = "slice.compare";
    t.title       = "Compare two slices";
    t.description = "Compare two exported G-code files (export.gcode writes them): print time, layers and filament use with "
                    "the differences b - a, and the settings that differ between them, from the settings each file records. "
                    "keys names the settings to compare; by default those that change time, material use and strength.";
    const json key = {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}};
    t.input_schema = {{"type", "object"},
                      {"required", {"a", "b"}},
                      {"properties",
                       {{"a", path_property()},
                        {"b", path_property()},
                        {"keys", {{"type", "array"}, {"items", key}, {"minItems", 1}, {"maxItems", 200}}}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext&) {
        const PathPolicy policy = default_path_policy(data_dir());
        SliceSummary     summaries[2];
        json             paths = json::array();
        for (int i = 0; i < 2; ++i) {
            const boost::filesystem::path path = check_read_path(policy, args[i == 0 ? "a" : "b"]);
            if (!boost::iends_with(path.string(), ".gcode"))
                throw ToolError("INVALID_ARGUMENT", "slice.compare reads .gcode files; export them with export.gcode");
            summaries[i] = read_gcode_summary(path);
            paths.push_back(path.string());
        }
        const std::vector<std::string> keys = args.contains("keys") ? args["keys"].get<std::vector<std::string>>() : default_compare_keys();
        ToolResult r;
        r.content         = compare_slice_summaries(summaries[0], summaries[1], keys);
        r.content["a"]["path"] = paths[0];
        r.content["b"]["path"] = paths[1];
        return r;
    };
    return t;
}

ToolDef export_tool()
{
    ToolDef t;
    t.name        = "export.gcode";
    t.title       = "Export G-code";
    t.description = "Write a sliced plate's G-code to a file, as Export G-code does, and wait until it is written. "
                    "The path is absolute or starts with ~/, in the home folder outside hidden folders; missing folders "
                    "are created. An existing file is replaced only with overwrite: true.";
    t.read_only    = false;
    t.destructive  = true; // may replace a file
    t.input_schema = {{"type", "object"},
                      {"required", {"path"}},
                      {"properties",
                       {{"path", path_property()},
                        {"plate", plate_property()},
                        {"overwrite", {{"type", "boolean"}, {"default", false}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const boost::filesystem::path path = check_write_path(default_path_policy(data_dir()), args["path"], args.value("overwrite", false));
        const std::chrono::milliseconds timeout = timeout_of(args, std::chrono::minutes(2));
        const json started = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                if (job_status(JobKind::Export).running() || p.is_export_gcode_scheduled())
                    throw ToolError("BUSY", "Another G-code export is running");
                if (job_status(JobKind::Slice).running() || p.background_process().running())
                    throw ToolError("BUSY", "Slicing is running; wait for it with slice.wait");
                const int index = use_plate(p, args, ctx, "export.gcode");
                if (!p.get_partplate_list().get_curr_plate()->is_slice_result_valid())
                    throw ToolError("PRECONDITION_FAILED", "Plate " + std::to_string(index) + " is not sliced; call slice.start first");
                AutomationScope scope(ctx);
                const std::uint64_t id = begin_job(JobKind::Export, index, path.string());
                Slic3r::ScopeGuard  failed([] { if (std::uncaught_exceptions() > 0) end_job(JobKind::Export, "error", "The export failed to start"); });
                p.export_gcode_to(path);
                // export_gcode returns silently when it cannot export (invalid state, another export).
                if (!p.is_export_gcode_scheduled())
                    end_job(JobKind::Export, "error", "AISlicer did not start the export; see the diagnostics");
                return json{{"job_id", id}};
            },
            ctx);
        const JobStatus s = wait_job(JobKind::Export, started["job_id"], timeout, ctx);
        if (s.state != "finished")
            throw ToolError(s.state == "cancelled" ? "CANCELLED" : "INTERNAL", s.error.empty() ? "The export failed" : s.error, s.to_json());
        boost::system::error_code ec;
        const auto bytes = boost::filesystem::file_size(path, ec);
        if (ec)
            throw ToolError("INTERNAL", "The export reported success but " + path.string() + " is missing", s.to_json());
        ToolResult r;
        r.content = {{"path", path.string()}, {"bytes", bytes}, {"plate", s.plate}};
        if (!s.diagnostics.empty())
            r.content["diagnostics"] = s.diagnostics;
        return r;
    };
    return t;
}

} // namespace

void register_slice_tools(Registry& registry)
{
    registry.add(start_tool());
    registry.add(status_tool());
    registry.add(wait_tool());
    registry.add(cancel_tool());
    registry.add(result_tool());
    registry.add(compare_tool());
    registry.add(export_tool());
}

} // namespace Slic3r::AISlicer
