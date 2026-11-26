// SPDX-License-Identifier: AGPL-3.0-only
#include "SliceCompare.hpp"

#include "Registry.hpp"

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <ios>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

constexpr std::size_t MAX_VALUE_CHARS = 200; // a setting value in the result; custom G-code can be long

std::string_view trim(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}

std::optional<double> number(std::string_view s)
{
    const std::string text(trim(s));
    if (text.empty())
        return std::nullopt;
    char*        end   = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (end != text.c_str() + text.size() || !std::isfinite(value))
        return std::nullopt;
    return value;
}

std::vector<double> numbers(std::string_view s)
{
    std::vector<double> out;
    while (!s.empty()) {
        const std::size_t comma = s.find(',');
        if (const auto v = number(s.substr(0, comma)))
            out.push_back(*v);
        if (comma == std::string_view::npos)
            break;
        s.remove_prefix(comma + 1);
    }
    return out;
}

// "1d 2h 3m 4s" as seconds.
std::optional<double> duration(std::string_view s)
{
    double total = 0;
    bool   any   = false;
    s            = trim(s);
    while (!s.empty()) {
        const std::size_t space = s.find(' ');
        std::string_view  token = s.substr(0, space);
        s                       = space == std::string_view::npos ? std::string_view() : trim(s.substr(space + 1));
        if (token.size() < 2)
            return std::nullopt;
        const char unit  = token.back();
        const auto value = number(token.substr(0, token.size() - 1));
        const int  scale = unit == 'd' ? 86400 : unit == 'h' ? 3600 : unit == 'm' ? 60 : unit == 's' ? 1 : 0;
        if (!value || scale == 0)
            return std::nullopt;
        total += *value * scale;
        any = true;
    }
    return any ? std::optional<double>(total) : std::nullopt;
}

// `line` without `prefix`, when it starts with it.
std::optional<std::string_view> after(std::string_view line, std::string_view prefix)
{
    if (line.substr(0, prefix.size()) != prefix)
        return std::nullopt;
    return line.substr(prefix.size());
}

template<class F> void for_each_line(std::string_view text, F f)
{
    while (!text.empty()) {
        const std::size_t nl = text.find('\n');
        f(trim(text.substr(0, nl)));
        if (nl == std::string_view::npos)
            break;
        text.remove_prefix(nl + 1);
    }
}

std::optional<int> to_int(const std::optional<double>& v)
{
    if (!v || *v < 0 || *v > 1e9)
        return std::nullopt;
    return int(*v);
}

json side(const SliceSummary& s)
{
    json out = {{"filament_mm", s.filament_mm}, {"filament_cm3", s.filament_cm3}};
    out["time_s"]     = s.time_s ? json(*s.time_s) : json();
    out["layers"]     = s.layers ? json(*s.layers) : json();
    out["filament_g"] = s.filament_g ? json(*s.filament_g) : json();
    out["cost"]       = s.cost ? json(*s.cost) : json();
    return out;
}

double sum(const std::vector<double>& v) { return std::accumulate(v.begin(), v.end(), 0.0); }

json value_or_null(const SliceSummary& s, const std::string& key)
{
    const auto it = s.settings.find(key);
    if (it == s.settings.end())
        return nullptr;
    return it->second.size() <= MAX_VALUE_CHARS ? it->second : it->second.substr(0, MAX_VALUE_CHARS) + "...";
}

} // namespace

SliceSummary parse_gcode_summary(std::string_view head, std::string_view tail)
{
    SliceSummary out;
    for_each_line(head, [&](std::string_view line) {
        if (const auto v = after(line, "; total layer number:"))
            out.layers = to_int(number(*v));
    });
    bool in_config = false;
    for_each_line(tail, [&](std::string_view line) {
        if (line == "; CONFIG_BLOCK_START") {
            in_config = true;
            return;
        }
        if (line == "; CONFIG_BLOCK_END") {
            in_config = false;
            return;
        }
        if (in_config) {
            if (const auto kv = after(line, "; ")) {
                const std::size_t eq = kv->find(" = ");
                if (eq != std::string_view::npos)
                    out.settings[std::string(kv->substr(0, eq))] = std::string(kv->substr(eq + 3));
            }
            return;
        }
        if (const auto v = after(line, "; estimated printing time (normal mode) = "))
            out.time_s = duration(*v);
        else if (const auto v = after(line, "; total layers count = "))
            out.layers = to_int(number(*v));
        else if (const auto v = after(line, "; filament used [mm] = "))
            out.filament_mm = numbers(*v);
        else if (const auto v = after(line, "; filament used [cm3] = "))
            out.filament_cm3 = numbers(*v);
        else if (const auto v = after(line, "; total filament used [g] = "))
            out.filament_g = number(*v);
        else if (const auto v = after(line, "; total filament cost = "))
            out.cost = number(*v);
    });
    return out;
}

