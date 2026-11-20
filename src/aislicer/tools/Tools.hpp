// SPDX-License-Identifier: AGPL-3.0-only
// Tool registration, one function per domain (docs/plan/03-tool-catalog.md), and what the tool
// bodies share.
#pragma once

#include "../Registry.hpp"

#include <chrono>

namespace Slic3r::GUI {
class Plater;
}

namespace Slic3r::AISlicer {

void register_app_tools(Registry& registry);
void register_settings_tools(Registry& registry);
void register_model_tools(Registry& registry);
void register_slice_tools(Registry& registry);
void register_render_tools(Registry& registry);

// The common `timeout_ms` input.
inline json timeout_property() { return {{"type", "integer"}, {"minimum", 1000}, {"maximum", 3600000}}; }
// A file path input; the limit is PATH_MAX on Linux.
inline json path_property() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", 4096}}; }
inline std::chrono::milliseconds timeout_of(const json& args, std::chrono::milliseconds fallback)
{
    return args.contains("timeout_ms") ? std::chrono::milliseconds(args["timeout_ms"].get<long long>()) : fallback;
}

// The main window's Plater; throws PRECONDITION_FAILED while there is none. UI thread.
GUI::Plater& plater();

} // namespace Slic3r::AISlicer
