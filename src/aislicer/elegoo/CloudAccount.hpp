// SPDX-License-Identifier: AGPL-3.0-only
// The Elegoo account session and the steps of a cloud print that need no GUI (docs/plan/
// 02-architecture.md §6 "Elegoo cloud").
//
// The tokens live only in an owner-only file (write_private_file, as the MCP token) and in memory;
// every token and the user id are registered with add_secret, so scrub() and the log scrubber mask
// them. Nothing here hands them to a tool.
#pragma once

#include "../Cc2Lan.hpp"
#include "CloudService.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Slic3r::AISlicer::elegoo {

// Epoch milliseconds from a time the sign-in page or the refresh API gave in seconds or
// milliseconds (values below 10^11 are seconds); 0 stays 0 (unknown).
std::int64_t to_epoch_ms(std::int64_t value);

// The credential in the sign-in page's report.userInfo params (userId, accessToken, refreshToken,
// accessTokenExpireTime, refreshTokenExpireTime). Throws CloudError when the user id or access token
// is missing.
Credential credential_from_page(const json& params);

// ElegooSlicer's rule (UserNetworkManager.cpp): refresh once half the access token's lifetime since
// the last refresh has passed, or it has expired. Without an expiry, after an hour.
bool refresh_due(const Credential& credential, std::int64_t refreshed_ms, std::int64_t now_ms);

std::int64_t now_ms();

// "CN" for the China region of the app's region setting ("China", "CHN"), else "US" (global):
// the two Elegoo clouds.
std::string cloud_region(const std::string& app_region);
// The cloud API and the sign-in page of a cloud_region.
std::string api_url(const std::string& region);
std::string sign_in_url(const std::string& region);

// True for an https URL whose host is nexprint.com, nexprint.cn, elegoo.com or elegoo.cn or one of
// their subdomains (matched on a label boundary: not "evilnexprint.com"): the only pages whose
// account data the sign-in takes (the page starts on www.nexprint.com and hands the data over from
// account.elegoo.com).
bool is_sign_in_site(const std::string& url);
// "scheme://host" of a URL, without user info, port, path or query: what the sign-in logs of a page.
std::string url_origin(const std::string& url);
// A message the sign-in page posted, as a JSON object: the text parsed, or, when it is a JSON string
// (a page that encoded its message twice), that string parsed. Null for anything else.
json page_message(const std::string& raw);

class CloudAccount
{
public:
    // `file`: where the session is kept. `region`: the cloud_region the service talks to; a stored
    // session of another region is not used.
    CloudAccount(std::string file, std::string region, std::shared_ptr<CloudService> service);

    // Starts a session with the tokens the sign-in page gave and stores them.
    void sign_in(const Credential& credential);
    // Ends the session here and on Elegoo's side, and deletes the stored tokens.
    void sign_out();
    // Drops the session after the account signed in elsewhere, without contacting Elegoo. Takes no
    // lock (it runs on an SDK thread that a call in progress may wait for): the next session()
    // forgets the stored tokens.
    void signed_out_elsewhere();

    // True while a session is open or a stored one can be resumed. Waits for no network call.
    bool signed_in();
    // True after signed_out_elsewhere, until the next sign_in.
    bool lost_to_other_client() const;
    const std::string& region() const { return m_region; }

    // The service with a fresh session: resumes the stored one if needed and refreshes the tokens
    // when due. Throws CloudError `unauthorized` when no session can be had.
    CloudService& session();

private:
    void resume_locked();
    void refresh_locked();
    void save_locked() const;
    void forget_locked();

    const std::string             m_file, m_region;
    std::shared_ptr<CloudService> m_service;
    mutable std::mutex            m_mutex; // held across the service calls of session(), sign_in, sign_out
    Credential                    m_credential;
    std::int64_t                  m_refreshed_ms = 0;
    std::atomic<bool>             m_open{false};      // the service has the credential
    std::atomic<bool>             m_elsewhere{false}; // signed in on another client since
};

// The bound printer whose serial number is `serial` (letters compared case-insensitively). Throws
// ToolError NOT_FOUND naming the printers there are.
const CloudPrinter& find_printer(const std::vector<CloudPrinter>& printers, const std::string& serial);

// [{t, canvas_id, tray_id}] for the uses, or null when no CANVAS is connected; `given` is the
// agent's slot_map or null (cc2::check_slot_map / cc2::auto_slot_map rules).
json slot_map(const std::vector<cc2::Tray>& trays, const std::vector<cc2::FilamentUse>& uses, const json& given);

struct CloudJob
{
    std::string  serial, local_path, name;
    bool         start = false; // only when the person agreed: callers ask first
    StartOptions options;       // options.file is set to `name`
};
// Uploads, then starts when job.start. Throws ToolError: NOT_FOUND (printer), PRECONDITION_FAILED
// (offline, not signed in), CANCELLED, INTERNAL (the cloud refused), with scrubbed messages. A
// failed start after a good upload says that the file is on the printer.
void run_job(CloudService& service, CloudJob job, const std::function<bool(int)>& progress);

// A scrubbed message for a failed cloud call.
std::string error_text(const CloudError& error);

} // namespace Slic3r::AISlicer::elegoo
