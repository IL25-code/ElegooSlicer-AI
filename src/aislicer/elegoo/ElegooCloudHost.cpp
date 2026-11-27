// SPDX-License-Identifier: AGPL-3.0-only
#include "ElegooCloudHost.hpp"

#include "ElegooCloud.hpp"

#include "../Cc2Lan.hpp"
#include "../PrinterLogic.hpp"
#include "CloudAccount.hpp"
#include "CloudService.hpp"
#include "../Registry.hpp"
#include "../Token.hpp"

#include <libslic3r/AppConfig.hpp>
#include <libslic3r/Config.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Utils.hpp>
#include <libslic3r_version.h>
#include <slic3r/GUI/GUI.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/GUI_Utils.hpp>
#include <slic3r/GUI/I18N.hpp>
#include <slic3r/GUI/MsgDialog.hpp>
#include <slic3r/GUI/NotificationManager.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/format.hpp>
#include <slic3r/Utils/Http.hpp>
#include <slic3r/Utils/PrintHost.hpp>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>

#include <wx/arrstr.h>
#include <wx/busycursor.h>
#include <wx/choicdlg.h>
#include <wx/string.h>
#include <wx/thread.h>
#include <wx/utils.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace Slic3r::AISlicer::elegoo {

using GUI::from_u8;

namespace {

// ElegooSlicer's version whose sign-in and cloud API AISlicer follows (ElegooSlicer 2d507e39,
// version.inc): the page and the API are made for it, so AISlicer names it, then itself
// (DECISIONS.md #24).
constexpr const char* elegooslicer_version = "1.5.3.5";

std::string os_name()
{
#if defined(_WIN32)
    return "Windows";
#elif defined(__APPLE__)
    return "macOS";
#else
    return "Linux";
#endif
}

std::atomic<CloudAccount*> account_ready{nullptr}; // set once the account exists

// SDK thread: the account signed in elsewhere.
void on_signed_out_elsewhere()
{
    try {
        if (CloudAccount* acc = account_ready.load(); acc != nullptr)
            acc->signed_out_elsewhere();
        GUI::wxGetApp().CallAfter([] {
            if (GUI::Plater* p = GUI::wxGetApp().plater(); p != nullptr)
                p->get_notification_manager()->push_notification(
                    _u8L("AISlicer was signed out of your Elegoo account because it signed in on another client, such as "
                         "ElegooSlicer. Sign in again in the printer's Connection dialog to print through the cloud."));
        });
    } catch (...) { // nothing may escape onto the SDK's thread
    }
}

std::unique_ptr<CloudAccount> make_account(std::shared_ptr<CloudService>& service)
{
    if (!wxIsMainThread())
        throw CloudError(2, "The Elegoo account is not set up yet; open the printer's Connection dialog first");
    const std::string region = cloud_region(GUI::wxGetApp().app_config->get("region"));
    SdkConfig         cfg;
    cfg.region       = region;
    cfg.ca_cert_path = (boost::filesystem::path(resources_dir()) / "cert" / "cacert.pem").string();
    cfg.user_agent   = std::string("ElegooSlicer/") + elegooslicer_version + " (" + os_name() + "; x86_64) AISlicer/" + SLIC3R_VERSION;
    cfg.rtm_log_path = data_dir() + "/aislicer/agora_rtm.log";
    cfg.on_signed_out_elsewhere = on_signed_out_elsewhere;
    service  = make_sdk_service(cfg);
    auto acc = std::make_unique<CloudAccount>(data_dir() + "/aislicer/elegoo_account.json", region, service);
    account_ready = acc.get(); // never reset: the account lives as long as the process
    return acc;
}

// The extended_info value as a flag ("1"), false when absent.
bool info_flag(const std::map<std::string, std::string>& info, const char* key)
{
    const auto it = info.find(key);
    return it != info.end() && it->second == "1";
}

// The plate's filaments with the project's colours and types, as printer.upload reads them.
std::vector<cc2::FilamentUse> plate_uses(int plate_index)
{
    GUI::Plater&             plater = *GUI::wxGetApp().plater();
    GUI::PartPlate*          plate  = plater.get_partplate_list().get_plate(plate_index);
    const DynamicPrintConfig cfg    = GUI::wxGetApp().preset_bundle->full_config();
    const auto*              colors = cfg.option<ConfigOptionStrings>("filament_colour");
    const auto*              types  = cfg.option<ConfigOptionStrings>("filament_type");
    std::vector<cc2::FilamentUse> uses;
    if (plate == nullptr)
        return uses;
    for (const int id : plate->get_extruders(true)) {
        const auto t = std::size_t(id - 1);
        uses.push_back({id - 1, colors != nullptr && t < colors->size() ? cc2::normalize_color(colors->get_at(t)) : "",
                        types != nullptr && t < types->size() ? types->get_at(t) : ""});
    }
    return uses;
}

} // namespace

