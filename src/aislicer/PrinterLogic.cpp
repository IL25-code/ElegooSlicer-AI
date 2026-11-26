// SPDX-License-Identifier: AGPL-3.0-only
#include "PrinterLogic.hpp"

#include "Registry.hpp"

#include <boost/date_time/posix_time/posix_time_types.hpp>
#include <boost/date_time/posix_time/ptime.hpp>
#include <boost/log/attributes/current_thread_id.hpp>
#include <boost/log/core/record_view.hpp>
#include <boost/log/expressions.hpp>
#include <boost/log/expressions/attr.hpp>
#include <boost/log/expressions/formatter.hpp>
#include <boost/log/expressions/formatters/date_time.hpp>
#include <boost/log/expressions/formatters/stream.hpp>
#include <boost/log/expressions/message.hpp>
#include <boost/log/sinks/sync_frontend.hpp>
#include <boost/log/sinks/text_file_backend.hpp>
#include <boost/log/support/date_time.hpp>
#include <boost/log/trivial.hpp>
#include <boost/log/utility/formatting_ostream.hpp>
#include <boost/smart_ptr/shared_ptr.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
// The application's log file sink (libslic3r/utils.cpp, set_log_path_and_level).
extern boost::shared_ptr<boost::log::sinks::synchronous_sink<boost::log::sinks::text_file_backend>> g_log_sink;
} // namespace Slic3r

namespace Slic3r::AISlicer {

namespace {

std::mutex               g_secrets_mutex;
std::vector<std::string> g_secrets; // longest first, so a secret containing another goes whole

struct UrlParts
{
    std::string head, userinfo, host_and_path, query, fragment;
};

UrlParts split_url(const std::string& url)
{
    UrlParts         u;
    std::string      rest   = url;
    const size_t     scheme = rest.find("://");
    if (scheme != std::string::npos) {
        u.head = rest.substr(0, scheme + 3);
        rest   = rest.substr(scheme + 3);
    }
    if (const size_t hash = rest.find('#'); hash != std::string::npos) {
        u.fragment = rest.substr(hash);
        rest       = rest.substr(0, hash);
    }
    if (const size_t q = rest.find('?'); q != std::string::npos) {
        u.query = rest.substr(q + 1);
        rest    = rest.substr(0, q);
    }
    const size_t slash = rest.find('/');
    const size_t at    = rest.rfind('@', slash == std::string::npos ? std::string::npos : slash);
    if (at != std::string::npos && (slash == std::string::npos || at < slash)) {
        u.userinfo = rest.substr(0, at);
        rest       = rest.substr(at + 1);
    }
    u.host_and_path = rest;
    return u;
}

// The query's parameters as (name, value) pairs; a parameter without '=' has no value.
std::vector<std::pair<std::string, std::string>> query_params(const std::string& query)
{
    std::vector<std::pair<std::string, std::string>> out;
    size_t                                           start = 0;
    while (start <= query.size() && !query.empty()) {
        const size_t      amp   = query.find('&', start);
        const std::string param = query.substr(start, amp == std::string::npos ? std::string::npos : amp - start);
        const size_t      eq    = param.find('=');
        out.emplace_back(param.substr(0, eq), eq == std::string::npos ? std::string() : param.substr(eq + 1));
        if (amp == std::string::npos)
            break;
        start = amp + 1;
    }
    return out;
}

} // namespace

std::string redact_url(const std::string& url)
{
    const UrlParts u   = split_url(url);
    std::string    out = u.head + (u.userinfo.empty() ? "" : "***@") + u.host_and_path;
    if (!u.query.empty()) {
        out += '?';
        bool first = true;
        for (const auto& [name, value] : query_params(u.query)) {
            out += (first ? "" : "&") + name + (value.empty() ? "" : "=***");
            first = false;
        }
    }
    return out + u.fragment;
}

std::string url_host(const std::string& url)
{
    const std::string host = split_url(url).host_and_path;
    if (!host.empty() && host[0] == '[') // [IPv6]:port
        return host.substr(1, host.find(']') - 1);
    return host.substr(0, host.find_first_of(":/"));
}

void add_secret(const std::string& secret)
{
    if (secret.size() < 4)
        return;
    std::lock_guard<std::mutex> lock(g_secrets_mutex);
    if (std::find(g_secrets.begin(), g_secrets.end(), secret) != g_secrets.end())
        return;
    g_secrets.push_back(secret);
    std::stable_sort(g_secrets.begin(), g_secrets.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
}

void add_url_secrets(const std::string& url)
{
    const UrlParts u     = split_url(url);
    const size_t   colon = u.userinfo.find(':');
    add_secret(u.userinfo.substr(0, colon));
    if (colon != std::string::npos)
        add_secret(u.userinfo.substr(colon + 1));
    for (const auto& param : query_params(u.query))
        add_secret(param.second);
}

std::string scrub(std::string text)
{
    std::lock_guard<std::mutex> lock(g_secrets_mutex);
    for (const std::string& secret : g_secrets)
        for (size_t pos = text.find(secret); pos != std::string::npos; pos = text.find(secret, pos + 3))
            text.replace(pos, secret.size(), "***");
    return text;
}

json scrub(json value)
{
    if (value.is_string())
        return scrub(value.get<std::string>());
    if (value.is_object() || value.is_array())
        for (auto& item : value)
            item = scrub(std::move(item));
    return value;
}

std::string scrub_log_line(std::string line)
{
    line = scrub(std::move(line));
    size_t cut = std::string::npos;
    for (const char* key : {"printhost_apikey", "printhost_password", "print_host"})
        cut = std::min(cut, line.find(key));
    if (cut != std::string::npos) {
        const size_t end = line.find_first_not_of("abcdefghijklmnopqrstuvwxyz_", cut);
        if (end != std::string::npos)
            line = line.substr(0, end) + " ***";
    }
    return line;
}

void install_log_scrubber()
{
    if (!g_log_sink)
        return;
    namespace expr = boost::log::expressions;
    // The line upstream writes (set_log_path_and_level), scrubbed.
    const boost::log::formatter upstream =
        expr::stream << "[" << expr::attr<boost::log::trivial::severity_level>("Severity") << "]\t"
                     << expr::format_date_time<boost::posix_time::ptime>("TimeStamp", "%Y-%m-%d %H:%M:%S.%f") << "[Thread "
                     << expr::attr<boost::log::attributes::current_thread_id::value_type>("ThreadID") << "]"
                     << ":" << expr::smessage;
    g_log_sink->set_formatter([upstream](const boost::log::record_view& rec, boost::log::formatting_ostream& strm) {
        std::string                    line;
        boost::log::formatting_ostream tmp(line);
        upstream(rec, tmp);
        tmp.flush();
        strm << scrub_log_line(std::move(line));
    });
}

std::string remote_filename(const std::string& name, const std::string& extension)
{
    if (name.empty() || name.size() > 255 || name == "." || name == "..")
        throw ToolError("INVALID_ARGUMENT", "filename must be a file name of 1 to 255 bytes");
    for (const unsigned char c : name)
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\')
            throw ToolError("INVALID_ARGUMENT", "filename must be a plain file name, without folders or control characters");
    const bool has_ext = name.size() >= extension.size() &&
                         std::equal(extension.rbegin(), extension.rend(), name.rbegin(),
                                    [](char a, char b) { return std::tolower((unsigned char) a) == std::tolower((unsigned char) b); });
    const std::string out = has_ext ? name : name + extension;
    if (out.size() > 255)
        throw ToolError("INVALID_ARGUMENT", "filename must be a file name of 1 to 255 bytes");
    return out;
}

UploadJobs::~UploadJobs() { shutdown(); }

bool UploadJobs::ended(const Job& job) { return job.state == "finished" || job.state == "error" || job.state == "cancelled"; }

const UploadJobs::Job& UploadJobs::get(std::uint64_t id) const
{
    auto it = m_jobs.find(id);
    if (it == m_jobs.end())
        throw ToolError("NOT_FOUND", "No upload job " + std::to_string(id));
    return it->second;
}

std::uint64_t UploadJobs::add(const std::string& printer, const std::string& filename, bool start)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (std::count_if(m_jobs.begin(), m_jobs.end(), [](const auto& j) { return !ended(j.second); }) >= max_active)
        throw ToolError("BUSY", std::to_string(max_active) + " uploads are already running");
    // Keep the table small: forget the oldest ended jobs beyond 64.
    while (m_jobs.size() >= 64) {
        auto oldest = std::find_if(m_jobs.begin(), m_jobs.end(), [](const auto& j) { return ended(j.second); });
        if (oldest == m_jobs.end())
            break;
        m_jobs.erase(oldest);
    }
    Job job;
    job.printer  = printer;
    job.filename = filename;
    job.start    = start;
    m_jobs.emplace(m_next, std::move(job));
    return m_next++;
}

void UploadJobs::set_state(std::uint64_t id, const std::string& state)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    Job&                        job = get(id);
    if (!ended(job))
        job.state = state;
}

