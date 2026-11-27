// SPDX-License-Identifier: AGPL-3.0-only
// printer.* (docs/plan/03-tool-catalog.md "Printer"). Printers are the printer presets with a
// connection (print_host), as the Connection dialog stores it. Uploads run on a thread of their own
// through PrintHostJobQueue::upload_job, the same call the GUI's upload queue makes. Starting a
// print always needs the person at the screen (confirm_with_human); nothing skips that.
// An Elegoo Centauri Carbon 2 uploads through upstream's ElegooLink and starts over MQTT (Cc2Lan).
// A printer bound to the Elegoo account (connection type elegoo_cloud) goes through
// elegoo::ElegooCloudHost: upload to Elegoo's storage, start over Agora RTM. Its start is asked
// for in the same dialog, and the host starts only with the post action that a Yes sets.
#include "Tools.hpp"

#include "../AutomationScope.hpp"
#include "../Cc2Lan.hpp"
#include "../Dispatcher.hpp"
#include "../EventHub.hpp"
#include "../PrinterLogic.hpp"
#include "../Registry.hpp"
#include "../elegoo/CloudAccount.hpp"
#include "../elegoo/CloudService.hpp"
#include "../elegoo/ElegooCloud.hpp"
#include "../elegoo/ElegooCloudHost.hpp"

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
#include <slic3r/Utils/ElegooLink.hpp>
#include <slic3r/Utils/Http.hpp>
#include <slic3r/Utils/Moonraker.hpp>
#include <slic3r/Utils/PrintHost.hpp>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <wx/string.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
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

// How AISlicer reaches a CC2 over MQTT.
struct Cc2Target
{
    std::string print_host, host, serial, access_code;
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
    if (config.has("host_type") && config.option<ConfigOptionEnum<PrintHostType>>("host_type")->value == htElegooCloud)
        add_secret(config.opt_string("print_host")); // a serial number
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

// ElegooLink's own test for a Centauri Carbon 2 (classify_printer_model in ElegooLink.cpp).
bool is_cc2(const PrintHost& host, const DynamicPrintConfig& config)
{
    if (dynamic_cast<const ElegooLink*>(&host) == nullptr || !config.has("printer_model"))
        return false;
    std::string model = config.opt_string("printer_model");
    while (!model.empty() && std::isspace(static_cast<unsigned char>(model.back())))
        model.pop_back();
    return model.rfind("Elegoo Centauri", 0) == 0 && model.back() == '2';
}

const elegoo::ElegooCloudHost* cloud_host(const PrintHost& host) { return dynamic_cast<const elegoo::ElegooCloudHost*>(&host); }

bool can_start(const PrintHost& host, const DynamicPrintConfig& config)
{
    return is_cc2(host, config) || host.get_post_upload_actions().has(PrintHostPostUploadAction::StartPrint);
}
// Hosts AISlicer can start an uploaded file on (printer.start_print).
bool can_start_print(const PrintHost& host, const DynamicPrintConfig& config)
{
    return dynamic_cast<const Moonraker*>(&host) != nullptr || is_cc2(host, config) || cloud_host(host) != nullptr;
}

// A step through the Elegoo account: a CloudError becomes a ToolError with a scrubbed message. The
// account exists already (made with the printer host on the UI thread). Network; not the UI thread.
template<class F> auto cloud_call(F&& step)
{
    try {
        return step(elegoo::account().session());
    } catch (const elegoo::CloudError& e) {
        using E      = elegoo::CloudError;
        const int c  = e.code();
        const bool p = c == E::not_built || c == E::invalid_token || c == E::unauthorized || c == E::printer_offline;
        // 301 FILE_NOT_FOUND, 1011 PRINTER_PRINT_FILE_NOT_FOUND
        throw ToolError(p ? "PRECONDITION_FAILED" : c == 301 || c == 1011 ? "NOT_FOUND" : "INTERNAL", elegoo::error_text(e));
    }
}

// The account's printer that a cloud printer preset names by serial number. Network.
elegoo::CloudPrinter cloud_printer(elegoo::CloudService& service, const std::string& serial)
{
    const std::vector<elegoo::CloudPrinter> list = service.printers();
    return elegoo::find_printer(list, serial);
}

// The CC2's serial number, read as ElegooLink's test reads it (GET /system/info with the access code
// in X-Token), but with timeouts and without the test's app config write, so it runs off the UI
// thread; a printer that accepts the connection and never answers would otherwise freeze AISlicer.
// This is the HTTP service uploads use. Throws PRECONDITION_FAILED. Network.
std::string http_serial(const std::string& print_host, const std::string& access_code)
{
    std::string url = print_host.find("://") == std::string::npos ? "http://" + print_host : print_host;
    if (url.back() != '/')
        url += '/';
    std::string serial, error;
    Http::get(url + "system/info")
        .header("X-Token", access_code)
        .header("Accept", "application/json")
        .timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned) {
            const json j = json::parse(body, nullptr, false);
            if (!j.is_object() || cc2::json_int(j, "error_code", -1) != 0 || !j.contains("system_info"))
                error = "The printer answered without its serial number";
            else if (const std::string sn = cc2::json_text(j["system_info"], "sn"); cc2::valid_serial(sn))
                serial = sn;
            else
                error = "The printer reported an invalid serial number";
        })
        .on_error([&](std::string, std::string err, unsigned status) {
            error = status == 401 || status == 403 ? "The printer refused the access code" : "Cannot reach the printer: " + err;
        })
        .perform_sync();
    if (serial.empty())
        throw ToolError("PRECONDITION_FAILED", scrub(error.empty() ? std::string("The printer did not report its serial number") : error));
    return serial;
}

