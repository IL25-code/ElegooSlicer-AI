// SPDX-License-Identifier: AGPL-3.0-only
#include <PromptPolicy.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace Slic3r::AISlicer;

namespace {

DialogInfo message(bool yes, bool no, bool ok, bool cancel)
{
    DialogInfo d;
    d.kind    = DialogKind::Message;
    d.title   = "Warning";
    d.message = "Continue slicing?";
    d.yes     = yes;
    d.no      = no;
    d.ok      = ok;
    d.cancel  = cancel;
    return d;
}

} // namespace

TEST_CASE("A prompt is never answered yes", "[AISlicer][PromptPolicy]")
{
    CHECK(decide(message(true, true, false, false)).answer == Answer::No);
    CHECK(decide(message(true, true, false, true)).answer == Answer::No);
    CHECK(decide(message(true, false, false, true)).answer == Answer::Cancel);
    CHECK(decide(message(false, false, true, true)).answer == Answer::Cancel);
}

TEST_CASE("A notice is acknowledged and an error notice reported as an error", "[AISlicer][PromptPolicy]")
{
    PromptDecision notice = decide(message(false, false, true, false));
    CHECK(notice.answer == Answer::Ok);
    CHECK(notice.diagnostic["kind"] == "prompt");
    CHECK(notice.diagnostic["message"] == "Warning: Continue slicing?");
    DialogInfo error = message(false, false, true, false);
    error.error_icon = true;
    CHECK(decide(error).diagnostic["kind"] == "error");
}

TEST_CASE("File dialogs and unknown dialogs are cancelled as unhandled", "[AISlicer][PromptPolicy]")
{
    DialogInfo file;
    file.kind  = DialogKind::File;
    file.title = "Save G-code file as:";
    file.ok = file.cancel = true;
    PromptDecision d = decide(file);
    CHECK(d.answer == Answer::Cancel);
    CHECK(d.diagnostic["kind"] == "prompt_unhandled");
    CHECK(decide(DialogInfo{}).diagnostic["kind"] == "prompt_unhandled");
    CHECK(decide(DialogInfo{}).diagnostic["answer"] == "cancel");
}
