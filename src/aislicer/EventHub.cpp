// SPDX-License-Identifier: AGPL-3.0-only
#include "EventHub.hpp"

#include "AutomationScope.hpp"
#include "Registry.hpp"
#include "tools/Tools.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <chrono>
#include <libslic3r/Config.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <slic3r/GUI/BackgroundSlicingProcess.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/PartPlate.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/Utils/UndoRedo.hpp>

#include <wx/app.h>
#include <wx/event.h>
#include <wx/eventfilter.h>
#include <wx/timer.h>

#include <condition_variable>
#include <memory>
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
    std::string state = status == SlicingProcessCompletedEvent::Finished  ? "finished" :
                        status == SlicingProcessCompletedEvent::Cancelled ? "cancelled" :
                                                                            "error";
    // Slice all: the Plater's handler has started the next plate unless this was the last one or
    // slicing stopped (Plater::priv::on_process_completed); a plate it could not start stays unsliced.
    bool slicing_on   = false;
    int  current      = -1;
    int  not_sliced   = -1;
    if (GUI::Plater* p = GUI::wxGetApp().plater()) {
        GUI::PartPlateList& plates = p->get_partplate_list();
        slicing_on                 = p->is_background_process_slicing();
        current                    = plates.get_curr_plate_index();
        for (int i = plates.get_plate_count() - 1; i >= 0; --i)
            if (plates.get_plate(i)->has_printable_instances() && !plates.get_plate(i)->is_slice_result_valid())
                not_sliced = i;
    }
    json done[2];
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        // An export runs the background process again, so its completion is the export's.
        for (JobKind kind : {JobKind::Export, JobKind::Slice})
            if (job(kind).running()) {
                if (kind == JobKind::Slice && job(kind).all && state == "finished") {
                    if (slicing_on) {
                        job(kind).plate = current;
                        break;
                    }
                    if (not_sliced >= 0) {
                        state = "error";
                        error = "Plate " + std::to_string(not_sliced) + " could not be sliced; see slice.result";
                    }
                }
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

// Sends model.changed when the undo history moves (every model edit, the user's in the GUI as well as
// an agent's, takes or restores a snapshot) and presets.changed when a selected or edited preset
// changes. Polled on the UI thread, because no upstream event covers either.
struct ChangeWatch
{
    bool               primed     = false;
    size_t             undo_time  = 0;
    size_t             undo_count = 0;
    std::string        selections;
    DynamicPrintConfig edited[3];
};

ChangeWatch              g_watch;
std::unique_ptr<wxTimer> g_watch_timer;
constexpr int            WATCH_INTERVAL_MS = 400;

void check_changes()
{
    GUI::Plater*  p = GUI::wxGetApp().plater();
    PresetBundle* b = GUI::wxGetApp().preset_bundle;
    if (p == nullptr || b == nullptr || GUI::wxGetApp().is_closing())
        return;
    const UndoRedo::Stack& stack = p->undo_redo_stack_main();
    const size_t           time  = stack.active_snapshot_time();
    const size_t           count = stack.snapshots().size();
    if (g_watch.primed && (time != g_watch.undo_time || count != g_watch.undo_count)) {
        std::string label;
        p->undo_redo_topmost_string_getter(true, label);
        notify("model.changed", {{"snapshot", label}});
    }
    g_watch.undo_time  = time;
    g_watch.undo_count = count;

    std::string selections = b->printers.get_edited_preset().name + "\n" + b->prints.get_edited_preset().name;
    for (const std::string& f : b->filament_presets)
        selections += "\n" + f;
    if (const auto* colours = b->project_config.option<ConfigOptionStrings>("filament_colour"))
        selections += "\n" + colours->serialize();
    const DynamicPrintConfig* now[3] = {&b->printers.get_edited_preset().config, &b->prints.get_edited_preset().config,
                                        &b->filaments.get_edited_preset().config};
    bool changed = selections != g_watch.selections;
    for (int i = 0; i < 3; ++i)
        if (!(g_watch.edited[i] == *now[i])) {
            g_watch.edited[i] = *now[i];
            changed           = true;
            // A key or password saved in a printer's Connection dialog is scrubbed from then on.
            if (i == 0)
                collect_printer_secrets();
        }
    if (g_watch.primed && changed)
        notify("presets.changed", {{"printer", b->printers.get_edited_preset().name}, {"print", b->prints.get_edited_preset().name}});
    g_watch.selections = std::move(selections);
    g_watch.primed     = true;
}

} // namespace

json JobStatus::to_json() const
{
    json j = {{"job_id", job_id}, {"state", state}, {"progress_pct", progress_pct}, {"status_text", status_text}};
    if (!error.empty())
        j["error"] = error;
    if (plate >= 0)
        j["plate"] = plate;
    if (all)
        j["all"] = true;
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
        g_watch   = ChangeWatch();
        g_watch_timer = std::make_unique<wxTimer>();
        g_watch_timer->Bind(wxEVT_TIMER, [](wxTimerEvent&) { check_changes(); });
        g_watch_timer->Start(WATCH_INTERVAL_MS);
    }
}

void stop_event_hub()
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_notify = nullptr;
        if (g_started) {
            wxEvtHandler::RemoveFilter(&g_filter);
            g_watch_timer.reset();
            g_started = false;
        }
        for (JobKind kind : {JobKind::Slice, JobKind::Export})
            if (job(kind).running())
                finish_locked(kind, "cancelled", "AISlicer is shutting down");
    }
    g_changed.notify_all();
}

std::uint64_t begin_job(JobKind kind, int plate, const std::string& path, bool all)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    take_background_diagnostics();
    JobStatus& j = job(kind);
    j            = JobStatus();
    j.job_id     = g_next_id++;
    j.state      = "running";
    j.plate      = plate;
    j.path       = path;
    j.all        = all;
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