bool UploadJobs::progress(std::uint64_t id, int pct)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    Job&                        job = get(id);
    if (!ended(job))
        job.progress = std::clamp(pct, 0, 100);
    return !job.cancel;
}

void UploadJobs::finish(std::uint64_t id, const std::string& state, const std::string& error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    Job&                        job = get(id);
    if (ended(job))
        return;
    job.state = state;
    job.error = error;
    if (state == "finished")
        job.progress = 100;
}

void UploadJobs::set_started(std::uint64_t id)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    get(id).started = true;
}

json UploadJobs::cancel(std::uint64_t id)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Job&                        job = get(id);
        if (job.state == "starting" || job.state == "finished")
            throw ToolError("CONFLICT", "The upload of job " + std::to_string(id) + " is already done");
        job.cancel = true;
        if (job.state == "queued")
            job.state = "cancelled";
    }
    return status(id);
}

bool UploadJobs::cancel_requested(std::uint64_t id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return get(id).cancel;
}

json UploadJobs::status(std::uint64_t id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const Job&                  job = get(id);
    json out = {{"job_id", id},          {"printer", job.printer}, {"filename", job.filename}, {"state", job.state},
                {"progress_pct", job.progress}, {"start", job.start}, {"started", job.started}};
    if (!job.error.empty())
        out["error"] = job.error;
    return out;
}

void UploadJobs::run(std::function<void()> body)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    // Join the threads that are done, so the list does not grow.
    for (auto it = m_threads.begin(); it != m_threads.end();)
        if (it->done->load()) {
            it->thread.join();
            it = m_threads.erase(it);
        } else
            ++it;
    auto done = std::make_shared<std::atomic<bool>>(false);
    m_threads.push_back({std::thread([body = std::move(body), done] {
                             body();
                             done->store(true);
                         }),
                         done});
}

void UploadJobs::shutdown()
{
    std::vector<Worker> threads;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& [id, job] : m_jobs)
            job.cancel = true;
        threads.swap(m_threads);
    }
    for (Worker& w : threads)
        w.thread.join();
}

UploadJobs& upload_jobs()
{
    static UploadJobs jobs;
    return jobs;
}

} // namespace Slic3r::AISlicer
