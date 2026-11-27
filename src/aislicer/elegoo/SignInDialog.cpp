// SPDX-License-Identifier: AGPL-3.0-only
// The Elegoo sign-in: Elegoo's slicer sign-in page in a web view, with the handshake ElegooSlicer's
// UserLoginView does (ElegooSlicer 2d507e39, src/slic3r/GUI/Elegoo/UserLoginView.cpp and
// src/slic3r/Utils/WebviewIPCManager.cpp, AGPL-3.0). The page sends requests through
// window.wx.postMessage as {id, method, params, type: "request"} and gets answers through
// HandleStudio({id, method, type: "response", code, message, data}) and events through
// HandleStudio({method, type: "event", data}). report.ready gets the device id; report.userInfo
// carries the tokens. Page messages are never logged: report.userInfo holds the tokens.
#include "ElegooCloud.hpp"

#include "../Cc2Lan.hpp"
#include "../PrinterLogic.hpp"
#include "CloudAccount.hpp"
#include "CloudService.hpp"
#include "../Token.hpp"

#include <libslic3r/AppConfig.hpp>
#include <libslic3r/Utils.hpp>
#include <libslic3r_version.h>
#include <slic3r/GUI/GUI.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/I18N.hpp>
#include <slic3r/GUI/format.hpp>
#include <slic3r/GUI/Widgets/WebView.hpp>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

#include <wx/dialog.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/toplevel.h>
#include <wx/utils.h>
#include <wx/weakref.h>
#include <wx/webview.h>

#include <algorithm>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace Slic3r::AISlicer::elegoo {

using GUI::from_u8;
using GUI::into_u8;

namespace {

// A random id kept in the owner-only folder, sent to the page as ElegooSlicer sends its machine id.
std::string device_id()
{
    const std::string file = data_dir() + "/aislicer/elegoo_device_id";
    try {
        if (const std::optional<std::string> id = read_private_file(file); id && id->size() == 32)
            return *id;
        std::string id = boost::uuids::to_string(boost::uuids::random_generator()());
        id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
        write_private_file(file, id);
        return id;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "AISlicer: Elegoo device id: " << e.what();
        return std::string(32, '0');
    }
}

// The page's language and region parameters, as ElegooSlicer derives them (PrinterNetwork.cpp).
std::string page_language()
{
    std::string code = GUI::wxGetApp().current_language_code_safe().ToStdString(); // "en_GB", "zh_CN"
    std::replace(code.begin(), code.end(), '_', '-');
    if (boost::algorithm::istarts_with(code, "zh"))
        return boost::algorithm::iequals(code, "zh-TW") ? "zh-TW" : "zh-CN";
    return boost::algorithm::to_lower_copy(code.substr(0, code.find('-')));
}

std::string page_region()
{
    const std::string r = boost::algorithm::to_upper_copy(GUI::wxGetApp().app_config->get("region"));
    if (r == "CHN" || r == "CHINA")
        return "CN";
    if (r == "USA" || r == "NORTH AMERICA")
        return "US";
    if (r == "EUROPE")
        return "GB";
    if (r == "ASIA-PACIFIC")
        return "JP";
    return "other";
}

class SignInDialog : public wxDialog
{
public:
    explicit SignInDialog(wxWindow* parent)
        : wxDialog(parent, wxID_ANY, _L("Sign in to your Elegoo account"), wxDefaultPosition, wxDefaultSize,
                   wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    {
        const bool        dark   = GUI::wxGetApp().dark_mode();
        const std::string region = account().region(); // made already: sign_in_dialog checks
        m_url = sign_in_url(region) + "?language=" + page_language() + "&region=" + page_region() + "&theme=" + (dark ? "dark" : "light") +
                "&deviceId=" + device_id();

        auto* sizer = new wxBoxSizer(wxVERTICAL);
        m_note      = new wxStaticText(this, wxID_ANY,
                                       _L("AISlicer signs in on ElegooSlicer's sign-in page, so Elegoo sees it as ElegooSlicer. Your account "
                                          "allows one cloud session at a time: signing in here may sign out ElegooSlicer, and signing in "
                                          "there signs out AISlicer."));
        m_note->Wrap(FromDIP(480));
        sizer->Add(m_note, 0, wxEXPAND | wxALL, FromDIP(8));

        m_browser = WebView::CreateWebView(this, wxString());
        if (m_browser == nullptr) {
            m_error = _L("The web view to sign in cannot be created.");
            sizer->AddStretchSpacer();
        } else {
            const std::string agent = std::string("ElegooSlicer/1.5.3.5 (") + (dark ? "dark" : "light") + ") Mozilla/5.0 " +
#if defined(_WIN32)
                                      "(Windows NT 10.0; Win64; x64)"
#elif defined(__APPLE__)
                                      "(Macintosh; Intel Mac OS X 10_15_7)"
#else
                                      "(X11; Linux x86_64)"
#endif
                                      + " AISlicer/" + SLIC3R_VERSION;
            m_browser->SetUserAgent(agent);
            m_browser->SetMinSize(FromDIP(wxSize(496, 660)));
            m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &SignInDialog::on_message, this);
            sizer->Add(m_browser, 1, wxEXPAND);
            m_browser->LoadURL(from_u8(m_url));
        }
        SetSizerAndFit(sizer);
        CenterOnParent();
    }

    const wxString& error() const { return m_error; }

private:
    // The page's messages are untrusted: anything malformed is dropped, and nothing thrown leaves the
    // handler.
    void on_message(wxWebViewEvent& event)
    {
        const wxString url = event.GetURL().empty() ? m_browser->GetCurrentURL() : event.GetURL();
        try {
            handle(into_u8(event.GetString()), into_u8(url));
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "AISlicer: Elegoo sign-in: a page message failed: " << scrub(std::string(e.what()));
        }
    }

