// SPDX-License-Identifier: AGPL-3.0-only
// How a dialog that opens while an agent's call runs is answered (docs/plan/02-architecture.md §5).
// No wx here: the hook in AutomationScope.cpp describes the dialog and maps the answer to a wx id.
#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace Slic3r::AISlicer {

enum class DialogKind { Message, File, Other };

struct DialogInfo
{
    DialogKind  kind = DialogKind::Other;
    std::string title;
    std::string message;
    // Buttons the dialog offers.
    bool yes = false, no = false, ok = false, cancel = false;
    bool error_icon = false;
};

enum class Answer { Yes, No, Ok, Cancel };

struct PromptDecision
{
    Answer         answer;
    nlohmann::json diagnostic; // {kind, message, answer}
};

// The safe answer: never yes. No if offered, else Cancel, else OK (acknowledging a notice). File
// dialogs and dialogs without recognisable buttons are cancelled and reported as PROMPT_UNHANDLED.
PromptDecision decide(const DialogInfo& dialog);

} // namespace Slic3r::AISlicer
