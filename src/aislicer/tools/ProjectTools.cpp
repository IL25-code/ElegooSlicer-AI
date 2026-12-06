// SPDX-License-Identifier: AGPL-3.0-only
// project.* tools (docs/plan/03-tool-catalog.md, "Project" and "Session and meta").
#include "Tools.hpp"

#include "ModelAccess.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../PathPolicy.hpp"
#include "../Registry.hpp"
#include "../SettingsSchema.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/Format/bbs_3mf.hpp> // LoadStrategy, SaveStrategy
#include <libslic3r/Format/bbs_3mf.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Semver.hpp>
#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/GUI.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/I18N.hpp>
#include <slic3r/GUI/Jobs/Worker.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/format.hpp>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/path.hpp>

#include <wx/string.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <exception>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

json no_input() { return {{"type", "object"}, {"properties", {{"timeout_ms", timeout_property()}}}, {"additionalProperties", false}}; }

json state_after(GUI::Plater& p) { return project_state(p); }

// What makes a project's presets need a human's look before they load (Plater.cpp, the "Modified
// G-code" and "Customized Preset" prompts of load_files, whose answers do not stop the load): presets
// that inherit no system preset, and settings that run code changed from the system values.
std::vector<std::string> unsafe_project_presets(const boost::filesystem::path& path)
{
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Enable);
    En3mfType                 type = En3mfType::From_Prusa;
    PlateDataPtrs             plates;
    std::vector<Preset*>      presets;
    Semver                    version;
    try {
        Model::read_from_archive(path.string(), &config, &substitutions, type, LoadStrategy::LoadConfig | LoadStrategy::Silence, &plates,
                                 &presets, &version);
    } catch (const std::exception& e) {
        release_PlateData_list(plates);
        for (Preset* preset : presets)
            delete preset;
        throw ToolError("INVALID_ARGUMENT", std::string("Cannot read the project: ") + e.what());
    }
    release_PlateData_list(plates);
    for (Preset* preset : presets)
        delete preset;
    if (config.empty() || config.option("printer_settings_id") == nullptr)
        return {};

    std::set<std::string> found;
    if (config.option<ConfigOptionFloats>("filament_diameter") != nullptr)
        GUI::wxGetApp().preset_bundle->validate_presets(path.string(), config, found);
    // validate_presets skips the first filament and the printer when it looks for changed G-code.
    if (const auto* diff = config.option<ConfigOptionStrings>("different_settings_to_system"))
        for (const std::string& entry : diff->values) {
            std::vector<std::string> keys;
            unescape_strings_cstyle(entry, keys);
            for (const std::string& key : keys)
                if (const ConfigOptionDef* def = print_config_def.get(key); def != nullptr && needs_confirmation(*def))
                    found.insert(key);
        }
    return {found.begin(), found.end()};
}

// Discards unsaved preset edits, as the Discard choice of the unsaved-presets dialog does.
void discard_all_preset_changes()
{
    PresetBundle& b = *GUI::wxGetApp().preset_bundle;
    for (PresetCollection* c : {static_cast<PresetCollection*>(&b.prints), static_cast<PresetCollection*>(&b.filaments),
                                static_cast<PresetCollection*>(&b.printers)})
        if (c->current_is_dirty())
            c->discard_current_changes();
    GUI::wxGetApp().load_current_presets(false);
}

// project.new and project.open replace the project: unsaved work is lost only when the agent says so.
void check_unsaved(GUI::Plater& p, const json& args)
{
    const bool dirty_presets = GUI::wxGetApp().has_current_preset_changes();
    if (!args.value("discard_unsaved", false) && (p.is_project_dirty() || dirty_presets))
        throw ToolError("CONFLICT",
                        "The project or its presets have unsaved changes; save them (project.save, presets.save) or pass discard_unsaved: true",
                        {{"project_dirty", p.is_project_dirty()}, {"presets_dirty", dirty_presets}});
}

// After check_unsaved: what the Don't Save and Discard answers of the GUI's prompts do, without the prompts.
void discard_unsaved(GUI::Plater& p)
{
    if (GUI::wxGetApp().has_current_preset_changes())
        discard_all_preset_changes();
    // Marks the project as saved, so close_with_confirm raises no Save prompt.
    p.up_to_date(true, false);
}

