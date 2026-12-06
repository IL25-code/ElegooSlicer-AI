// SPDX-License-Identifier: AGPL-3.0-only
#include "Dispatcher.hpp"

#include "Registry.hpp"

#include <functional>
#include <slic3r/GUI/GUI_App.hpp>

#include <wx/app.h>
#include <wx/thread.h>

#include <atomic>
#include <chrono>
#include <exception>
#include <future>
#include <memory>
#include <mutex>

namespace Slic3r::AISlicer {

namespace {

std::timed_mutex  g_one_call;
std::atomic<bool> g_shutting_down{false};

enum : int { CallPending, CallClaimed, CallAbandoned };

// Owned by the queued wx event as much as by the waiter: an abandoned wait returns while the
// event is still queued, so nothing in here may refer to the waiter's stack once it is abandoned.
struct UiCall
{
    std::function<json()> fn;
    std::promise<json>    result;
    std::atomic<int>      state{CallPending};
};

bool app_gone() { return wxTheApp == nullptr || GUI::wxGetApp().is_closing(); }

} // namespace

void set_shutting_down(bool value) { g_shutting_down.store(value, std::memory_order_release); }

json run_on_ui(const std::function<json()>& fn, const CallContext& ctx, std::chrono::milliseconds timeout)
{
    if (wxIsMainThread())
        return fn();
    if (app_gone() || g_shutting_down.load(std::memory_order_acquire))
        throw ToolError("CANCELLED", "AISlicer is shutting down");

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    // A queued call honors its own cancel, timeout and shutdown while an earlier one holds the UI.
    std::unique_lock<std::timed_mutex> one_at_a_time(g_one_call, std::defer_lock);
    while (!one_at_a_time.try_lock_for(std::chrono::milliseconds(20))) {
        if (g_shutting_down.load(std::memory_order_acquire) || app_gone())
            throw ToolError("CANCELLED", "AISlicer is shutting down");
        if (ctx.is_cancelled())
            throw ToolError("CANCELLED", "The call was cancelled");
        if (std::chrono::steady_clock::now() > deadline)
            throw ToolError("TIMEOUT", "AISlicer's window is busy with another agent call");
    }
    auto call              = std::make_shared<UiCall>();
    call->fn               = fn;
    std::future<json> done = call->result.get_future();

    GUI::wxGetApp().CallAfter([call] {
        int expected = CallPending;
        if (!call->state.compare_exchange_strong(expected, CallClaimed))
            return;
        try {
            call->result.set_value(call->fn());
        } catch (...) {
            call->result.set_exception(std::current_exception());
        }
    });

    while (done.wait_for(std::chrono::milliseconds(20)) != std::future_status::ready) {
        const bool stopping  = g_shutting_down.load(std::memory_order_acquire) || app_gone();
        const bool cancelled = ctx.is_cancelled();
        const bool expired   = std::chrono::steady_clock::now() > deadline;
        if (!stopping && !cancelled && !expired)
            continue;
        int expected = CallPending;
        if (call->state.compare_exchange_strong(expected, CallAbandoned)) {
            if (stopping)
                throw ToolError("CANCELLED", "AISlicer is shutting down");
            if (cancelled)
                throw ToolError("CANCELLED", "The call was cancelled");
            throw ToolError("TIMEOUT", "AISlicer's window did not respond in time (is a dialog open?)");
        }
        // Already running on the UI thread: it cannot be interrupted, wait for it.
    }
    return done.get();
}

} // namespace Slic3r::AISlicer
