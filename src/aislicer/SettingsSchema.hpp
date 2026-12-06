// SPDX-License-Identifier: AGPL-3.0-only
// The settings an agent can see and change, generated from print_config_def
// (docs/plan/02-architecture.md §1.3 and §6). No GUI: the settings.* tools wrap this.
#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <optional>
#include <string>

namespace Slic3r {
class ConfigOption;
class ConfigOptionDef;
} // namespace Slic3r

namespace Slic3r::AISlicer {

using json = nlohmann::json;

enum class PresetType { Print, Filament, Printer };

const char* preset_type_name(PresetType type); // "print", "filament", "printer"
// Throws ToolError(INVALID_ARGUMENT) for any other name.
PresetType parse_preset_type(const std::string& name);

// The preset that owns `key`, or nothing for keys no preset stores (CLI-only options, unknown keys).
std::optional<PresetType> preset_type_of(const std::string& key);
// The definition of a key some preset stores; throws ToolError(INVALID_ARGUMENT) naming the key otherwise.
const ConfigOptionDef& setting_def(const std::string& key);

// Printer host credentials, addresses and serial numbers (printhost_*, print_host*, *_serial_number):
// never read or written by an agent.
bool is_credential(const std::string& key);
// Which connection the printer uses (host_type, printer_agent, bbl_use_printhost): read by an agent,
// written only by the user, so an agent cannot redirect where prints are sent.
bool is_connection_setting(const std::string& key);
// Settings naming a file AISlicer loads (bed_custom_texture, bed_custom_model): the agent path policy applies.
bool is_file_setting(const std::string& key);
// Settings that run code on the host or the printer (post_process, *_gcode text): a human confirms writes.
bool needs_confirmation(const ConfigOptionDef& def);

// JSON Schema of one value of the option, the shape to_json() produces and from_json() accepts.
json value_schema(const ConfigOptionDef& def);
// settings.describe entry for one key.
json describe(const std::string& key);
// settings.search: keys whose key, label, full label or tooltip contain every word of `query`.
// `max_mode` is "simple", "advanced", "expert" or "develop"; empty means all.
json search(const std::string& query, std::optional<PresetType> type, const std::string& max_mode, std::size_t limit);

// The option value as JSON: numbers, booleans, strings ("15%" for percents), arrays for vectors
// (null for a nil element).
json to_json(const ConfigOptionDef& def, const ConfigOption& opt);
// The serialized text set_deserialize_strict() takes for a JSON value of this option. A JSON string
// is passed through as already serialized text, except for string options. Throws ToolError(INVALID_ARGUMENT).
std::string from_json(const ConfigOptionDef& def, const json& value);
// Throws ToolError(INVALID_ARGUMENT) when a number in `opt` is outside the option's min/max.
void check_range(const ConfigOptionDef& def, const ConfigOption& opt);

} // namespace Slic3r::AISlicer