// UI thread. The CC2's address and access code, and its serial number when ElegooLink already knows it.
Cc2Target cc2_target(PrintHost& host, const DynamicPrintConfig& config)
{
    Cc2Target t;
    t.print_host = config.opt_string("print_host");
    t.host       = url_host(t.print_host);
    // ElegooLink's default access code when none is set (ELEGOO_CC2_DEFAULT_TOKEN, ElegooLink.cpp).
    t.access_code = config.opt_string("printhost_apikey").empty() ? "123456" : config.opt_string("printhost_apikey");
    t.serial      = host.get_sn();
    return t;
}

// In its default cloud mode the CC2 serves nothing on the local network: HTTP is off, and its MQTT
// broker takes the access code but nothing answers there (as the SDK, which never uses the LAN path
// for a printer in cloud mode). Discovery still answers and says so.
const char* const CLOUD_MODE = "The printer is in cloud mode (LAN-only mode is off), in which it does not take uploads or "
                               "commands over the local network. Turn on LAN-only mode in the printer's network settings "
                               "to use it from AISlicer; that mode likely disconnects the printer from the Elegoo cloud and app";

// What discovery reports, or nothing when it does not answer (firmware without discovery, a host
// name): the request itself decides then. Network; not the UI thread.
std::optional<cc2::Discovery> discovery(const Cc2Target& t)
{
    try {
        return cc2::discover(t.host);
    } catch (const ToolError&) {
        return std::nullopt;
    }
}

// Refuses a printer in cloud mode and sets the serial number: the one discovery reports, which is
// always the printer's at that address now, else ElegooLink's stored one, else /system/info's.
// Network; not the UI thread.
void ensure_serial(Cc2Target& t)
{
    const std::optional<cc2::Discovery> found = discovery(t);
    if (found && !found->lan_only)
        throw ToolError("PRECONDITION_FAILED", CLOUD_MODE);
    if (found)
        t.serial = found->serial;
    else if (!cc2::valid_serial(t.serial))
        t.serial = http_serial(t.print_host, t.access_code);
}

void check_cc2_result(const json& result, const std::string& what)
{
    const int code = cc2::json_int(result, "error_code", -1);
    if (code != 0)
        throw ToolError("PRECONDITION_FAILED", what + ": " + cc2::error_text(code) + " (" + std::to_string(code) + ")", {{"error_code", code}});
}

