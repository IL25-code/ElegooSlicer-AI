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
#include <boost/log/sinks/async_frontend.hpp>
#include <boost/log/sinks/sync_frontend.hpp>
#include <boost/log/sinks/text_file_backend.hpp>
#include <boost/log/sinks/text_ostream_backend.hpp>
#include <boost/log/support/date_time.hpp>
#include <boost/log/trivial.hpp>
#include <boost/log/utility/formatting_ostream.hpp>
#include <boost/smart_ptr/shared_ptr.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {
// The application's log sinks (libslic3r/utils.cpp, set_log_path_and_level); the console one exists
// only in builds with SLIC3R_CONSOLE_LOG.
extern boost::shared_ptr<boost::log::sinks::synchronous_sink<boost::log::sinks::text_file_backend>>      g_log_sink;
extern boost::shared_ptr<boost::log::sinks::asynchronous_sink<boost::log::sinks::text_ostream_backend>> g_console_log_sink;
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

// `text` with %XX escapes decoded, and '+' as a space when `plus` (query values).
std::string url_decode(const std::string& text, bool plus)
{
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && std::isxdigit(static_cast<unsigned char>(text[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(text[i + 2]))) {
            out += char(std::stoi(text.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else
            out += plus && text[i] == '+' ? ' ' : text[i];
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
    // Each as written in the URL and decoded, since code that sends it may log either form.
    auto add = [](const std::string& value, bool plus) {
        add_secret(value);
        add_secret(url_decode(value, plus));
    };
    add(u.userinfo.substr(0, colon), false);
    if (colon != std::string::npos)
        add(u.userinfo.substr(colon + 1), false);
    for (const auto& param : query_params(u.query))
        add(param.second, true);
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
    namespace expr = boost::log::expressions;
    // `upstream` writes the line, which is then scrubbed.
    auto scrubbed = [](boost::log::formatter upstream) {
        return [upstream](const boost::log::record_view& rec, boost::log::formatting_ostream& strm) {
            std::string                    line;
            boost::log::formatting_ostream tmp(line);
            upstream(rec, tmp);
            tmp.flush();
            strm << scrub_log_line(std::move(line));
        };
    };
    // The lines upstream writes (set_log_path_and_level): the file's, and the console's with spaces.
    if (g_log_sink)
        g_log_sink->set_formatter(scrubbed(expr::stream << "[" << expr::attr<boost::log::trivial::severity_level>("Severity") << "]\t"
                                                        << expr::format_date_time<boost::posix_time::ptime>("TimeStamp", "%Y-%m-%d %H:%M:%S.%f")
                                                        << "[Thread " << expr::attr<boost::log::attributes::current_thread_id::value_type>("ThreadID")
                                                        << "]" << ":" << expr::smessage));
    if (g_console_log_sink)
        g_console_log_sink->set_formatter(
            scrubbed(expr::stream << "[" << expr::attr<boost::log::trivial::severity_level>("Severity") << "]\t"
                                  << expr::format_date_time<boost::posix_time::ptime>("TimeStamp", "%Y-%m-%d %H:%M:%S.%f") << " "
                                  << "[Thread " << expr::attr<boost::log::attributes::current_thread_id::value_type>("ThreadID") << "]"
                                  << ": " << expr::smessage));
}

std::string remote_filename(const std::string& name, const std::string& extension)
{
    if (name.empty() || name.size() > 255 || name == "." || name == "..")
        throw ToolError("INVALID_ARGUMENT", "filename must be a file name of 1 to 255 bytes");
    for (const unsigned char c : name)
        if (c < 0x20 || c == 0x7f || std::string_view("/\\<>:\"|?*").find(char(c)) != std::string_view::npos)
            throw ToolError("INVALID_ARGUMENT", "filename must be a plain file name, without folders, control characters or <>:\"|?*");
    if (name.back() == '.' || name.back() == ' ')
        throw ToolError("INVALID_ARGUMENT", "filename must not end with a dot or a space");
    // Windows device names, alone or with any extension.
    std::string stem = name.substr(0, name.find('.'));
    std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    while (!stem.empty() && stem.back() == ' ')
        stem.pop_back();
    const bool numbered = stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) && stem[3] >= '0' && stem[3] <= '9';
    if (numbered || stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL")
        throw ToolError("INVALID_ARGUMENT", "filename must not be a device name such as CON, NUL, COM1 or LPT1");
    const bool has_ext = name.size() >= extension.size() &&
                         std::equal(extension.rbegin(), extension.rend(), name.rbegin(),
                                    [](char a, char b) { return std::tolower((unsigned char) a) == std::tolower((unsigned char) b); });
    const std::string out = has_ext ? name : name + extension;
    if (out.size() > 255)
        throw ToolError("INVALID_ARGUMENT", "filename must be a file name of 1 to 255 bytes");
    return out;
}

std::string shorten_middle(const std::string& text, std::size_t max_chars)
{
    // Byte offsets where each UTF-8 character starts.
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < text.size(); ++i)
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80)
            starts.push_back(i);
    if (starts.size() <= max_chars || max_chars < 3)
        return text;
    const std::size_t keep = max_chars - 1; // one character for the ellipsis
    const std::size_t head = (keep + 1) / 2, tail = keep - head;
    return text.substr(0, starts[head]) + "\xE2\x80\xA6" + text.substr(starts[starts.size() - tail]);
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
                             try {
                                 body();
                             } catch (const std::exception& e) { // an escaping exception would end the app
                                 BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: upload thread: " << scrub(std::string(e.what()));
                             } catch (...) {
                                 BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: upload thread: unknown exception";
                             }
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
