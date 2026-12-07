// SPDX-License-Identifier: AGPL-3.0-only
// Tool registration, one function per domain (docs/plan/03-tool-catalog.md), and what the tool
// bodies share.
#pragma once

#include "../Registry.hpp"
#include "../SettingsSchema.hpp"

#include <algorithm>
#include <chrono>
#include <string>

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
void register_printer_tools(Registry& registry);
// All of the above, as the MCP server lists them.
void register_all_tools(Registry& registry);
// UI thread. Records the keys, passwords and URL credentials of every printer connection, so
// tool results and log lines can be scrubbed of them (PrinterLogic.hpp).
void collect_printer_secrets();

// The common `plate` input: a 0-based plate index.
json plate_property();
// UI thread. Selects the plate `args["plate"]` when given (NOT_FOUND when there is none) and returns
// the current plate's index. A switch is one undo step, "AI: <tool>" (02-architecture.md §8).
int use_plate(GUI::Plater& p, const json& args, CallContext& ctx, const std::string& tool);

// UI thread. slice.result for plate `index`: {plate, printable, time_s, warnings, filament,
// total_weight_g, total_cost, layers?, sliced}. NOT_FOUND, PRECONDITION_FAILED when not sliced.
json slice_result(GUI::Plater& p, int index);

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