// [{t, canvas_id, tray_id}] for the print, or null when no CANVAS is connected. Network; not the UI thread.
json cc2_slot_map(const Cc2Target& target, const std::vector<cc2::FilamentUse>& uses, const json& given)
{
    cc2::Session session(target.host, target.serial, target.access_code);
    const json   status = session.call(2005);
    check_cc2_result(status, "Reading the CANVAS trays failed");
    const std::vector<cc2::Tray> trays = cc2::parse_trays(status);
    if (trays.empty()) {
        if (given.is_array() && !given.empty())
            throw ToolError("INVALID_ARGUMENT", "slot_map was given but no CANVAS is connected");
        return json();
    }
    return given.is_array() ? cc2::check_slot_map(given, uses, trays) : cc2::auto_slot_map(uses, trays);
}

// Sends the start; returns an error text, empty when the printer started. Network.
std::string cc2_start(const Cc2Target& target, const std::string& file, bool smooth_plate, const json& slot_map)
{
    try {
        cc2::Session session(target.host, target.serial, target.access_code);
        const json   r    = session.call(1020, cc2::start_params(file, "local", smooth_plate, slot_map));
        const int    code = cc2::json_int(r, "error_code", -1);
        // 1026 (bed mesh missing) is a warning: the panel treats the print as started.
        if (code == 0 || code == 1026)
            return {};
        return cc2::error_text(code) + " (" + std::to_string(code) + ")";
    } catch (const std::exception& e) { // it runs on the upload thread, where nothing may escape
        return e.what();
    }
}

// The filament slot map as the agent sees it: 1-based project filaments.
json slot_map_out(const json& map)
{
    if (map.is_null())
        return map;
    json out = json::array();
    for (const json& e : map)
        out.push_back({{"filament", e["t"].get<int>() + 1}, {"canvas_id", e["canvas_id"]}, {"tray_id", e["tray_id"]}});
    return out;
}

// UI thread. The filaments plate `slice` (slice.result) uses, with the project's colours and types.
std::vector<cc2::FilamentUse> plate_uses(const json& slice)
{
    const DynamicPrintConfig cfg    = GUI::wxGetApp().preset_bundle->full_config();
    const auto*              colors = cfg.option<ConfigOptionStrings>("filament_colour");
    const auto*              types  = cfg.option<ConfigOptionStrings>("filament_type");
    std::vector<cc2::FilamentUse> uses;
    for (const json& f : slice.value("filament", json::array())) {
        const int t = f["slot"].get<int>() - 1;
        uses.push_back({t, colors ? cc2::normalize_color(colors->get_at(size_t(t))) : "", types ? types->get_at(size_t(t)) : ""});
    }
    return uses;
}

json name_property() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}}; }
json job_id_property() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991LL}}; }
json slot_map_property()
{
    return {{"type", "array"},
            {"maxItems", 32},
            {"items",
             {{"type", "object"},
              {"required", {"filament", "canvas_id", "tray_id"}},
              {"properties",
               {{"filament", {{"type", "integer"}, {"minimum", 1}, {"maximum", 32}}},
                {"canvas_id", {{"type", "integer"}, {"minimum", 0}, {"maximum", 15}}},
                {"tray_id", {{"type", "integer"}, {"minimum", 0}, {"maximum", 15}}}}},
              {"additionalProperties", false}}}};
}

