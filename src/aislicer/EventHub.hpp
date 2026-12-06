// SPDX-License-Identifier: AGPL-3.0-only
// Slicing and export jobs an agent started, followed through the Plater's own events
// (docs/plan/02-architecture.md §9). The Plater handlers keep running: the hub only observes.
#pragma once

#include "Registry.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

namespace Slic3r::AISlicer {

enum class JobKind { Slice, Export };

struct JobStatus
{
    std::uint64_t job_id = 0;  // 0: no job yet
    std::string   state  = "idle"; // idle | running | finished | cancelled | error
    int           progress_pct = 0;
    std::string   status_text;
    std::string   error;
    int           plate = -1; // for a slice of all plates, the plate being sliced
    bool          all   = false; // slices every plate (Slice all)
    std::string   path; // export target
    json          diagnostics = json::array();

    bool running() const { return state == "running"; }
    json to_json() const;
};

// Starts observing the Plater; UI thread, once. `notify` sends an `event` notification to clients.
void start_event_hub(std::function<void(const json& event)> notify);
void stop_event_hub();

// UI thread: the call has just started a job of this kind. Dialogs keep being answered until it ends.
// A slice with `all` ends when the Plater has gone through every plate, not at the first plate's end.
std::uint64_t begin_job(JobKind kind, int plate, const std::string& path = {}, bool all = false);
// UI thread: the job ended without a completion event (it never started, or nothing needed doing).
void end_job(JobKind kind, const std::string& state, const std::string& error = {});

JobStatus job_status(JobKind kind);
// RPC thread: waits until the job (0: the latest) is no longer running. Throws ToolError TIMEOUT,
// CANCELLED, or NOT_FOUND for an unknown job id.
JobStatus wait_job(JobKind kind, std::uint64_t job_id, std::chrono::milliseconds timeout, const CallContext& ctx);

} // namespace Slic3r::AISlicer
