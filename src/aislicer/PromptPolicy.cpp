// SPDX-License-Identifier: AGPL-3.0-only
#include "PromptPolicy.hpp"

#include <string>

namespace Slic3r::AISlicer {

namespace {

const char* answer_name(Answer a)
{
    switch (a) {
    case Answer::Yes: return "yes";
    case Answer::No: return "no";
    case Answer::Ok: return "ok";
    default: return "cancel";
    }
}

} // namespace

PromptDecision decide(const DialogInfo& d)
{
    std::string kind = "prompt";
    Answer      answer;
    if (d.kind == DialogKind::File || !(d.yes || d.no || d.ok || d.cancel)) {
        answer = Answer::Cancel;
        kind   = "prompt_unhandled";
    } else if (d.no)
        answer = Answer::No;
    else if (d.cancel)
        answer = Answer::Cancel;
    else {
        answer = Answer::Ok;
        if (d.error_icon)
            kind = "error";
    }
    std::string text = d.title;
    if (!d.message.empty())
        text += (text.empty() ? "" : ": ") + d.message;
    if (d.kind == DialogKind::File)
        text = "File dialog \"" + d.title + "\" (tools take paths as arguments)";
    return {answer, {{"kind", kind}, {"message", text}, {"answer", answer_name(answer)}}};
}

} // namespace Slic3r::AISlicer