SliceSummary read_gcode_summary(const boost::filesystem::path& path)
{
    boost::system::error_code ec;
    const auto                status = boost::filesystem::status(path, ec);
    if (!boost::filesystem::exists(status))
        throw ToolError("NOT_FOUND", path.string() + " does not exist");
    if (!boost::filesystem::is_regular_file(status))
        throw ToolError("INVALID_ARGUMENT", path.string() + " is not a file");
    boost::filesystem::ifstream in(path, std::ios::binary);
    const std::uintmax_t        size = boost::filesystem::file_size(path, ec);
    if (!in || ec)
        throw ToolError("NOT_FOUND", "Cannot read " + path.string());
    auto                 read = [&](std::uintmax_t from, std::size_t count) {
        std::string buf(count, '\0');
        in.seekg(std::streamoff(from));
        in.read(buf.data(), std::streamsize(count));
        buf.resize(std::size_t(in.gcount()));
        in.clear();
        return buf;
    };
    const std::string head = read(0, std::size_t(std::min<std::uintmax_t>(size, GCODE_HEAD_BYTES)));
    std::string          tail;
    for (const std::size_t want : {GCODE_TAIL_BYTES, GCODE_TAIL_MAX_BYTES}) {
        const std::uintmax_t from = size > want ? size - want : 0;
        tail                      = read(from, std::size_t(size - from));
        // A config block longer than the first window (long custom G-code): read further back once.
        if (from == 0 || tail.find("; CONFIG_BLOCK_START") != std::string::npos || tail.find("; CONFIG_BLOCK_END") == std::string::npos)
            break;
    }
    SliceSummary out = parse_gcode_summary(head, tail);
    if (!out.time_s && !out.layers && out.settings.empty())
        throw ToolError("PRECONDITION_FAILED", path.string() + " has no slicing statistics or settings; export it with export.gcode");
    return out;
}

const std::vector<std::string>& default_compare_keys()
{
    static const std::vector<std::string> keys = {
        "printer_settings_id", "print_settings_id", "filament_settings_id", "nozzle_diameter", "filament_type",
        "layer_height", "initial_layer_print_height", "line_width", "wall_loops", "wall_generator",
        "top_shell_layers", "bottom_shell_layers", "sparse_infill_density", "sparse_infill_pattern",
        "outer_wall_speed", "inner_wall_speed", "sparse_infill_speed", "travel_speed", "default_acceleration",
        "filament_max_volumetric_speed", "nozzle_temperature", "hot_plate_temp", "fan_max_speed",
        "enable_support", "support_type", "brim_type", "skirt_loops", "seam_position", "ironing_type",
        "enable_prime_tower", "print_sequence", "spiral_mode"};
    return keys;
}

json compare_slice_summaries(const SliceSummary& a, const SliceSummary& b, const std::vector<std::string>& keys)
{
    json delta = json::object();
    if (a.time_s && b.time_s) {
        delta["time_s"] = *b.time_s - *a.time_s;
        if (*a.time_s > 0)
            delta["time_pct"] = std::round((*b.time_s - *a.time_s) / *a.time_s * 1000.0) / 10.0;
    }
    if (a.layers && b.layers)
        delta["layers"] = *b.layers - *a.layers;
    if (!a.filament_mm.empty() && !b.filament_mm.empty())
        delta["filament_mm"] = sum(b.filament_mm) - sum(a.filament_mm);
    if (a.filament_g && b.filament_g)
        delta["filament_g"] = *b.filament_g - *a.filament_g;
    json settings = json::array();
    for (const std::string& key : keys) {
        json va = value_or_null(a, key), vb = value_or_null(b, key);
        if (va != vb)
            settings.push_back({{"key", key}, {"a", std::move(va)}, {"b", std::move(vb)}});
    }
    return {{"a", side(a)}, {"b", side(b)}, {"delta", delta}, {"settings", settings}, {"keys_compared", keys.size()}};
}

} // namespace Slic3r::AISlicer