namespace {
std::mutex                    account_mutex;
std::unique_ptr<CloudAccount> account_instance;
std::shared_ptr<CloudService> account_service;
} // namespace

CloudAccount& account()
{
    std::lock_guard<std::mutex> lock(account_mutex);
    if (!account_instance)
        account_instance = make_account(account_service);
    return *account_instance;
}

void shutdown()
{
    std::shared_ptr<CloudService> service;
    {
        std::lock_guard<std::mutex> lock(account_mutex);
        service = account_service;
    }
    if (service) // outside the lock: the SDK's threads may still run account code while they stop
        service->shutdown();
}

ElegooCloudHost::ElegooCloudHost(DynamicPrintConfig* config) : m_serial(config->opt_string("print_host"))
{
    add_secret(m_serial);
    if (wxIsMainThread()) {
        try {
            account(); // made here, on the UI thread, before an upload thread needs it
        } catch (const std::exception& e) { // reported again by the first call that needs it
            BOOST_LOG_TRIVIAL(error) << "AISlicer: Elegoo account: " << scrub(std::string(e.what()));
        }
    }
}

std::string ElegooCloudHost::webui_url()
{
    return "file:///" + boost::filesystem::path(resources_dir() + "/web/aislicer/elegoo_cloud.html").generic_string();
}

bool ElegooCloudHost::is_logged_in() const
{
    try {
        return account().signed_in();
    } catch (const std::exception&) {
        return false;
    }
}

void ElegooCloudHost::log_out() const
{
    wxBusyCursor wait;
    try {
        account().sign_out();
    } catch (const std::exception& e) {
        GUI::show_error(nullptr, scrub(std::string(e.what())));
    }
}

bool ElegooCloudHost::test(wxString& msg) const
{
    try {
        const std::vector<CloudPrinter> list    = account().session().printers();
        const CloudPrinter&             printer = find_printer(list, m_serial);
        if (!printer.online) {
            // TRN %1% is the printer's name in the Elegoo account.
            msg = GUI::format_wxstr(_L("\"%1%\" is bound to your Elegoo account but is offline."), cc2::printer_text(printer.name));
            return false;
        }
        return true;
    } catch (const CloudError& e) {
        msg = from_u8(error_text(e));
    } catch (const std::exception& e) {
        msg = from_u8(scrub(std::string(e.what())));
    }
    return false;
}

wxString ElegooCloudHost::get_test_ok_msg() const { return _L("AISlicer reaches the printer through your Elegoo account."); }

wxString ElegooCloudHost::get_test_failed_msg(wxString& msg) const
{
    // TRN %1% is the reason, such as "The printer is offline in the Elegoo cloud".
    return GUI::format_wxstr(_L("Could not reach the printer through your Elegoo account: %1%"), msg);
}

bool ElegooCloudHost::upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn) const
{
    CloudJob job;
    job.serial                = m_serial;
    job.local_path            = upload_data.source_path.string();
    job.name                  = upload_data.upload_path.filename().string();
    job.start                 = upload_data.post_action == PrintHostPostUploadAction::StartPrint;
    const auto& info          = upload_data.extended_info;
    const auto  bed           = info.find("bedType");
    job.options.smooth_plate  = bed != info.end() && bed->second != std::to_string(int(btPTE));
    job.options.timelapse     = info_flag(info, "timeLapse");
    job.options.bed_leveling  = info_flag(info, "heatedBedLeveling");
    if (const auto map = info.find("slot_map"); map != info.end())
        job.options.slot_map = json::parse(map->second, nullptr, false);
    try {
        run_job(account().session(), job, [&](int pct) {
            const std::string none;
            bool              cancel = false;
            progress_fn(Http::Progress(0, 0, 100, std::size_t(std::clamp(pct, 0, 100)), none), cancel);
            return !cancel;
        });
        return true;
    } catch (const CloudError& e) {
        error_fn(from_u8(error_text(e)));
    } catch (const std::exception& e) {
        error_fn(from_u8(scrub(std::string(e.what()))));
    }
    return false;
}

