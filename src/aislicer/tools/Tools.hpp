// SPDX-License-Identifier: AGPL-3.0-only
// Tool registration, one function per domain (docs/plan/03-tool-catalog.md), and what the tool
// bodies share.
#pragma once

#include "../Registry.hpp"
#include "../SettingsSchema.hpp"

#include <algorithm>
#include <chrono>

namespace Slic3r {
class PresetCollection;
namespace GUI {
class Plater;
class Tab;
} // namespace GUI
} // namespace Slic3r

namespace Slic3r::AISlicer {

void register_app_tools(Registry& registry);
void register_settings_tools(Registry& registry);
void register_model_tools(Registry& registry);
void register_part_tools(Registry& registry);
void register_paint_tools(Registry& registry);
void register_preset_tools(Registry& registry);
void register_project_tools(Registry& registry);
void register_slice_tools(Registry& registry);
void register_export_tools(Registry& registry);
void register_plate_tools(Registry& registry);
void register_render_tools(Registry& registry);

// The common `plate` input: a 0-based plate index.
json plate_property();
// UI thread. Selects the plate `args["plate"]` when given (NOT_FOUND when there is none) and returns
// the current plate's index.
int use_plate(GUI::Plater& p, const json& args);

// The common `timeout_ms` input.
inline json timeout_property() { return {{"type", "integer"}, {"minimum", 1000}, {"maximum", 3600000}}; }
// A file path input; the limit is PATH_MAX on Linux.
inline json path_property() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", 4096}}; }
inline std::chrono::milliseconds timeout_of(const json& args, std::chrono::milliseconds fallback)
{
    return args.contains("timeout_ms") ? std::chrono::milliseconds(args["timeout_ms"].get<long long>()) : fallback;
}
// How long a human confirmation waits: no answer within the call's own timeout counts as
// declined, so the call returns before it times out.
inline std::chrono::seconds confirm_timeout(const json& args, std::chrono::milliseconds fallback)
{
    const auto total = std::chrono::duration_cast<std::chrono::seconds>(timeout_of(args, fallback));
    return std::clamp(total - std::chrono::seconds(5), std::chrono::seconds(5), std::chrono::seconds(120));
}

// The main window's Plater; throws PRECONDITION_FAILED while there is none. UI thread.
GUI::Plater& plater();

// The presets of a type, and the settings tab that edits them (PRECONDITION_FAILED when it is
// missing). UI thread.
PresetCollection& preset_collection(PresetType type);
GUI::Tab&         preset_tab(PresetType type);

} // namespace Slic3r::AISlicer