ToolDef state_tool()
{
    ToolDef t;
    t.name        = "project.state";
    t.title       = "Project state";
    t.description = "The project as the agent addresses it: objects with their parts, instances, transforms, per-object "
                    "settings and height ranges (objects); what the object list shows (object_list); plates; the selected "
                    "presets and whether they are modified; the project path and whether it has unsaved changes. "
                    "Also served as the resource aislicer://project/state.";
    t.input_schema = {{"type", "object"},
                      {"properties",
                       {{"include", {{"enum", {"objects", "plates", "presets", "all"}}, {"default", "all"}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui([&] { return project_state(plater(), args.value("include", std::string("all"))); }, ctx,
                              timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef history_tool()
{
    ToolDef t;
    t.name         = "project.history";
    t.title        = "Undo history";
    t.description  = "The labels of the steps project.undo and project.redo would take, nearest first, as the undo menu shows them. "
                     "Steps an agent made are named \"AI: <tool>\".";
    t.input_schema = no_input();
    t.run          = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui([&] { return undo_history(plater()); }, ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef undo_redo_tool(bool undo)
{
    ToolDef t;
    t.name        = undo ? "project.undo" : "project.redo";
    t.title       = undo ? "Undo" : "Redo";
    t.description = undo ? "Undo the latest steps of the model, as Edit > Undo does. Preset edits are not part of the undo history. "
                           "Shows the Prepare tab first, where the GUI offers undo." :
                           "Redo steps undone with project.undo. Shows the Prepare tab first, where the GUI offers redo.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"properties", {{"steps", {{"type", "integer"}, {"minimum", 1}, {"maximum", 100}, {"default", 1}}}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [undo](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                if (!p.get_ui_job_worker().is_idle())
                    throw ToolError("BUSY", "An arrange, orient or other job is running; undo waits for it");
                AutomationScope scope(ctx);
                show_3d_view(p); // Plater::can_undo is false while the Preview tab shows
                const int       steps = args.value("steps", 1);
                int             done  = 0;
                for (; done < steps && (undo ? p.can_undo() : p.can_redo()); ++done)
                    undo ? p.undo() : p.redo();
                json out     = undo_history(p);
                out["steps"] = done;
                return out;
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    return t;
}

ToolDef new_tool()
{
    ToolDef t;
    t.name        = "project.new";
    t.title       = "New project";
    t.description = "Start an empty project, as File > New Project does. Refused with CONFLICT while the project or its presets "
                    "have unsaved changes, unless discard_unsaved is true. Clears the undo history.";
    t.read_only    = false;
    t.destructive  = true;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"properties", {{"discard_unsaved", {{"type", "boolean"}, {"default", false}}}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                if (!p.get_ui_job_worker().is_idle())
                    throw ToolError("BUSY", "An arrange, orient or other job is running");
                check_unsaved(p, args);
                discard_unsaved(p);
                // No "AI:" step: a new project starts a new undo history (its own ProjectSeparator snapshot).
                AutomationScope scope(ctx);
                p.new_project(/*skip_confirm=*/true);
                return state_after(p);
            },
            ctx, timeout_of(args, std::chrono::minutes(1)));
        return r;
    };
    return t;
}

ToolDef open_tool()
{
    ToolDef t;
    t.name        = "project.open";
    t.title       = "Open project";
    t.description = "Open a 3MF project, as File > Open Project does (load: all), or add only its objects to the current project "
                    "(load: geometry_only, one undo step). Opening replaces the current project: refused with CONFLICT while "
                    "it or its presets have unsaved changes, unless discard_unsaved is true. A project whose printer or "
                    "filament presets are customized or change G-code is refused with CONFIRMATION_REQUIRED; with "
                    "trust_project_gcode: true the user is asked on screen and no answer counts as declined.";
    t.read_only    = false;
    t.destructive  = true;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"path"}},
                      {"properties",
                       {{"path", path_property()},
                        {"load", {{"enum", {"all", "geometry_only"}}, {"default", "all"}}},
                        {"discard_unsaved", {{"type", "boolean"}, {"default", false}}},
                        {"trust_project_gcode", {{"type", "boolean"}, {"default", false}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const boost::filesystem::path path = check_read_path(default_path_policy(data_dir()), args["path"]);
        if (!boost::iends_with(path.string(), ".3mf"))
            throw ToolError("INVALID_ARGUMENT", "project.open opens .3mf projects; import other files with model.import");
        const bool all = args.value("load", std::string("all")) == "all";
        // Read before the UI call: the archive can be large.
        const std::vector<std::string> unsafe = all ? unsafe_project_presets(path) : std::vector<std::string>();
        const auto                     timeout = timeout_of(args, std::chrono::minutes(3));
        ToolResult                     r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                if (!p.get_ui_job_worker().is_idle())
                    throw ToolError("BUSY", "An arrange, orient or other job is running");
                if (!all) {
                    AutomationScope scope(ctx, "project.open");
                    if (p.load_files({path}, LoadStrategy::LoadModel).empty())
                        throw ToolError("INVALID_ARGUMENT", "No object was loaded from " + path.string(), {{"diagnostics", ctx.diagnostics}});
                    return state_after(p);
                }
                check_unsaved(p, args);
                if (!unsafe.empty()) {
                    if (!args.value("trust_project_gcode", false))
                        throw ToolError("CONFIRMATION_REQUIRED",
                                        "The project's presets are customized or change G-code that runs on the printer; the user must "
                                        "confirm them. Call again with trust_project_gcode: true to ask the user on screen.",
                                        {{"presets_or_settings", unsafe}});
                    wxString list;
                    for (const std::string& item : unsafe)
                        list += "\n- " + wxString::FromUTF8(item);
                    // TRN %1% is a project file path, %2% a list of preset names and setting keys, one per line.
                    const wxString msg = GUI::format_wxstr(_L("An AI agent wants to open the project %1%. Its presets are "
                                                              "customized or change G-code that runs on the printer:%2%\n\n"
                                                              "Please confirm that this G-code is safe for the machine. Open the project?"),
                                                           wxString::FromUTF8(path.string()), list);
                    if (!confirm_with_human(_L("Confirm AI agent change"), msg, confirm_timeout(args, std::chrono::minutes(3))))
                        throw ToolError("CONFIRMATION_DECLINED", "The user did not allow opening the project", {{"presets_or_settings", unsafe}});
                }
                discard_unsaved(p);
                AutomationScope scope(ctx);
                p.load_project(wxString::FromUTF8(path.string()), "<loadall>");
                // load_project returns nothing; a load that stopped early leaves another project open.
                if (GUI::into_path(p.get_project_filename(".3mf")) != path)
                    throw ToolError("INTERNAL", "The project was not opened; see the diagnostics", {{"diagnostics", ctx.diagnostics}});
                return state_after(p);
            },
            ctx, timeout);
        return r;
    };
    return t;
}

ToolDef save_tool()
{
    ToolDef t;
    t.name        = "project.save";
    t.title       = "Save project";
    t.description = "Save the project as a 3MF, as File > Save Project (no path) or Save Project As (path) does. Without a path the "
                    "project's own file is replaced. With a path, an existing file is replaced only with overwrite: true; the "
                    "path must end in .3mf, be absolute or start with ~/, and lie in the home folder outside hidden folders.";
    t.read_only    = false;
    t.destructive  = true;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"properties",
                       {{"path", path_property()}, {"overwrite", {{"type", "boolean"}, {"default", false}}}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const PathPolicy policy = default_path_policy(data_dir());
        boost::filesystem::path path;
        if (args.contains("path")) {
            path = check_write_path(policy, args["path"], args.value("overwrite", false));
            if (!boost::iends_with(path.string(), ".3mf"))
                throw ToolError("INVALID_ARGUMENT", "The project path must end in .3mf");
        }
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                GUI::Plater&   p        = plater();
                const wxString old_path = p.get_project_filename(".3mf");
                const wxString old_name = p.get_project_name();
                if (path.empty()) {
                    if (old_path.empty())
                        throw ToolError("INVALID_ARGUMENT", "The project has no file yet; pass a path");
                    path = check_write_path(policy, GUI::into_u8(old_path), /*overwrite=*/true);
                }
                AutomationScope scope(ctx);
                // save_project() writes to the project's own file name without a file dialog.
                p.set_project_filename(wxString::FromUTF8(path.string()));
                if (p.save_project(false) != wxID_YES) {
                    p.set_project_filename(old_path.empty() ? old_name : old_path);
                    throw ToolError("INTERNAL", "The project was not saved; see the diagnostics", {{"diagnostics", ctx.diagnostics}});
                }
                return json{{"path", path.string()}};
            },
            ctx, timeout_of(args, std::chrono::minutes(2)));
        return r;
    };
    return t;
}

} // namespace

void register_project_tools(Registry& registry)
{
    registry.add(state_tool());
    registry.add(history_tool());
    registry.add(undo_redo_tool(true));
    registry.add(undo_redo_tool(false));
    registry.add(new_tool());
    registry.add(open_tool());
    registry.add(save_tool());
}

} // namespace Slic3r::AISlicer