bool ElegooCloudHost::login(wxWindow* parent, wxString& msg)
{
    try {
        if (account().signed_in())
            return false; // signed in already: the test's own message stands
    } catch (const CloudError& e) {
        msg = from_u8(error_text(e));
        return false;
    }
    if (sign_in_dialog(parent, msg))
        return true;
    if (msg.empty())
        msg = _L("You are not signed in to an Elegoo account.");
    return false;
}

std::string ElegooCloudHost::browse(wxWindow* parent)
{
    std::vector<CloudPrinter> list;
    try {
        if (!account().signed_in()) {
            wxString msg;
            if (!sign_in_dialog(parent, msg)) {
                if (!msg.empty())
                    GUI::show_error(parent, msg);
                return {};
            }
        }
        wxBusyCursor wait;
        list = account().session().printers();
    } catch (const CloudError& e) {
        GUI::show_error(parent, from_u8(error_text(e)));
        return {};
    }
    if (list.empty()) {
        GUI::show_info(parent, _L("No printer is bound to your Elegoo account. Bind the printer in the Elegoo app first."), _L("Elegoo account"));
        return {};
    }
    wxArrayString choices;
    for (const CloudPrinter& p : list)
        // TRN A printer of the Elegoo account: %1% its name, %2% its model, %3% "online" or "offline".
        choices.Add(GUI::format_wxstr(_L("%1% (%2%), %3%"), cc2::printer_text(p.name), cc2::printer_text(p.model),
                                      p.online ? _L("online") : _L("offline")));
    wxSingleChoiceDialog dialog(parent, _L("Select a printer of your Elegoo account"), _L("Elegoo account"), choices);
    if (dialog.ShowModal() != wxID_OK || dialog.GetSelection() < 0)
        return {};
    return list[std::size_t(dialog.GetSelection())].serial;
}

bool ElegooCloudHost::prepare_send(wxWindow* parent, PrintHostUpload& upload_data, int plate_index) const
{
    GUI::Plater& plater = *GUI::wxGetApp().plater();
    if (GUI::PartPlate* plate = plater.get_partplate_list().get_plate(plate_index); plate != nullptr)
        upload_data.extended_info.emplace("bedType", std::to_string(int(plate->get_bed_type(true))));
    if (upload_data.post_action != PrintHostPostUploadAction::StartPrint)
        return true;
    const std::vector<cc2::FilamentUse> uses = plate_uses(plate_index);
    json                                map;
    std::string                         printer_name;
    try {
        wxBusyCursor                    wait;
        CloudService&                   service = account().session();
        const std::vector<CloudPrinter> list    = service.printers();
        const CloudPrinter&             printer = find_printer(list, m_serial);
        printer_name                            = cc2::printer_text(printer.name);
        map                                     = slot_map(service.trays(printer.id), uses, json());
    } catch (const CloudError& e) {
        GUI::show_error(parent, from_u8(error_text(e)));
        return false;
    } catch (const std::exception& e) { // ToolError: the printer is not bound, or no tray matches a filament
        GUI::show_error(parent, from_u8(scrub(std::string(e.what()))));
        return false;
    }
    if (map.is_null())
        return true; // no CANVAS: the printer prints with what is loaded
    // TRN %1% is the printer's name in the Elegoo account.
    wxString q = GUI::format_wxstr(_L("Print on \"%1%\" with these CANVAS trays?"), printer_name) + "\n";
    for (const json& e : map) {
        const int t   = e["t"].get<int>();
        auto      use = std::find_if(uses.begin(), uses.end(), [t](const cc2::FilamentUse& u) { return u.t == t; });
        q += "\n" + GUI::format_wxstr(_L("Filament %1% (%2%) from CANVAS %3%, tray %4%"), t + 1,
                                      use != uses.end() ? use->type + " " + use->color : std::string(), e["canvas_id"].get<int>() + 1,
                                      e["tray_id"].get<int>() + 1);
    }
    GUI::MessageDialog dialog(parent, q, _L("Elegoo account"), wxICON_QUESTION | wxYES_NO);
    if (dialog.ShowModal() != wxID_YES)
        return false;
    upload_data.extended_info["slot_map"] = map.dump();
    return true;
}

} // namespace Slic3r::AISlicer::elegoo
