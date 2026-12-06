// SPDX-License-Identifier: AGPL-3.0-only
// What surrounds every tool body on the UI thread (docs/plan/02-architecture.md §5 and §8): modal
// dialogs are answered by PromptPolicy instead of waiting for a human, the answers are reported as
// diagnostics, and a mutating call becomes one undo step named "AI: <tool>".
#pragma once

#include "Registry.hpp"

#include <wx/string.h>

#include <chrono>
#include <memory>
#include <string>

namespace Slic3r::AISlicer {

class AutomationScope
{
public:
    // `snapshot_tool` non-empty: take the undo snapshot "AI: <snapshot_tool>" and fold the
    // snapshots of the functions called inside into it.
    explicit AutomationScope(CallContext& ctx, const std::string& snapshot_tool = {});
    ~AutomationScope();
    AutomationScope(const AutomationScope&)            = delete;
    AutomationScope& operator=(const AutomationScope&) = delete;

private:
    struct Snapshot;
    CallContext*              m_prev;
    std::unique_ptr<Snapshot> m_snapshot;
};

// Registers the wxModalDialogHook; UI thread, once.
void install_prompt_hook();
void remove_prompt_hook();

// While a slicing or export job an agent started is running, dialogs it opens (an error after
// slicing, for example) are answered too, and their diagnostics kept for the job's status.
void set_background_hold(bool held);
json take_background_diagnostics();

// Dialogs answered by the hook, and dialogs shown to the user while MCP ran, since start.
struct DialogCounts
{
    int answered = 0;
    int shown    = 0;
};
DialogCounts dialog_counts();

// Asks the person at the screen; no answer within `timeout` is a no. Never answered by the hook.
// UI thread.
bool confirm_with_human(const wxString& title, const wxString& message, std::chrono::seconds timeout = std::chrono::minutes(2));

} // namespace Slic3r::AISlicer
