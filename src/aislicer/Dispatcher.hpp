// SPDX-License-Identifier: AGPL-3.0-only
// Running tool bodies on the wx UI thread (docs/plan/02-architecture.md §3.2).
#pragma once

#include "Registry.hpp"

#include <chrono>
#include <functional>

namespace Slic3r::AISlicer {

// Runs `fn` on the UI thread and returns its value to the calling RPC worker thread; an exception
// thrown by `fn` is rethrown here. One call is in flight at a time, so a nested event loop (a
// progress dialog) cannot start another action in the middle of this one. While the UI thread has
// not picked the call up, the wait ends with TIMEOUT after `timeout`, or CANCELLED when the client
// cancels or AISlicer shuts down. Once it runs it cannot be interrupted and is waited for.
json run_on_ui(const std::function<json()>& fn, const CallContext& ctx,
               std::chrono::milliseconds timeout = std::chrono::seconds(30));

// Makes every waiting run_on_ui() give up; called first when the service stops.
void set_shutting_down(bool value);

} // namespace Slic3r::AISlicer
