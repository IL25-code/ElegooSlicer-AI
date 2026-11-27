// SPDX-License-Identifier: AGPL-3.0-only
// Elegoo account printing (docs/plan/DECISIONS.md #24, 02-architecture.md §6 "Elegoo cloud").
//
// CloudService is the part of Elegoo's elegoo-link SDK AISlicer uses, behind an interface so the
// account, upload and start logic is tested against a fake (tests/aislicer/test_elegoo_cloud.cpp)
// and builds without the SDK. SdkCloudService.cpp implements it with the SDK.
#pragma once

#include "../Cc2Lan.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace Slic3r::AISlicer::elegoo {

using json = nlohmann::json;

// What the sign-in page hands over and the token refresh returns. Times are epoch milliseconds.
struct Credential
{
    std::string  user_id, access_token, refresh_token;
    std::int64_t access_expires_ms = 0, refresh_expires_ms = 0;
    bool         empty() const { return user_id.empty() || access_token.empty(); }
};

// A printer bound to the account.
struct CloudPrinter
{
    std::string id;     // the SDK's printer id
    std::string serial; // the printer's serial number: what a printer preset's print_host holds
    std::string name, model;
    bool        online = false;
};

struct StartOptions
{
    std::string file; // the name on the printer
    bool        smooth_plate = false;
    bool        timelapse    = false;
    bool        bed_leveling = false;
    json        slot_map; // [{t, canvas_id, tray_id}], or null without a CANVAS
};

// A failed SDK call: its ELINK_ERROR_CODE and message. Messages may name tokens or serial numbers,
// so they are scrubbed before they reach a tool result or a log line.
class CloudError : public std::runtime_error
{
public:
    CloudError(int code, const std::string& message) : std::runtime_error(message), m_code(code) {}
    int code() const { return m_code; }

    // Codes of the SDK's ELINK_ERROR_CODE (include/types/base.h) that callers act on, and not_built
    // for an AISlicer built without the SDK.
    static constexpr int not_built = -1, cancelled = 5, invalid_token = 202, printer_not_found = 1000, missing_bed_leveling = 1010,
                         printer_offline = 1012, unauthorized = 2050;

private:
    int m_code;
};

// One instance per process (the SDK is a singleton). Calls block on the network; never call them on
// the UI thread. Every method throws CloudError.
class CloudService
{
public:
    virtual ~CloudService() = default;

    virtual void       sign_in(const Credential& credential) = 0; // starts the session with these tokens
    virtual Credential refresh(const Credential& credential) = 0; // new tokens for the session
    virtual void       sign_out()                            = 0; // ends the session on Elegoo's side too

    virtual std::vector<CloudPrinter> printers() = 0;
    // The CANVAS trays; empty when no CANVAS is connected.
    virtual std::vector<cc2::Tray> trays(const std::string& printer_id) = 0;
    // The filaments a file on the printer uses (its colour map).
    virtual std::vector<cc2::FilamentUse> file_uses(const std::string& printer_id, const std::string& file) = 0;
    // {state, progress_pct, file, layer, total_layers, remaining_s}: a summary the agent may see.
    virtual json status(const std::string& printer_id) = 0;

    // Uploads to the printer's local storage under `name`. `progress` gets 0..100 and returns false to
    // cancel (CloudError `cancelled` then).
    virtual void upload(const std::string& printer_id, const std::string& local_path, const std::string& name,
                        const std::function<bool(int)>& progress)                     = 0;
    virtual void start(const std::string& printer_id, const StartOptions& options) = 0;

    // Stops the SDK's threads while the app can still run them down; calls after it fail.
    virtual void shutdown() {}

    // Called when the account signed in elsewhere (ElegooSlicer, another AISlicer) and the session is
    // gone. Set once before the first call; runs on an SDK thread.
    std::function<void()> on_signed_out_elsewhere;
};

} // namespace Slic3r::AISlicer::elegoo
