// SPDX-License-Identifier: AGPL-3.0-only
#include "CloudAccount.hpp"

#include "../Cc2Lan.hpp"
#include "CloudService.hpp"
#include "../PrinterLogic.hpp"
#include "../Registry.hpp"
#include "../Token.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer::elegoo {

std::int64_t to_epoch_ms(std::int64_t value)
{
    if (value <= 0)
        return 0;
    return value < 100'000'000'000LL ? value * 1000 : value;
}

namespace {

std::int64_t json_int64(const json& j, const char* key)
{
    const auto it = j.find(key);
    if (it == j.end())
        return 0;
    if (it->is_number_integer())
        return it->get<std::int64_t>();
    if (it->is_string()) { // some pages send numbers as text
        try {
            return std::stoll(it->get<std::string>());
        } catch (const std::exception&) {}
    }
    return 0;
}

std::string json_string(const json& j, const char* key)
{
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

void add_credential_secrets(const Credential& c)
{
    add_secret(c.access_token);
    add_secret(c.refresh_token);
    add_secret(c.user_id);
}

} // namespace

Credential credential_from_page(const json& params)
{
    if (!params.is_object())
        throw CloudError(CloudError::unauthorized, "The sign-in page sent no account data");
    Credential c;
    c.user_id = json_string(params, "userId");
    if (c.user_id.empty() && params.contains("userId") && params["userId"].is_number_integer())
        c.user_id = std::to_string(params["userId"].get<std::int64_t>());
    c.access_token       = json_string(params, "accessToken");
    c.refresh_token      = json_string(params, "refreshToken");
    c.access_expires_ms  = to_epoch_ms(json_int64(params, "accessTokenExpireTime"));
    c.refresh_expires_ms = to_epoch_ms(json_int64(params, "refreshTokenExpireTime"));
    add_credential_secrets(c);
    if (c.empty())
        throw CloudError(CloudError::unauthorized, "The sign-in page sent no user id or access token");
    return c;
}

bool refresh_due(const Credential& c, std::int64_t refreshed_ms, std::int64_t now)
{
    if (c.access_expires_ms <= 0)
        return now - refreshed_ms >= 3600 * 1000;
    return now >= c.access_expires_ms || now >= refreshed_ms + (c.access_expires_ms - refreshed_ms) / 2;
}

std::int64_t now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string cloud_region(const std::string& app_region)
{
    const std::string r = boost::algorithm::to_upper_copy(app_region);
    return r == "CHINA" || r == "CHN" || r == "CN" ? "CN" : "US";
}

// The URLs ElegooSlicer uses (libslic3r_version.h.in, production values).
std::string api_url(const std::string& region) { return region == "CN" ? "https://matrix.elegoo.com.cn" : "https://matrix.elegoo.com"; }
std::string sign_in_url(const std::string& region)
{
    return region == "CN" ? "https://www.nexprint.cn/account/slicer-login" : "https://www.nexprint.com/account/slicer-login";
}

namespace {

// The scheme and the host of a URL in lower case; empty when it has no scheme.
std::pair<std::string, std::string> scheme_host(const std::string& url)
{
    const auto colon = url.find("://");
    if (colon == std::string::npos)
        return {};
    std::string       scheme    = boost::algorithm::to_lower_copy(url.substr(0, colon));
    const std::size_t start     = colon + 3;
    std::string       authority = url.substr(start, url.find_first_of("/?#", start) - start);
    if (const auto at = authority.rfind('@'); at != std::string::npos)
        authority.erase(0, at + 1);
    if (const auto port = authority.find(':'); port != std::string::npos)
        authority.erase(port);
    return {std::move(scheme), boost::algorithm::to_lower_copy(authority)};
}

} // namespace

bool is_sign_in_site(const std::string& url)
{
    const auto [scheme, host] = scheme_host(url);
    if (scheme != "https")
        return false;
    // The sign-in page is on nexprint; the account data comes from Elegoo's account site.
    for (const std::string domain : {"nexprint.com", "nexprint.cn", "elegoo.com", "elegoo.cn"})
        if (host == domain || boost::algorithm::ends_with(host, "." + domain))
            return true;
    return false;
}

std::string url_origin(const std::string& url)
{
    const auto [scheme, host] = scheme_host(url);
    return scheme.empty() ? std::string("(no URL)") : scheme + "://" + host;
}

json page_message(const std::string& raw)
{
    json msg = json::parse(raw, nullptr, false);
    if (msg.is_string())
        msg = json::parse(msg.get<std::string>(), nullptr, false);
    return msg.is_object() ? msg : json();
}

CloudAccount::CloudAccount(std::string file, std::string region, std::shared_ptr<CloudService> service)
    : m_file(std::move(file)), m_region(std::move(region)), m_service(std::move(service))
{}

void CloudAccount::sign_in(const Credential& credential)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    add_credential_secrets(credential);
    m_service->sign_in(credential);
    m_credential   = credential;
    m_refreshed_ms = now_ms();
    m_open         = true;
    m_elsewhere    = false;
    save_locked();
    BOOST_LOG_TRIVIAL(info) << "AISlicer: signed in to the Elegoo account";
}

