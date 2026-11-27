// SPDX-License-Identifier: AGPL-3.0-only
// The "Elegoo account (cloud)" connection type (host_type elegoo_cloud): a printer bound to the
// signed-in Elegoo account, named by its serial number in print_host. Uploads go to Elegoo's storage
// and the printer downloads them; a start is sent over Agora RTM (docs/plan/02-architecture.md §6).
#pragma once

#include <slic3r/Utils/PrintHost.hpp>

#include <string>

class wxString;
class wxWindow;

namespace Slic3r {

class DynamicPrintConfig;

namespace AISlicer::elegoo {

class ElegooCloudHost : public PrintHost
{
public:
    explicit ElegooCloudHost(DynamicPrintConfig* config);

    const char*                get_name() const override { return "ElegooCloud"; }
    bool                       test(wxString& msg) const override;
    wxString                   get_test_ok_msg() const override;
    wxString                   get_test_failed_msg(wxString& msg) const override;
    bool                       upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool                       has_auto_discovery() const override { return true; } // Browse lists the account's printers
    bool                       can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string                get_host() const override { return m_serial; }
    bool                       is_cloud() const override { return true; }
    bool                       is_logged_in() const override;
    void                       log_out() const override;

    const std::string& serial() const { return m_serial; }

    // The page the printer's device tab shows.
    static std::string webui_url();

    // PhysicalPrinterDialog hooks (UI thread). Login/Test: the sign-in dialog when no session is open.
    static bool login(wxWindow* parent, wxString& msg);
    // Browse: the account's printers; the serial number of the chosen one, empty when none was chosen.
    static std::string browse(wxWindow* parent);
    // Plater::send_gcode_legacy hook (UI thread): the plate's bed type and, for Upload and Print, the
    // CANVAS mapping, shown to the person, into upload_data.extended_info. False when they cancel or
    // no tray matches.
    bool prepare_send(wxWindow* parent, PrintHostUpload& upload_data, int plate_index) const;

private:
    std::string m_serial;
};

} // namespace AISlicer::elegoo
} // namespace Slic3r
