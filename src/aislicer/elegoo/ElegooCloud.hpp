// SPDX-License-Identifier: AGPL-3.0-only
// The app's Elegoo account: the SDK service, the session, the sign-in dialog (docs/plan/
// 02-architecture.md §6 "Elegoo cloud"). Built into libslic3r_gui.
#pragma once

#include "CloudAccount.hpp"
#include "CloudService.hpp"

#include <functional>
#include <memory>
#include <string>

class wxString;
class wxWindow;

namespace Slic3r::AISlicer::elegoo {

struct SdkConfig
{
    std::string region, ca_cert_path, user_agent, rtm_log_path;
    // Called on an SDK thread when the account signed in elsewhere (ElegooSlicer, another AISlicer)
    // and the session is gone. Must not throw.
    std::function<void()> on_signed_out_elsewhere;
};

// False in a build without the elegoo-link SDK (AISLICER_ELEGOO_CLOUD off).
bool built_with_sdk();
// The SDK as a CloudService; once per process. Without the SDK, a service whose calls all fail.
std::shared_ptr<CloudService> make_sdk_service(const SdkConfig& config);

// The app's account, made on the first call, which must come from the UI thread (the printer host
// does so when it is created). Later calls may come from any thread.
CloudAccount& account();
// Stops the SDK if it was started. AISlicer::stop() calls it from GUI_App::OnExit.
void shutdown();

// UI thread. Opens Elegoo's sign-in page and starts a session with what it returns. False with
// `error` set when the person closed it or the sign-in failed.
bool sign_in_dialog(wxWindow* parent, wxString& error);

} // namespace Slic3r::AISlicer::elegoo