void CloudAccount::sign_out()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_open) {
        try {
            m_service->sign_out();
        } catch (const CloudError& e) { // signed out here all the same
            BOOST_LOG_TRIVIAL(warning) << "AISlicer: Elegoo sign-out: " << error_text(e);
        }
    }
    forget_locked();
    m_elsewhere = false;
    BOOST_LOG_TRIVIAL(info) << "AISlicer: signed out of the Elegoo account";
}

void CloudAccount::signed_out_elsewhere()
{
    // Resuming the stored tokens would sign the other client out in turn, so they go too, in the
    // next session().
    m_elsewhere = true;
    BOOST_LOG_TRIVIAL(warning) << "AISlicer: the Elegoo account signed in on another client; AISlicer is signed out";
}

bool CloudAccount::signed_in()
{
    if (m_elsewhere)
        return false;
    if (m_open)
        return true;
    try {
        const std::optional<std::string> text = read_private_file(m_file);
        if (!text)
            return false;
        const json j = json::parse(*text);
        return j.value("region", "") == m_region && !json_string(j, "access_token").empty();
    } catch (const std::exception&) {
        return false;
    }
}

bool CloudAccount::lost_to_other_client() const { return m_elsewhere; }

CloudService& CloudAccount::session()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_elsewhere && (m_open || read_private_file(m_file)))
        forget_locked();
    if (!m_open)
        resume_locked();
    if (refresh_due(m_credential, m_refreshed_ms, now_ms()))
        refresh_locked();
    return *m_service;
}

void CloudAccount::resume_locked()
{
    const char* const not_signed_in = m_elsewhere ?
        "AISlicer was signed out of the Elegoo account because it signed in on another client (ElegooSlicer, the app "
        "or another AISlicer). Sign in again in the printer's Connection dialog (Login/Test)" :
        "AISlicer is not signed in to an Elegoo account. Sign in in the printer's Connection dialog (Login/Test)";
    std::optional<std::string> text;
    try {
        text = read_private_file(m_file);
    } catch (const std::exception& e) {
        throw CloudError(CloudError::unauthorized, std::string("The stored Elegoo session cannot be read: ") + e.what());
    }
    if (!text)
        throw CloudError(CloudError::unauthorized, not_signed_in);
    Credential   c;
    std::int64_t refreshed = 0;
    try {
        const json j = json::parse(*text);
        if (j.value("region", "") != m_region)
            throw CloudError(CloudError::unauthorized, "The stored Elegoo session belongs to the other region (Preferences > Region). "
                                                       "Restart AISlicer after changing the region, then sign in again in the "
                                                       "printer's Connection dialog (Login/Test)");
        c.user_id            = json_string(j, "user_id");
        c.access_token       = json_string(j, "access_token");
        c.refresh_token      = json_string(j, "refresh_token");
        c.access_expires_ms  = j.value("access_expires_ms", std::int64_t(0));
        c.refresh_expires_ms = j.value("refresh_expires_ms", std::int64_t(0));
        refreshed            = j.value("refreshed_ms", std::int64_t(0));
    } catch (const json::exception&) {
        throw CloudError(CloudError::unauthorized, not_signed_in);
    }
    add_credential_secrets(c);
    if (c.empty() || (c.refresh_expires_ms > 0 && now_ms() >= c.refresh_expires_ms)) {
        forget_locked();
        throw CloudError(CloudError::unauthorized, "The Elegoo session has expired. Sign in again in the printer's Connection dialog (Login/Test)");
    }
    m_service->sign_in(c);
    m_credential   = c;
    m_refreshed_ms = refreshed;
    m_open         = true;
}

