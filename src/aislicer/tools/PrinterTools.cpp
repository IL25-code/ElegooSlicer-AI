// SPDX-License-Identifier: AGPL-3.0-only
// printer.* (docs/plan/03-tool-catalog.md "Printer"). Printers are the printer presets with a
// connection (print_host), as the Connection dialog stores it. Uploads run on a thread of their own
// through PrintHostJobQueue::upload_job, the same call the GUI's upload queue makes. Starting a
// print always needs the person at the screen (confirm_with_human); nothing skips that.
#include "Tools.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../EventHub.hpp"
#include "../PrinterLogic.hpp"
#include "../Registry.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/BackgroundSlicingProcess.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/I18N.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/format.hpp>
#include <slic3r/Utils/ASCIIFolding.hpp>
#include <slic3r/Utils/Http.hpp>
#include <slic3r/Utils/Moonraker.hpp>
#include <slic3r/Utils/PrintHost.hpp>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <wx/string.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

struct Printer
{
    std::string        name;   // the printer preset's name
    std::string        preset; // the system preset it inherits from, or its own name
    bool               selected = false;
    DynamicPrintConfig config;
};

// Every value of a printer's connection that must never reach a tool result or a log line.
void add_printer_secrets(const DynamicPrintConfig& config)
{
    for (const char* key : {"printhost_apikey", "printhost_password"})
        if (config.has(key))
            add_secret(config.opt_string(key));
    for (const char* key : {"print_host", "print_host_webui"})
        if (config.has(key))
            add_url_secrets(config.opt_string(key));
}

// UI thread. The printer presets with a connection; the selected one with its unsaved edits, as
// Plater::send_gcode_legacy sends with them.
std::vector<Printer> printers()
{
    PresetCollection&    presets  = GUI::wxGetApp().preset_bundle->printers;
    const std::string    selected = presets.get_selected_preset_name();
    std::vector<Printer> out;
    for (const Preset& preset : presets) {
        const bool                is_selected = preset.name == selected;
        const DynamicPrintConfig& config      = is_selected ? presets.get_edited_preset().config : preset.config;
        if (!config.has("print_host") || config.opt_string("print_host").empty())
            continue;
        add_printer_secrets(config);
        const Preset* parent = presets.get_preset_parent(preset);
        out.push_back({preset.name, parent != nullptr ? parent->name : preset.name, is_selected, config});
    }
    return out;
}

Printer find_printer(const std::string& name)
{
    for (Printer& printer : printers())
        if (printer.name == name)
            return std::move(printer);
    throw ToolError("NOT_FOUND", "No printer named \"" + name + "\" with a connection; see printer.list");
}

std::unique_ptr<PrintHost> make_host(Printer& printer)
{
    std::unique_ptr<PrintHost> host(PrintHost::get_print_host(&printer.config));
    if (!host)
        throw ToolError("PRECONDITION_FAILED", "The connection type of \"" + printer.name + "\" cannot upload");
    return host;
}

bool can_start(const PrintHost& host) { return host.get_post_upload_actions().has(PrintHostPostUploadAction::StartPrint); }
// Hosts AISlicer can start an uploaded file on (printer.start_print).
bool can_start_print(const PrintHost& host) { return dynamic_cast<const Moonraker*>(&host) != nullptr; }

json name_property() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}}; }
json job_id_property() { return {{"type", "integer"}, {"minimum", 1}}; }

ToolDef list_tool()
{
    ToolDef t;
    t.name        = "printer.list";
    t.title       = "List printers";
    t.description = "The printers AISlicer can send to: printer presets with a connection, set up by the user in the "
                    "printer's Connection dialog. URLs come without credentials or query values; keys and passwords "
                    "are never returned. Uploads go to the selected printer only.";
    t.run = [](const json&, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [] {
                json list = json::array();
                for (Printer& printer : printers()) {
                    std::unique_ptr<PrintHost> host(PrintHost::get_print_host(&printer.config));
                    list.push_back({{"name", printer.name},
                                    {"preset", printer.preset},
                                    {"selected", printer.selected},
                                    {"host_type", printer.config.option("host_type")->serialize()},
                                    {"host_url_redacted", redact_url(printer.config.opt_string("print_host"))},
                                    {"can_upload", host != nullptr},
                                    {"can_start", host != nullptr && can_start(*host)},
                                    {"can_start_print", host != nullptr && can_start_print(*host)}});
                }
                return json{{"printers", list}};
            },
            ctx);
        r.content = scrub(std::move(r.content));
        return r;
    };
    return t;
}

