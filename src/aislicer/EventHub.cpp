// SPDX-License-Identifier: AGPL-3.0-only
#include "EventHub.hpp"

#include "AutomationScope.hpp"
#include "Registry.hpp"

#include <cstdint>
#include <functional>
#include <chrono>
#include <slic3r/GUI/BackgroundSlicingProcess.hpp>
#include <slic3r/GUI/GUI_App.hpp>

#include <wx/app.h>
#include <wx/event.h>
#include <wx/eventfilter.h>

#include <condition_variable>
#include <mutex>
#include <string>
#include <utility>

namespace Slic3r::AISlicer {

namespace {

std::mutex                             g_mutex;
std::condition_variable                g_changed;
std::uint64_t                          g_next_id = 1;
JobStatus                              g_jobs[2];
std::function<void(const json& event)> g_notify;

JobStatus& job(JobKind kind) { return g_jobs[kind == JobKind::Slice ? 0 : 1]; }

void notify(const char* kind, const json& data)
{
    if (g_notify)
        g_notify({{"kind", kind}, {"data", data}});
}

// Caller holds g_mutex.
void finish_locked(JobKind kind, const std::string& state, const std::string& error)
{
    JobStatus& j = job(kind);
    j.state      = state;
    j.error      = error;
    if (state == "finished")
        j.progress_pct = 100;
    for (json& d : take_background_diagnostics())
        j.diagnostics.push_back(std::move(d));
    set_background_hold(job(JobKind::Slice).running() || job(JobKind::Export).running());
}

void on_completed(SlicingProcessCompletedEvent::StatusType status, std::string error)
{
    const std::string state = status == SlicingProcessCompletedEvent::Finished  ? "finished" :
                              status == SlicingProcessCompletedEvent::Cancelled ? "cancelled" :
                                                                                  "error";
    json done[2];
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        // An export runs the background process again, so its completion is the export's.
        for (JobKind kind : {JobKind::Export, JobKind::Slice})
            if (job(kind).running()) {
                finish_locked(kind, state, error);
                done[kind == JobKind::Slice ? 0 : 1] = job(kind).to_json();
                break;
            }
    }
    g_changed.notify_all();
    if (!done[0].is_null())
        notify("slice.completed", done[0]);
    if (!done[1].is_null())
        notify("export.finished", done[1]);
}

void on_status(int percent, const std::string& text)
{
    json progress;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        JobStatus& j = job(JobKind::Slice);
        if (!j.running())
            return;
        if (percent >= 0)
            j.progress_pct = percent;
        if (!text.empty())
            j.status_text = text;
        progress = j.to_json();
    }
    notify("slice.progress", progress);
}

// Sees the Plater's events before its handlers run and lets them through unchanged. The two events
// are matched by class: their event types are file-local to Plater.cpp.
class Filter : public wxEventFilter
{
public:
    int FilterEvent(wxEvent& event) override
    {
        if (auto* done = dynamic_cast<SlicingProcessCompletedEvent*>(&event)) {
            std::string error;
            if (done->error())
                error = done->format_error_message().first;
            // Posted, so the job ends after the Plater's handler has stored the result and refreshed
            // the preview, and dialogs that handler opens are still answered.
            GUI::wxGetApp().CallAfter([status = done->status(), error] { on_completed(status, error); });
        } else if (auto* st = dynamic_cast<SlicingStatusEvent*>(&event))
            on_status(st->status.percent, st->status.text);
        return Event_Skip;
    }
};

Filter g_filter;
bool   g_started = false;

} // namespace

json JobStatus::to_json() const
{
    json j = {{"job_id", job_id}, {"state", state}, {"progress_pct", progress_pct}, {"status_text", status_text}};
    if (!error.empty())
        j["error"] = error;
    if (plate >= 0)
        j["plate"] = plate;
    if (!path.empty())
        j["path"] = path;
    if (!diagnostics.empty())
        j["diagnostics"] = diagnostics;
    return j;
}

void start_event_hub(std::function<void(const json& event)> notify_fn)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_notify = std::move(notify_fn);
    if (!g_started) {
        wxEvtHandler::AddFilter(&g_filter);
        g_started = true;
    }
}

void stop_event_hub()
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_notify = nullptr;
        if (g_started) {
            wxEvtHandler::RemoveFilter(&g_filter);
            g_started = false;
        }
        for (JobKind kind : {JobKind::Slice, JobKind::Export})
            if (job(kind).running())
                finish_locked(kind, "cancelled", "AISlicer is shutting down");
    }
    g_changed.notify_all();
}

std::uint64_t begin_job(JobKind kind, int plate, const std::string& path)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    take_background_diagnostics();
    JobStatus& j = job(kind);
    j            = JobStatus();
    j.job_id     = g_next_id++;
    j.state      = "running";
    j.plate      = plate;
    j.path       = path;
    set_background_hold(true);
    return j.job_id;
}

void end_job(JobKind kind, const std::string& state, const std::string& error)
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (job(kind).running())
            finish_locked(kind, state, error);
    }
    g_changed.notify_all();
}

JobStatus job_status(JobKind kind)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return job(kind);
}

JobStatus wait_job(JobKind kind, std::uint64_t job_id, std::chrono::milliseconds timeout, const CallContext& ctx)
{
    const auto                   deadline = std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(g_mutex);
    if (job(kind).job_id == 0 || (job_id != 0 && job_id != job(kind).job_id))
        throw ToolError("NOT_FOUND", "No such job; slice.start and export.gcode return the current job's id");
    while (job(kind).running()) {
        if (ctx.is_cancelled())
            throw ToolError("CANCELLED", "The wait was cancelled; the job keeps running");
        if (std::chrono::steady_clock::now() > deadline)
            throw ToolError("TIMEOUT", "The job is still running", job(kind).to_json());
        g_changed.wait_for(lock, std::chrono::milliseconds(50));
    }
    return job(kind);
}

} // namespace Slic3r::AISlicer