ToolDef list_tool()
{
    ToolDef t;
    t.name        = "printer.list";
    t.title       = "List printers";
    t.description = "The printers AISlicer can send to: printer presets with a connection, set up by the user in the "
                    "printer's Connection dialog. URLs come without credentials or query values; keys and passwords "
                    "are never returned. Uploads go to the selected printer only. host_type elegoo_cloud is a printer "
                    "reached through the user's Elegoo account (signed_in says whether AISlicer is signed in; only the "
                    "user can sign in).";
    t.run = [](const json&, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [] {
                json list = json::array();
                for (Printer& printer : printers()) {
                    std::unique_ptr<PrintHost> host(PrintHost::get_print_host(&printer.config));
                    const bool                 cloud = host != nullptr && cloud_host(*host) != nullptr;
                    json entry = {{"name", printer.name},
                                    {"preset", printer.preset},
                                    {"selected", printer.selected},
                                    {"host_type", printer.config.option("host_type")->serialize()},
                                    {"host_url_redacted", cloud ? std::string() : redact_url(printer.config.opt_string("print_host"))},
                                    {"can_upload", host != nullptr},
                                    {"can_start", host != nullptr && can_start(*host, printer.config)},
                                    {"can_start_print", host != nullptr && can_start_print(*host, printer.config)},
                                    {"canvas", host != nullptr && (is_cc2(*host, printer.config) || cloud)}};
                    if (cloud) // whether AISlicer has an Elegoo session; nothing about the account itself
                        entry["signed_in"] = elegoo::account().signed_in();
                    list.push_back(std::move(entry));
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
        bool                       cc2 = false;
        Cc2Target                  target;
        run_on_ui(
            [&] {
                Printer printer = find_printer(args["name"]);
                host            = make_host(printer);
                cc2             = is_cc2(*host, printer.config);
                if (cc2)
                    target = cc2_target(*host, printer.config);
                return json();
            },
            ctx);
        // Network calls stay off the UI thread. ElegooLink's own CC2 test would store the serial
        // number in the app config, which only the UI thread may touch; its request is made here instead.
        json out;
        if (cc2) {
            // The test checks the HTTP service uploads need. A printer in cloud mode has it off (the SDK
            // never uses the LAN path then), so discovery answers first instead of an HTTP timeout.
            if (const auto found = discovery(target); found && !found->lan_only) {
                out = {{"ok", false}, {"message", CLOUD_MODE}};
            } else {
                try {
                    http_serial(target.print_host, target.access_code);
                    out = {{"ok", true}, {"message", std::string(host->get_test_ok_msg().ToUTF8().data())}};
                } catch (const ToolError& e) {
                    out = {{"ok", false}, {"message", e.what()}};
                }
            }
        } else {
            wxString       msg;
            const bool     ok   = host->test(msg);
            const wxString text = ok ? host->get_test_ok_msg() : host->get_test_failed_msg(msg);
            out = {{"ok", ok}, {"message", std::string(text.ToUTF8().data())}};
        }
        ToolResult r;
        r.content = scrub(std::move(out));
        return r;
    };
    return t;
}

// What the person is asked before a print starts. `slice` is the plate's slice.result, or null for
// a file already on the printer; `uses` and `slot_map` describe the CANVAS mapping, if any.
wxString start_question(const std::string& printer_name, const std::string& file_name, const json& slice,
                        const std::vector<cc2::FilamentUse>& uses = {}, const json& slot_map = json())
{
    // Agent-chosen names are cut in the middle, so the question and the buttons always show.
    const std::string printer = shorten_middle(printer_name, 80), file = shorten_middle(file_name, 80);
    wxString          q;
    if (slice.is_null())
        // TRN %1% is a file name already on the printer, %2% the printer's name.
        q = GUI::format_wxstr(_L("An AI agent wants to print the file \"%1%\" that is already on the printer \"%2%\"."), file, printer);
    else
        // TRN %1% printer name, %2% file name, %3% print time (for example 1h5m), %4% filament weight in whole grams.
        q = GUI::format_wxstr(_L("An AI agent wants to start a print on the printer \"%1%\".\n\nFile: %2%\nEstimated time: %3%\nFilament: %4% g"),
                              printer, file, get_time_dhms(slice.value("time_s", 0.f)), std::lround(slice.value("total_weight_g", 0.)));
    if (slot_map.is_array()) {
        q += "\n";
        for (const json& e : slot_map) {
            const int t   = e["t"].get<int>();
            auto      use = std::find_if(uses.begin(), uses.end(), [t](const cc2::FilamentUse& u) { return u.t == t; });
            // TRN A line of the CANVAS mapping: %1% project filament number, %2% its type and colour,
            // %3% CANVAS unit number, %4% tray number on that unit.
            q += "\n" + GUI::format_wxstr(_L("Filament %1% (%2%) from CANVAS %3%, tray %4%"), t + 1,
                                          use != uses.end() ? use->type + " " + use->color : std::string(), e["canvas_id"].get<int>() + 1,
                                          e["tray_id"].get<int>() + 1);
        }
    }
    return q + "\n\n" + _L("Make sure the build plate is empty and ready. Start the print?");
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
                    "name Export G-code suggests. On a printer with a CANVAS (printer.list canvas: true), slot_map picks "
                    "the tray for each filament the plate uses; without it AISlicer matches trays by type and colour "
                    "(see printer.slots).";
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
                        {"slot_map", slot_map_property()},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        auto                            job        = std::make_shared<PrintHostJob>();
        std::string                     printer_name, name;
        bool                            confirmed = false, cc2 = false, cloud = false, smooth = false;
        std::string                     serial; // of a cloud printer
        Cc2Target                       target;
        std::vector<cc2::FilamentUse>   uses;
        json                            slice, slot_map;
        int                             index      = 0;
        std::uint64_t                   export_id  = 0;
        const bool                      want_start = args.value("start", false);
        const std::chrono::milliseconds timeout    = timeout_of(args, std::chrono::minutes(3));
        const auto                      deadline   = std::chrono::steady_clock::now() + timeout;
        const boost::filesystem::path   tmp_dir =
            boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("aislicer-upload-%%%%-%%%%-%%%%");
        bool               handed_over = false; // the upload thread removes tmp_dir from then on
        Slic3r::ScopeGuard cleanup([&] {
            if (!handed_over && std::uncaught_exceptions() > 0) {
                boost::system::error_code ec;
                boost::filesystem::remove_all(tmp_dir, ec);
            }
        });
        // The checks; on a CC2 the serial number too.
        run_on_ui(
            [&] {
                GUI::Plater& p       = plater();
                Printer      printer = find_printer(args["name"]);
                if (!printer.selected)
                    throw ToolError("PRECONDITION_FAILED", "\"" + printer.name + "\" is not the selected printer; G-code is sliced for the "
                                                           "selected one. Select it with presets.select and slice again");
                printer_name   = printer.name;
                job->printhost = make_host(printer);
                cc2            = is_cc2(*job->printhost, printer.config);
                if (const auto* c = cloud_host(*job->printhost); c != nullptr)
                    cloud = true, serial = c->serial();
                if (want_start && !can_start(*job->printhost, printer.config))
                    throw ToolError("PRECONDITION_FAILED", "AISlicer cannot start prints on \"" + printer.name + "\" after an upload");
                if (args.contains("slot_map") && !cc2 && !cloud)
                    throw ToolError("INVALID_ARGUMENT", "slot_map applies to printers with a CANVAS only");
                index = use_plate(p, args, ctx, "printer.upload");
                if (!p.get_partplate_list().get_curr_plate()->is_slice_result_valid())
                    throw ToolError("PRECONDITION_FAILED", "Plate " + std::to_string(index) + " is not sliced; call slice.start first");
                slice = slice_result(p, index);

                PrintHostUpload& upload     = job->upload_data;
                upload.use_3mf              = printer.config.has("use_3mf") && printer.config.opt_bool("use_3mf");
                const std::string extension = upload.use_3mf ? ".gcode.3mf" : ".gcode";
                name                        = args.value("filename", "");
                if (name.empty()) // the name Export G-code suggests (Plater::send_gcode_legacy)
                    name = boost::filesystem::path(fold_utf8_to_ascii(p.background_process().output_filepath_for_project(
                                                       boost::filesystem::path(p.get_project_filename(".3mf").ToUTF8().data()))))
                               .filename()
                               .string();
                name               = remote_filename(name, extension);
                upload.upload_path = name;
                upload.group       = args.value("group", "");
                upload.storage     = args.value("storage", "");
                if (upload.use_3mf)
                    upload.extended_info["plateindex"] = std::to_string(index + 1);
                if (cc2)
                    target = cc2_target(*job->printhost, printer.config);
                if (cloud)
                    upload.extended_info["bedType"] = std::to_string(int(p.get_partplate_list().get_curr_plate()->get_bed_type(true)));
                if ((cc2 || cloud) && want_start) {
                    uses   = plate_uses(slice);
                    smooth = p.get_partplate_list().get_curr_plate()->get_bed_type(true) != btPTE;
                }
                return json();
            },
            ctx);
        // The CANVAS mapping, before the person is asked, so the dialog can show it. A CC2 in cloud
        // mode is refused before anything is written, with or without a start.
        if (cc2 && want_start) {
            ensure_serial(target);
            slot_map = cc2_slot_map(target, uses, args.value("slot_map", json()));
        } else if (cloud && want_start) {
            slot_map = cloud_call([&](elegoo::CloudService& s) {
                return elegoo::slot_map(s.trays(cloud_printer(s, serial).id), uses, args.value("slot_map", json()));
            });
        } else if (const auto found = cc2 ? discovery(target) : std::nullopt; found && !found->lan_only)
            throw ToolError("PRECONDITION_FAILED", CLOUD_MODE);
        // The question, then the G-code.
        run_on_ui(
            [&] {
                GUI::Plater& p = plater();
                if (job_status(JobKind::Export).running() || p.is_export_gcode_scheduled())
                    throw ToolError("BUSY", "A G-code export is running");
                if (job_status(JobKind::Slice).running() || p.background_process().running())
                    throw ToolError("BUSY", "Slicing is running; wait for it with slice.wait");
                if (use_plate(p, {{"plate", index}}, ctx, "printer.upload") != index || !p.get_partplate_list().get_curr_plate()->is_slice_result_valid())
                    throw ToolError("CONFLICT", "Plate " + std::to_string(index) + " changed meanwhile; slice it again");
                if (want_start) {
                    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
                    confirmed       = confirm_with_human(_L("Confirm AI agent print"), start_question(printer_name, name, slice, uses, slot_map),
                                                         confirm_timeout({{"timeout_ms", std::max<long long>(left.count(), 1000)}}, timeout));
                }
                PrintHostUpload& upload = job->upload_data;
                // A CC2 starts over MQTT after the upload; its upload ignores the post action.
                upload.post_action = want_start && confirmed && !cc2 ? PrintHostPostUploadAction::StartPrint : PrintHostPostUploadAction::None;
                // A cloud printer starts in its upload, with the mapping the person saw.
                if (cloud && upload.post_action == PrintHostPostUploadAction::StartPrint && !slot_map.is_null())
                    upload.extended_info["slot_map"] = slot_map.dump();
                // A new folder with a random name: create_directory fails when it exists, so nothing
                // planted there beforehand is written through. `name` is one checked path component.
                if (!boost::filesystem::create_directory(tmp_dir))
                    throw ToolError("INTERNAL", "The temporary upload folder exists already");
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

        const bool          start = want_start && confirmed;
        const std::uint64_t id    = upload_jobs().add(printer_name, name, start);
        handed_over               = true;
        upload_jobs().run([id, job, tmp_dir, start, cc2, target, name, smooth, slot_map] {
          try {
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
            else if (start && cc2) {
                upload_jobs().set_state(id, "starting");
                const std::string why = cc2_start(target, name, smooth, slot_map);
                if (why.empty()) {
                    upload_jobs().set_started(id);
                    upload_jobs().finish(id, "finished");
                } else
                    upload_jobs().finish(id, "error", scrub("The file is uploaded, but the printer did not start it: " + why));
            } else {
                if (start)
                    upload_jobs().set_started(id);
                upload_jobs().finish(id, "finished");
            }
            BOOST_LOG_TRIVIAL(info) << "AISlicer MCP: upload job " << id << " ended: " << upload_jobs().status(id)["state"].get<std::string>();
          } catch (const std::exception& e) {
            // A finished job ignores this; one left mid-way ends with the error instead of std::terminate.
            upload_jobs().finish(id, "error", scrub(std::string("The upload job failed: ") + e.what()));
          }
        });

        if (want_start && !confirmed)
            throw ToolError("CONFIRMATION_DECLINED", "The person at the screen did not agree to start the print; the file is uploaded without starting",
                            {{"job_id", id}});
        ToolResult r;
        r.content = {{"job_id", id}};
        if (!slot_map.is_null())
            r.content["slot_map"] = slot_map_out(slot_map);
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
                    "is the name printer.upload_status reported (relative to the printer's G-code folder). On a printer "
                    "with a CANVAS, slot_map and plate_type apply as in printer.upload.";
    t.read_only    = false;
    t.destructive  = true;
    t.idempotent   = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"name", "remote_filename"}},
                      {"properties",
                       {{"name", name_property()},
                        {"remote_filename", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}}},
                        {"slot_map", slot_map_property()},
                        {"plate_type", {{"enum", {"textured", "smooth"}}, {"default", "textured"}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        const std::string file = args["remote_filename"];
        for (const unsigned char c : file)
            if (c < 0x20 || c == 0x7f)
                throw ToolError("INVALID_ARGUMENT", "remote_filename must not contain control characters");
        const std::chrono::milliseconds timeout  = timeout_of(args, std::chrono::minutes(3));
        const auto                      deadline = std::chrono::steady_clock::now() + timeout;
        std::shared_ptr<PrintHost>      host;
        std::string                     printer_name;
        bool                            cc2 = false, cloud = false;
        std::string                     serial; // of a cloud printer
        Cc2Target                       target;
        run_on_ui(
            [&] {
                Printer printer = find_printer(args["name"]);
                printer_name    = printer.name;
                host            = make_host(printer);
                cc2             = is_cc2(*host, printer.config);
                if (const auto* c = cloud_host(*host); c != nullptr)
                    cloud = true, serial = c->serial();
                if (!can_start_print(*host, printer.config))
                    throw ToolError("PRECONDITION_FAILED", "AISlicer cannot start a file already on \"" + printer.name + "\" (connection type " +
                                                               printer.config.option("host_type")->serialize() + ")");
                if (args.contains("slot_map") && !cc2 && !cloud)
                    throw ToolError("INVALID_ARGUMENT", "slot_map applies to printers with a CANVAS only");
                if (cc2)
                    target = cc2_target(*host, printer.config);
                return json();
            },
            ctx);
        std::vector<cc2::FilamentUse> uses;
        json                          slot_map;
        if (cc2) {
            ensure_serial(target);
            {
                cc2::Session session(target.host, target.serial, target.access_code);
                const json   detail = session.call(1046, {{"storage_media", "local"}, {"filename", file}});
                if (cc2::json_int(detail, "error_code", -1) == 1021)
                    throw ToolError("NOT_FOUND", "\"" + file + "\" is not on the printer");
                check_cc2_result(detail, "Reading the file's details failed");
                uses = cc2::parse_color_map(detail);
            }
            slot_map = cc2_slot_map(target, uses, args.value("slot_map", json()));
        } else if (cloud) {
            auto found = cloud_call([&](elegoo::CloudService& s) {
                const std::string             id = cloud_printer(s, serial).id;
                std::vector<cc2::FilamentUse> u  = s.file_uses(id, file);
                json                          m  = elegoo::slot_map(s.trays(id), u, args.value("slot_map", json()));
                return std::make_pair(std::move(u), std::move(m));
            });
            uses     = std::move(found.first);
            slot_map = std::move(found.second);
        }
        bool confirmed = false;
        run_on_ui(
            [&] {
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
                confirmed       = confirm_with_human(_L("Confirm AI agent print"), start_question(printer_name, file, json(), uses, slot_map),
                                                     confirm_timeout({{"timeout_ms", std::max<long long>(left.count(), 1000)}}, timeout));
                return json();
            },
            ctx);
        if (!confirmed)
            throw ToolError("CONFIRMATION_DECLINED", "The person at the screen did not agree to start the print");
        std::string why;
        if (cc2)
            why = cc2_start(target, file, args.value("plate_type", "textured") == "smooth", slot_map);
        else if (cloud)
            cloud_call([&](elegoo::CloudService& s) {
                elegoo::StartOptions o;
                o.file         = file;
                o.smooth_plate = args.value("plate_type", "textured") == "smooth";
                o.slot_map     = slot_map;
                s.start(cloud_printer(s, serial).id, o);
                return 0;
            });
        else if (const auto* moonraker = dynamic_cast<const Moonraker*>(host.get())) {
            wxString error;
            if (!moonraker->start_print(error, file))
                why = error.empty() ? std::string("The printer did not start the print") : std::string(error.ToUTF8().data());
        }
        if (!why.empty())
            throw ToolError("INTERNAL", scrub("The printer did not start the print: " + why));
        ToolResult r;
        r.content = {{"started", true}};
        if (!slot_map.is_null())
            r.content["slot_map"] = slot_map_out(slot_map);
        return r;
    };
    return t;
}

ToolDef slots_tool()
{
    ToolDef t;
    t.name        = "printer.slots";
    t.title       = "Printer filament slots";
    t.description = "The CANVAS trays of a printer that has one (printer.list canvas: true): unit, tray, state, filament "
                    "type, name and colour. For the selected printer with a sliced current plate, also the slot_map "
                    "AISlicer would use for it (proposed_slot_map), or the filaments no tray matches.";
    t.input_schema = {{"type", "object"}, {"required", {"name"}}, {"properties", {{"name", name_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext& ctx) {
        Cc2Target                     target;
        std::string                   serial; // of a cloud printer
        std::vector<cc2::FilamentUse> uses;
        bool                          have_plate = false;
        json                          plate;
        run_on_ui(
            [&] {
                Printer                    printer = find_printer(args["name"]);
                std::unique_ptr<PrintHost> host    = make_host(printer);
                if (const auto* c = cloud_host(*host); c != nullptr)
                    serial = c->serial();
                else if (!is_cc2(*host, printer.config))
                    throw ToolError("PRECONDITION_FAILED", "\"" + printer.name + "\" has no CANVAS");
                else
                    target = cc2_target(*host, printer.config);
                GUI::Plater& p   = plater();
                const int    idx = p.get_partplate_list().get_curr_plate_index();
                if (printer.selected && p.get_partplate_list().get_curr_plate()->is_slice_result_valid()) {
                    have_plate = true;
                    plate      = idx;
                    uses       = plate_uses(slice_result(p, idx));
                }
                return json();
            },
            ctx);
        std::vector<cc2::Tray> trays;
        if (!serial.empty()) {
            trays = cloud_call([&](elegoo::CloudService& s) { return s.trays(cloud_printer(s, serial).id); });
        } else {
            ensure_serial(target);
            cc2::Session session(target.host, target.serial, target.access_code);
            const json   status = session.call(2005);
            check_cc2_result(status, "Reading the CANVAS trays failed");
            trays = cc2::parse_trays(status);
        }
        ToolResult r;
        r.content = {{"canvas_connected", !trays.empty()}, {"trays", cc2::trays_to_json(trays)}};
        if (have_plate && !trays.empty()) {
            r.content["plate"] = plate;
            try {
                r.content["proposed_slot_map"] = slot_map_out(cc2::auto_slot_map(uses, trays));
            } catch (const ToolError& e) {
                r.content["unmatched_filaments"] = e.details().value("unmatched_filaments", json::array());
            }
        }
        r.content = scrub(std::move(r.content));
        return r;
    };
    return t;
}

ToolDef status_tool()
{
    ToolDef t;
    t.name         = "printer.status";
    t.title        = "Printer status";
    t.description  = "What a printer reached through the Elegoo account (host_type elegoo_cloud) is doing: online, state "
                     "(idle, printing, preheating, ...), progress, file, layers and the seconds left. Other connection "
                     "types return PRECONDITION_FAILED.";
    t.input_schema = {{"type", "object"}, {"required", {"name"}}, {"properties", {{"name", name_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext& ctx) {
        std::string serial;
        run_on_ui(
            [&] {
                Printer                    printer = find_printer(args["name"]);
                std::unique_ptr<PrintHost> host    = make_host(printer);
                const auto*                c       = cloud_host(*host);
                if (c == nullptr)
                    throw ToolError("PRECONDITION_FAILED", "printer.status covers printers reached through the Elegoo account only");
                serial = c->serial();
                return json();
            },
            ctx);
        ToolResult r;
        r.content = scrub(cloud_call([&](elegoo::CloudService& s) {
            const elegoo::CloudPrinter p = cloud_printer(s, serial);
            json                       j = p.online ? s.status(p.id) : json{{"state", "offline"}};
            j["online"]                  = p.online;
            return j;
        }));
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
    registry.add(slots_tool());
    registry.add(status_tool());
}

} // namespace Slic3r::AISlicer
