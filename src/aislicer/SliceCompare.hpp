// SPDX-License-Identifier: AGPL-3.0-only
// slice.compare (docs/plan/03-tool-catalog.md, "Slicing"): the numbers and settings of two exported
// G-code files side by side. The idea of comparing slices comes from orcaslicer-mcp's compare_slices
// (https://github.com/maxellis/orcaslicer-mcp, Copyright (C) Max Ellis, AGPL-3.0-only); this is a
// smaller tool over files AISlicer or OrcaSlicer wrote, not a port of its code.
#pragma once

#include "Registry.hpp"

#include <boost/filesystem/path.hpp>

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Slic3r::AISlicer {

// What an OrcaSlicer G-code file states about its slice: the header's layer count, the statistics
// after the config block, and the config block's settings.
struct SliceSummary
{
    std::optional<double>              time_s;      // "; estimated printing time (normal mode) = 1h 2m 3s"
    std::optional<int>                 layers;      // "; total layers count = N", else the header's "; total layer number: N"
    std::vector<double>                filament_mm; // per filament slot
    std::vector<double>                filament_cm3;
    std::optional<double>              filament_g; // "; total filament used [g]"
    std::optional<double>              cost;
    std::map<std::string, std::string> settings; // "; key = value" between CONFIG_BLOCK_START and _END
};

// The head and tail sizes read_gcode_summary reads; the blocks it needs are there.
constexpr std::size_t GCODE_HEAD_BYTES = 64 * 1024;
constexpr std::size_t GCODE_TAIL_BYTES     = 1024 * 1024;
constexpr std::size_t GCODE_TAIL_MAX_BYTES = 16 * 1024 * 1024; // when the config block starts before the first tail

// Parses the head and the tail of a G-code file (overlapping or equal for a small file).
SliceSummary parse_gcode_summary(std::string_view head, std::string_view tail);

// Reads GCODE_HEAD_BYTES and GCODE_TAIL_BYTES of `path` (up to GCODE_TAIL_MAX_BYTES when the config
// block starts earlier) and parses them. Throws ToolError NOT_FOUND for a missing file,
// INVALID_ARGUMENT for one that is no regular file, and PRECONDITION_FAILED when the file has
// neither statistics nor settings (not an OrcaSlicer G-code file).
SliceSummary read_gcode_summary(const boost::filesystem::path& path);

// The settings compared when the caller names none: what changes time, material use and strength.
const std::vector<std::string>& default_compare_keys();

// {a, b: {time_s, layers, filament_mm, filament_cm3, filament_g, cost}, delta: {time_s, time_pct,
// layers, filament_mm, filament_g}, settings: [{key, a, b}] for the `keys` whose values differ
// (null where a file lacks the key), keys_compared}. Deltas are b - a, absent when a side lacks the number.
json compare_slice_summaries(const SliceSummary& a, const SliceSummary& b, const std::vector<std::string>& keys);

} // namespace Slic3r::AISlicer