    static std::string text(const json& j, const char* key)
    {
        const auto it = j.find(key);
        return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
    }

    // Logs name the method, the type and the page's scheme and host only: params and the full URL
    // carry tokens and the device id.
    void handle(const std::string& raw, const std::string& page_url)
    {
        const std::string origin = url_origin(page_url);
        const json        msg    = raw.size() > max_private_file ? json() : page_message(raw);
        if (msg.is_null()) {
            BOOST_LOG_TRIVIAL(info) << "AISlicer: Elegoo sign-in: ignored a page message that is not a JSON object, from " << origin;
            return;
        }
        const std::string type   = msg.contains("type") ? cc2::printer_text(text(msg, "type")) : std::string("request");
        const std::string method = cc2::printer_text(text(msg, "method"));
        BOOST_LOG_TRIVIAL(info) << "AISlicer: Elegoo sign-in: page message method=" << method << " type=" << type << " from " << origin;
        if (type != "request")
            return;
        const json id     = msg.contains("id") ? msg["id"] : json();
        const json params = msg.contains("params") && msg["params"].is_object() ? msg["params"] : json::object();
        if (method == "report.ready") {
            respond(id, method, 0, json::object());
            send({{"method", "client.setDeviceId"}, {"type", "event"}, {"data", {{"deviceId", device_id()}}}});
        } else if (method == "report.userInfo") {
            const bool trusted = is_sign_in_site(page_url);
            BOOST_LOG_TRIVIAL(info) << "AISlicer: Elegoo sign-in: account data from " << origin << (trusted ? " taken" : " refused");
            if (trusted) {
                on_user_info(id, method, params);
            } else {
                respond(id, method, -1, json::object());
                // TRN %1% is a web address such as https://example.com.
                show_error(GUI::format_wxstr(_L("AISlicer did not take the account data: the page (%1%) is not Elegoo's sign-in site."), origin));
            }
        } else if (method == "report.websiteOpen") {
            // Links the page opens go to the browser, https only.
            const std::string url = text(params, "url");
            if (boost::algorithm::istarts_with(url, "https://"))
                wxLaunchDefaultBrowser(from_u8(url));
            respond(id, method, 0, json::object());
        } else if (method == "reload") {
            m_browser->LoadURL(from_u8(m_url));
            respond(id, method, 0, json::object());
        } else if (method == "isLoading") {
            respond(id, method, 0, {{"isLoading", m_browser->IsBusy()}});
        } else {
            BOOST_LOG_TRIVIAL(info) << "AISlicer: Elegoo sign-in: unhandled page method " << method;
            respond(id, method, -1, json::object());
        }
    }

    void on_user_info(const json& id, const std::string& method, const json& params)
    {
        Credential credential;
        try {
            credential = credential_from_page(params);
        } catch (const CloudError& e) {
            BOOST_LOG_TRIVIAL(warning) << "AISlicer: Elegoo sign-in: the account data was refused: " << error_text(e);
            respond(id, method, -1, json::object());
            show_error(from_u8(error_text(e)));
            return;
        }
        respond(id, method, 0, json::object());
        if (m_busy)
            return;
        m_busy = true;
        m_note->SetLabel(_L("Signing in…"));
        // Starting the session talks to Elegoo's servers; the dialog stays responsive meanwhile.
        // The weak reference is made, read and dropped on the UI thread only.
        auto self = std::make_shared<wxWeakRef<SignInDialog>>(this);
        std::thread([self = std::move(self), credential]() mutable {
            wxString error;
            try {
                account().sign_in(credential);
            } catch (const CloudError& e) {
                error = from_u8(error_text(e));
            } catch (const std::exception& e) {
                error = from_u8(scrub(std::string(e.what())));
            }
            if (!error.empty())
                BOOST_LOG_TRIVIAL(warning) << "AISlicer: Elegoo sign-in failed: " << into_u8(error);
            GUI::wxGetApp().CallAfter([self = std::move(self), error] {
                SignInDialog* dialog = self->get();
                if (dialog == nullptr)
                    return;
                dialog->m_busy = false;
                if (error.empty())
                    dialog->EndModal(wxID_OK);
                else
                    dialog->show_error(error);
            });
        }).detach();
    }

    void show_error(const wxString& error)
    {
        m_error = error;
        m_note->SetLabel(error);
        m_note->Wrap(FromDIP(480));
        // The dialog grows to the wrapped text, so the whole message shows.
        GetSizer()->SetSizeHints(this);
        Layout();
    }

    // A request without an id gets no answer: the page cannot match one.
    void respond(const json& id, const std::string& method, int code, const json& data)
    {
        if (id.is_null())
            return;
        send({{"id", id}, {"method", method}, {"type", "response"}, {"code", code}, {"message", code == 0 ? "success" : "error"}, {"data", data}});
    }

    void send(const json& message) { WebView::RunScript(m_browser, from_u8("HandleStudio(" + message.dump() + ")")); }

    wxWebView*    m_browser = nullptr;
    wxStaticText* m_note    = nullptr;
    std::string   m_url;
    wxString      m_error;
    bool          m_busy = false;
};

} // namespace

bool sign_in_dialog(wxWindow* parent, wxString& error)
{
    if (!built_with_sdk()) {
        error = _L("This AISlicer was built without Elegoo cloud support.");
        return false;
    }
    try {
        account(); // throws when the account cannot be set up
    } catch (const CloudError& e) {
        error = from_u8(error_text(e));
        return false;
    }
    SignInDialog dialog(parent);
    const bool   ok = dialog.ShowModal() == wxID_OK;
    error           = ok ? wxString() : dialog.error();
    return ok;
}

} // namespace Slic3r::AISlicer::elegoo
