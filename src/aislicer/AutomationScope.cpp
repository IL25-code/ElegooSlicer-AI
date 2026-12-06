// SPDX-License-Identifier: AGPL-3.0-only
#include "AutomationScope.hpp"

#include "PromptPolicy.hpp"
#include "Registry.hpp"

#include <memory>
#include <chrono>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/I18N.hpp>
#include <slic3r/GUI/MainFrame.hpp>
#include <slic3r/GUI/MsgDialog.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/log/trivial.hpp>

#include <wx/dialog.h>
#include <wx/dirdlg.h>
#include <wx/filedlg.h>
#include <wx/html/htmlwin.h>
#include <wx/modalhook.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/window.h>

#include <atomic>
#include <mutex>
#include <string>
#include <utility>

namespace Slic3r::AISlicer {

namespace {

const char* const CONFIRM_DIALOG_NAME = "aislicer_confirm";

CallContext*      g_current = nullptr; // UI thread only
std::atomic<bool> g_hold{false};
std::atomic<int>  g_answered{0};
std::atomic<int>  g_shown{0};
std::mutex        g_background_mutex;
json              g_background = json::array();

std::string utf8(const wxString& s) { return s.ToUTF8().data(); }

// Orca's MsgDialog keeps neither its text nor its style: read them from its child windows.
void scan_children(wxWindow* w, DialogInfo& info)
{
    for (wxWindow* child : w->GetChildren()) {
        switch (child->GetId()) {
        case wxID_YES: info.yes = true; break;
        case wxID_NO: info.no = true; break;
        case wxID_OK: info.ok = true; break;
        case wxID_CANCEL: info.cancel = true; break;
        default: break;
        }
        std::string text;
        if (auto* html = dynamic_cast<wxHtmlWindow*>(child))
            text = utf8(html->ToText());
        else if (auto* label = dynamic_cast<wxStaticText*>(child))
            text = utf8(label->GetLabel());
        if (!text.empty() && info.message.size() < 2000)
            info.message += (info.message.empty() ? "" : "\n") + text;
        scan_children(child, info);
    }
}

DialogInfo describe(wxDialog* dialog)
{
    DialogInfo info;
    info.title = utf8(dialog->GetTitle());
    if (auto* file = dynamic_cast<wxFileDialogBase*>(dialog)) {
        info.kind  = DialogKind::File;
        info.title = utf8(file->GetMessage());
    } else if (auto* dir = dynamic_cast<wxDirDialogBase*>(dialog)) {
        info.kind  = DialogKind::File;
        info.title = utf8(dir->GetMessage());
    } else if (auto* msg = dynamic_cast<wxMessageDialogBase*>(dialog)) {
        info.kind       = DialogKind::Message;
        info.message    = utf8(msg->GetMessage());
        const long s    = msg->GetMessageDialogStyle();
        info.yes        = (s & wxYES) != 0;
        info.no         = (s & wxNO) != 0;
        info.cancel     = (s & wxCANCEL) != 0;
        info.ok         = (s & wxOK) != 0 || !(info.yes || info.no);
        info.error_icon = (s & wxICON_ERROR) != 0;
    } else {
        info.kind = DialogKind::Message;
        scan_children(dialog, info);
        info.error_icon = boost::to_lower_copy(info.title).find("error") != std::string::npos;
    }
    return info;
}

int wx_id(Answer a)
{
    switch (a) {
    case Answer::Yes: return wxID_YES;
    case Answer::No: return wxID_NO;
    case Answer::Ok: return wxID_OK;
    default: return wxID_CANCEL;
    }
}

class PromptHook : public wxModalDialogHook
{
protected:
    int Enter(wxDialog* dialog) override
    {
        if (dialog->GetName() == CONFIRM_DIALOG_NAME)
            return wxID_NONE;
        if (g_current == nullptr && !g_hold.load()) {
            ++g_shown;
            return wxID_NONE;
        }
        const PromptDecision d = decide(describe(dialog));
        ++g_answered;
        BOOST_LOG_TRIVIAL(info) << "AISlicer MCP: answered a dialog: " << d.diagnostic.dump();
        if (g_current != nullptr)
            g_current->diagnostics.push_back(d.diagnostic);
        else {
            std::lock_guard<std::mutex> lock(g_background_mutex);
            g_background.push_back(d.diagnostic);
        }
        return wx_id(d.answer);
    }
};

PromptHook g_hook;
bool       g_installed = false;

} // namespace

struct AutomationScope::Snapshot
{
    explicit Snapshot(const std::string& name) : snapshot(GUI::wxGetApp().plater(), name) {}
    GUI::Plater::TakeSnapshot snapshot;
};

AutomationScope::AutomationScope(CallContext& ctx, const std::string& snapshot_tool) : m_prev(g_current)
{
    g_current = &ctx;
    if (!snapshot_tool.empty() && GUI::wxGetApp().plater() != nullptr)
        m_snapshot = std::make_unique<Snapshot>("AI: " + snapshot_tool);
}

AutomationScope::~AutomationScope()
{
    m_snapshot.reset(); // ends the snapshot while the scope still answers dialogs
    g_current = m_prev;
}

void install_prompt_hook()
{
    if (!g_installed) {
        g_hook.Register();
        g_installed = true;
    }
}

void remove_prompt_hook()
{
    if (g_installed) {
        g_hook.Unregister();
        g_installed = false;
    }
}

void set_background_hold(bool held) { g_hold.store(held); }

json take_background_diagnostics()
{
    std::lock_guard<std::mutex> lock(g_background_mutex);
    return std::exchange(g_background, json::array());
}

DialogCounts dialog_counts() { return {g_answered.load(), g_shown.load()}; }

bool confirm_with_human(const wxString& title, const wxString& message, std::chrono::seconds timeout)
{
    GUI::MessageDialog dlg(GUI::wxGetApp().mainframe, message, title, wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
    dlg.SetName(CONFIRM_DIALOG_NAME);
    // MsgDialog focuses Yes whatever wxNO_DEFAULT says; a stray Enter or Space must not accept.
    if (wxWindow* no = dlg.FindWindow(wxID_NO))
        no->SetFocus();
    wxTimer decline;
    decline.Bind(wxEVT_TIMER, [&dlg](wxTimerEvent&) { dlg.EndModal(wxID_NO); });
    decline.StartOnce(int(std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count()));
    const bool yes = dlg.ShowModal() == wxID_YES;
    decline.Stop();
    BOOST_LOG_TRIVIAL(info) << "AISlicer MCP: human confirmation " << (yes ? "given" : "refused") << ": " << message.ToUTF8().data();
    return yes;
}

} // namespace Slic3r::AISlicer