void CloudAccount::refresh_locked()
{
    try {
        Credential fresh = m_service->refresh(m_credential);
        if (fresh.user_id.empty())
            fresh.user_id = m_credential.user_id;
        if (fresh.refresh_token.empty()) // the API may keep the refresh token
            fresh.refresh_token = m_credential.refresh_token, fresh.refresh_expires_ms = m_credential.refresh_expires_ms;
        fresh.access_expires_ms  = to_epoch_ms(fresh.access_expires_ms);
        fresh.refresh_expires_ms = to_epoch_ms(fresh.refresh_expires_ms);
        add_credential_secrets(fresh);
        if (fresh.access_token.empty())
            throw CloudError(CloudError::unauthorized, "The token refresh returned no access token");
        m_credential   = fresh;
        m_refreshed_ms = now_ms();
        save_locked();
    } catch (const CloudError& e) {
        if (e.code() == CloudError::invalid_token || e.code() == CloudError::unauthorized) {
            forget_locked();
            throw CloudError(CloudError::unauthorized,
                             "The Elegoo session has ended. Sign in again in the printer's Connection dialog (Login/Test)");
        }
        // A network error: the current token may still be good, so the call goes on and the
        // refresh is tried again next time.
        BOOST_LOG_TRIVIAL(warning) << "AISlicer: Elegoo token refresh failed: " << error_text(e);
    }
}

void CloudAccount::save_locked() const
{
    const json j = {{"version", 1},
                    {"region", m_region},
                    {"user_id", m_credential.user_id},
                    {"access_token", m_credential.access_token},
                    {"refresh_token", m_credential.refresh_token},
                    {"access_expires_ms", m_credential.access_expires_ms},
                    {"refresh_expires_ms", m_credential.refresh_expires_ms},
                    {"refreshed_ms", m_refreshed_ms}};
    write_private_file(m_file, j.dump());
}

void CloudAccount::forget_locked()
{
    m_open       = false;
    m_credential = Credential();
    try {
        remove_private_file(m_file);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "AISlicer: cannot delete the stored Elegoo session: " << scrub(std::string(e.what()));
    }
}

const CloudPrinter& find_printer(const std::vector<CloudPrinter>& printers, const std::string& serial)
{
    for (const CloudPrinter& p : printers)
        if (!serial.empty() && boost::algorithm::iequals(p.serial, serial))
            return p;
    json names = json::array();
    for (const CloudPrinter& p : printers)
        names.push_back(cc2::printer_text(p.name));
    throw ToolError("NOT_FOUND", "No printer with this serial number is bound to the Elegoo account; check the printer's Connection "
                                 "dialog (Browse lists the account's printers)",
                    {{"account_printers", names}});
}

json slot_map(const std::vector<cc2::Tray>& trays, const std::vector<cc2::FilamentUse>& uses, const json& given)
{
    if (trays.empty()) {
        if (given.is_array() && !given.empty())
            throw ToolError("INVALID_ARGUMENT", "slot_map was given but no CANVAS is connected");
        return json();
    }
    return given.is_array() ? cc2::check_slot_map(given, uses, trays) : cc2::auto_slot_map(uses, trays);
}

std::string error_text(const CloudError& error)
{
    switch (error.code()) {
    case CloudError::not_built: return "This AISlicer was built without Elegoo cloud support";
    case CloudError::printer_offline: return "The printer is offline in the Elegoo cloud";
    case CloudError::invalid_token:
    case CloudError::unauthorized: return scrub(std::string(error.what()));
    default: return scrub(std::string(error.what())) + " (" + std::to_string(error.code()) + ")";
    }
}

void run_job(CloudService& service, CloudJob job, const std::function<bool(int)>& progress)
{
    std::string printer_id;
    try {
        const std::vector<CloudPrinter> list    = service.printers();
        const CloudPrinter&             printer = find_printer(list, job.serial);
        if (!printer.online)
            throw ToolError("PRECONDITION_FAILED", "The printer \"" + cc2::printer_text(printer.name) + "\" is offline in the Elegoo cloud");
        printer_id = printer.id;
        service.upload(printer_id, job.local_path, job.name, progress);
    } catch (const CloudError& e) {
        if (e.code() == CloudError::cancelled)
            throw ToolError("CANCELLED", "Cancelled");
        throw ToolError(e.code() == CloudError::unauthorized || e.code() == CloudError::printer_offline ? "PRECONDITION_FAILED" : "INTERNAL",
                        "The upload through the Elegoo cloud failed: " + error_text(e));
    }
    if (!job.start)
        return;
    job.options.file = job.name;
    try {
        service.start(printer_id, job.options);
    } catch (const CloudError& e) {
        throw ToolError("INTERNAL", "The file is uploaded, but the printer did not start it: " + error_text(e));
    }
}

} // namespace Slic3r::AISlicer::elegoo