ToolDef test_tool()
{
    ToolDef t;
    t.name         = "printer.test";
    t.title        = "Test printer connection";
    t.description  = "Check that AISlicer reaches a printer, as the Test button of its Connection dialog does.";
    t.input_schema = {{"type", "object"}, {"required", {"name"}}, {"properties", {{"name", name_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext& ctx) {
        std::shared_ptr<PrintHost> host;
        run_on_ui(
            [&] {
                Printer printer = find_printer(args["name"]);
                host            = make_host(printer);
                return json();
            },
            ctx);
        // Network calls stay off the UI thread.
        wxString       msg;
        const bool     ok   = host->test(msg);
        const wxString text = ok ? host->get_test_ok_msg() : host->get_test_failed_msg(msg);
        ToolResult     r;
        r.content = scrub(json{{"ok", ok}, {"message", std::string(text.ToUTF8().data())}});
        return r;
    };
    return t;
}

// What the person is asked before a print starts; `slice` is the plate's slice.result, or null for
// a file already on the printer.
wxString start_question(const std::string& printer, const std::string& file, const json& slice)
{
    if (slice.is_null())
        // TRN %1% is a file name already on the printer, %2% the printer's name.
        return GUI::format_wxstr(_L("An AI agent wants to print the file \"%1%\" that is already on the printer \"%2%\".\n\n"
                                    "Make sure the build plate is empty and ready. Start the print?"),
                                 file, printer);
    // TRN %1% printer name, %2% file name, %3% print time (for example 1h5m), %4% filament weight in whole grams.
    return GUI::format_wxstr(_L("An AI agent wants to start a print on the printer \"%1%\".\n\nFile: %2%\nEstimated time: %3%\n"
                                "Filament: %4% g\n\nMake sure the build plate is empty and ready. Start the print?"),
                             printer, file, get_time_dhms(slice.value("time_s", 0.f)), std::lround(slice.value("total_weight_g", 0.)));
}

ToolDef upload_tool()
{
    ToolDef t;
    t.name        = "printer.upload";
    t.title       = "Upload to printer";
    t.description = "Send a sliced plate's G-code to the selected printer, as Print plate > Send does, and return a job "
                    "id at once; follow it with printer.upload_status. start: true starts the print after the upload, "
                    "only if the person at the screen agrees in a dialog: a refusal, or no answer before the timeout, "
                    "returns CONFIRMATION_DECLINED and the file is uploaded without starting. filename defaults to the "
                    "name Export G-code suggests.";
    t.read_only    = false;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"name"}},
                      {"properties",
                       {{"name", name_property()},
                        {"plate", plate_property()},
                        {"filename", {{"type", "string"}, {"minLength", 1}, {"maxLength", 255}}},
                        {"group", {{"type", "string"}, {"maxLength", 255}}},
                        {"storage", {{"type", "string"}, {"maxLength", 255}}},
                        {"start", {{"type", "boolean"}, {"default", false}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        auto                            job        = std::make_shared<PrintHostJob>();
        std::string                     printer_name;
        bool                            confirmed  = false;
        std::uint64_t                   export_id  = 0;
        const bool                      want_start = args.value("start", false);
        const std::chrono::milliseconds timeout    = timeout_of(args, std::chrono::minutes(3));
        const boost::filesystem::path   tmp_dir =
            boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("aislicer-upload-%%%%-%%%%-%%%%");
        Slic3r::ScopeGuard cleanup([&] {
            if (std::uncaught_exceptions() > 0) {
                boost::system::error_code ec;
                boost::filesystem::remove_all(tmp_dir, ec);
            }
        });
        run_on_ui(
            [&] {
                GUI::Plater& p       = plater();
                Printer      printer = find_printer(args["name"]);
                if (!printer.selected)
                    throw ToolError("PRECONDITION_FAILED", "\"" + printer.name + "\" is not the selected printer; G-code is sliced for the "
                                                           "selected one. Select it with presets.select and slice again");
                printer_name   = printer.name;
                job->printhost = make_host(printer);
                if (want_start && !can_start(*job->printhost))
                    throw ToolError("PRECONDITION_FAILED", "AISlicer cannot start prints on \"" + printer.name + "\" after an upload");
                if (job_status(JobKind::Export).running() || p.is_export_gcode_scheduled())
                    throw ToolError("BUSY", "A G-code export is running");
                if (job_status(JobKind::Slice).running() || p.background_process().running())
                    throw ToolError("BUSY", "Slicing is running; wait for it with slice.wait");
                const int index = use_plate(p, args);
                if (!p.get_partplate_list().get_curr_plate()->is_slice_result_valid())
                    throw ToolError("PRECONDITION_FAILED", "Plate " + std::to_string(index) + " is not sliced; call slice.start first");

                PrintHostUpload&  upload    = job->upload_data;
                upload.use_3mf              = printer.config.has("use_3mf") && printer.config.opt_bool("use_3mf");
                const std::string extension = upload.use_3mf ? ".gcode.3mf" : ".gcode";
                std::string       name      = args.value("filename", "");
                if (name.empty()) // the name Export G-code suggests (Plater::send_gcode_legacy)
                    name = boost::filesystem::path(fold_utf8_to_ascii(p.background_process().output_filepath_for_project(
                                                       boost::filesystem::path(p.get_project_filename(".3mf").ToUTF8().data()))))
                               .filename()
                               .string();
                name                = remote_filename(name, extension);
                upload.upload_path  = name;
                upload.group        = args.value("group", "");
                upload.storage      = args.value("storage", "");
                if (upload.use_3mf)
                    upload.extended_info["plateindex"] = std::to_string(index + 1);
                if (want_start)
                    confirmed = confirm_with_human(_L("Confirm AI agent print"), start_question(printer.name, name, slice_result(p, index)),
                                                   confirm_timeout(args, timeout));
                upload.post_action = want_start && confirmed ? PrintHostPostUploadAction::StartPrint : PrintHostPostUploadAction::None;

                boost::filesystem::create_directories(tmp_dir);
                upload.source_path = tmp_dir / name;
                AutomationScope scope(ctx);
                if (upload.use_3mf) {
                    if (p.export_gcode_3mf_to(upload.source_path, false) < 0)
                        throw ToolError("INTERNAL", "Writing the sliced plate file failed; see the diagnostics");
                } else {
                    export_id = begin_job(JobKind::Export, index, upload.source_path.string());
                    Slic3r::ScopeGuard failed([] { if (std::uncaught_exceptions() > 0) end_job(JobKind::Export, "error", "The export failed to start"); });
                    p.export_gcode_to(upload.source_path);
                    if (!p.is_export_gcode_scheduled())
                        end_job(JobKind::Export, "error", "AISlicer did not start the export; see the diagnostics");
                }
                return json();
            },
            ctx);
        if (export_id != 0) {
            const JobStatus s = wait_job(JobKind::Export, export_id, timeout, ctx);
            if (s.state != "finished")
                throw ToolError(s.state == "cancelled" ? "CANCELLED" : "INTERNAL", s.error.empty() ? "Writing the G-code failed" : s.error, s.to_json());
        }

        const bool          start = job->upload_data.post_action == PrintHostPostUploadAction::StartPrint;
        const std::uint64_t id    = upload_jobs().add(printer_name, job->upload_data.upload_path.string(), start);
        upload_jobs().run([id, job, tmp_dir, start] {
            upload_jobs().set_state(id, "uploading");
            std::string error;
            bool        ok = false;
            try {
                ok = PrintHostJobQueue::upload_job(
                    *job,
                    [id](Http::Progress progress, bool& cancel) {
                        const int pct = progress.ultotal > 0 ? int(progress.ulnow * 100 / progress.ultotal) : 0;
                        if (!upload_jobs().progress(id, pct))
                            cancel = true;
                    },
                    [&error](wxString msg) { error = msg.ToUTF8().data(); }, [](wxString, wxString) {});
            } catch (const std::exception& e) {
                error = e.what();
            }
            boost::system::error_code ec;
            boost::filesystem::remove_all(tmp_dir, ec);
            if (upload_jobs().cancel_requested(id))
                upload_jobs().finish(id, "cancelled", "Cancelled");
            else if (!ok)
                upload_jobs().finish(id, "error", scrub(error.empty() ? std::string("The upload failed") : error));
            else {
                if (start)
                    upload_jobs().set_started(id);
                upload_jobs().finish(id, "finished");
            }
            BOOST_LOG_TRIVIAL(info) << "AISlicer MCP: upload job " << id << " ended: " << upload_jobs().status(id)["state"].get<std::string>();
        });

        if (want_start && !confirmed)
            throw ToolError("CONFIRMATION_DECLINED", "The person at the screen did not agree to start the print; the file is uploaded without starting",
                            {{"job_id", id}});
        ToolResult r;
        r.content = {{"job_id", id}};
        return r;
    };
    return t;
}

ToolDef upload_status_tool()
{
    ToolDef t;
    t.name         = "printer.upload_status";
    t.title        = "Upload status";
    t.description  = "State (queued, uploading, starting, finished, error, cancelled), progress and error of an upload job.";
    t.input_schema = {{"type", "object"}, {"required", {"job_id"}}, {"properties", {{"job_id", job_id_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext&) {
        ToolResult r;
        r.content = scrub(upload_jobs().status(args["job_id"]));
        return r;
    };
    return t;
}

ToolDef cancel_upload_tool()
{
    ToolDef t;
    t.name         = "printer.cancel_upload";
    t.title        = "Cancel upload";
    t.description  = "Stop an upload that is queued or running and return its status; the job ends as cancelled shortly after. "
                     "CONFLICT once the upload is done.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"}, {"required", {"job_id"}}, {"properties", {{"job_id", job_id_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext&) {
        ToolResult r;
        r.content = scrub(upload_jobs().cancel(args["job_id"]));
        return r;
    };
    return t;
}

ToolDef start_print_tool()
{
    ToolDef t;
    t.name        = "printer.start_print";
    t.title       = "Start print";
    t.description = "Start printing a file that is already on the printer, only if the person at the screen agrees in a "
                    "dialog; a refusal, or no answer before the timeout, returns CONFIRMATION_DECLINED. remote_filename "
                    "is the name printer.upload_status reported (relative to the printer's G-code folder).";
    t.read_only    = false;
    t.destructive  = true;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"name", "remote_filename"}},
                      {"properties",
                       {{"name", name_property()},
                        {"remote_filename", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const std::string file = args["remote_filename"];
        for (const unsigned char c : file)
            if (c < 0x20 || c == 0x7f)
                throw ToolError("INVALID_ARGUMENT", "remote_filename must not contain control characters");
        std::shared_ptr<PrintHost> host;
        bool                       confirmed = false;
        run_on_ui(
            [&] {
                Printer printer = find_printer(args["name"]);
                host            = make_host(printer);
                if (!can_start_print(*host))
                    throw ToolError("PRECONDITION_FAILED", "AISlicer cannot start a file already on \"" + printer.name + "\" (connection type " +
                                                               printer.config.option("host_type")->serialize() + ")");
                confirmed = confirm_with_human(_L("Confirm AI agent print"), start_question(printer.name, file, json()),
                                               confirm_timeout(args, std::chrono::minutes(3)));
                return json();
            },
            ctx);
        if (!confirmed)
            throw ToolError("CONFIRMATION_DECLINED", "The person at the screen did not agree to start the print");
        wxString error;
        bool     ok = false;
        if (const auto* moonraker = dynamic_cast<const Moonraker*>(host.get()))
            ok = moonraker->start_print(error, file);
        if (!ok)
            throw ToolError("INTERNAL", scrub(error.empty() ? std::string("The printer did not start the print") : std::string(error.ToUTF8().data())));
        ToolResult r;
        r.content = {{"started", true}};
        return r;
    };
    return t;
}

} // namespace

void collect_printer_secrets()
{
    if (GUI::wxGetApp().preset_bundle != nullptr)
        printers();
}

void register_printer_tools(Registry& registry)
{
    registry.add(list_tool());
    registry.add(test_tool());
    registry.add(upload_tool());
    registry.add(upload_status_tool());
    registry.add(cancel_upload_tool());
    registry.add(start_print_tool());
}

} // namespace Slic3r::AISlicer
