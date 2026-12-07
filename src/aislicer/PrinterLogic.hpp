// SPDX-License-Identifier: AGPL-3.0-only
// The parts of the printer tools that need no GUI (docs/plan/03-tool-catalog.md "Printer"): URL
// redaction, secret scrubbing for tool results and log lines, the remote file name check and the
// upload job table.
#pragma once

#include <libslic3r/PrinterNetworkInfo.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Slic3r::AISlicer {

using json = nlohmann::json;

// `url` without credentials: user info becomes "***@" and every query value "***", so a key passed
// as ?apikey= or ?X-Token= is gone too.
std::string redact_url(const std::string& url);

// The host name or address of a print_host value ("192.168.1.2", "http://user@host:80/x"), without
// scheme, user info, port and path.
std::string url_host(const std::string& url);

// Secrets AISlicer knows about (printer API keys, passwords, access codes, the credentials in a
// host URL). Values shorter than 4 characters are ignored: scrubbing them would mangle every line.
void add_secret(const std::string& secret);
// The credentials a host URL carries (user, password, query values).
void add_url_secrets(const std::string& url);
// `text` with every known secret replaced by "***".
std::string scrub(std::string text);
// The same for every string in `value`.
json scrub(json value);
// A log line scrubbed: known secrets replaced, and everything after the name of a printer
// credential key (printhost_apikey, printhost_password, print_host) replaced by "***", since upstream
// logs preset values at debug level while presets load, before any secret is known.
std::string scrub_log_line(std::string line);
// Replaces the formatter of the application's log file sink with one that writes the same line
// through scrub_log_line. GUI_App calls it right after the sink exists, before presets load.
void install_log_scrubber();

// A remote file name for an upload: one path component, no control characters, at most 255
// bytes, and a valid Windows file name too (it is written to a temporary folder first: no
// <>:"|?*, no trailing dot or space, no device name such as CON or COM1); `extension` is
// appended when the name does not already end with it. Throws ToolError INVALID_ARGUMENT.
std::string remote_filename(const std::string& name, const std::string& extension);
// `text` cut to at most `max_chars` characters (UTF-8) by replacing its middle with an ellipsis,
// so both ends stay readable.
std::string shorten_middle(const std::string& text, std::size_t max_chars);

// Uploads an agent started, by id. States: queued -> uploading -> [starting ->] finished, or
// error / cancelled before that. Thread safe; ids start at 1.
class UploadJobs
{
public:
    static constexpr int max_active = 4;

    ~UploadJobs();
    // A new queued job; BUSY while max_active jobs have not ended.
    std::uint64_t add(const std::string& printer, const std::string& filename, bool start);
    // Moves a job that has not ended to `state` (uploading, starting).
    void set_state(std::uint64_t id, const std::string& state);
    // Records progress (clamped to 0..100) and returns false once a cancel was requested.
    bool progress(std::uint64_t id, int pct);
    // Ends the job; ignored once it has ended. "finished" sets progress to 100.
    void finish(std::uint64_t id, const std::string& state, const std::string& error = {});
    void set_started(std::uint64_t id);
    // Requests the cancel of a queued or uploading job and returns its status. Throws ToolError
    // NOT_FOUND, or CONFLICT once the upload is done (a print being started is not cancelled here).
    json cancel(std::uint64_t id);
    bool cancel_requested(std::uint64_t id) const;
    // {job_id, printer, filename, state, progress_pct, error, start, started}. NOT_FOUND.
    json status(std::uint64_t id) const;
    // Runs `body` on a thread of its own; it must end its job.
    void run(std::function<void()> body);
    // Cancels every job and waits for the threads.
    void shutdown();

private:
    struct Job
    {
        std::string printer, filename, state = "queued", error;
        int         progress = 0;
        bool        start = false, started = false, cancel = false;
    };
    static bool ended(const Job& job);
    const Job&  get(std::uint64_t id) const;
    Job&        get(std::uint64_t id) { return const_cast<Job&>(static_cast<const UploadJobs*>(this)->get(id)); }

    struct Worker
    {
        std::thread                        thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    mutable std::mutex           m_mutex;
    std::map<std::uint64_t, Job> m_jobs;
    std::uint64_t                m_next = 1;
    std::vector<Worker>          m_threads;
};

UploadJobs& upload_jobs();

// Elegoo printers (ElegooSlicer's PrinterManager, LAN and cloud). Only fields that are safe to show:
// passwords, tokens, access and PIN codes, serial and mainboard numbers never reach a result.

// "idle", "printing", "paused", ... for a PrinterStatus value; "unknown" for anything else.
std::string printer_state_name(int status);
// {id, name, model, vendor, firmware, network (lan|cloud), connected, state, capabilities}.
json elegoo_printer_json(const PrinterNetworkInfo& printer);
// Registers the printer's credentials with scrub().
void add_elegoo_printer_secrets(const PrinterNetworkInfo& printer);
// printer.status: the state ElegooSlicer keeps for the printer, plus temperatures and layer from
// `raw`, the printer's own last full status (CC2 format; null or {} when there is none).
json elegoo_status_json(const PrinterNetworkInfo& printer, const json& raw);
// printer.slots: the material units (MMS / CANVAS) and their slots, labelled A1, A2, ... as
// ElegooSlicer's send dialog labels them.
json mms_slots_json(const PrinterMmsGroup& group);
// A slot that holds a known filament (the send dialog's own check).
bool tray_ready(const PrinterMmsTray& tray);
// The slot map of printer.upload: `slot_map` is [{filament: 1-based project filament, slot: "A1"}].
// Every filament in `used` (1-based, the plate's) must map to a ready slot of `group`, and nothing
// else may be listed. Throws ToolError INVALID_ARGUMENT or PRECONDITION_FAILED.
std::vector<PrintFilamentMmsMapping> build_slot_map(const json& slot_map, const std::vector<int>& used, const PrinterMmsGroup& group);

} // namespace Slic3r::AISlicer
