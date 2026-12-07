// SPDX-License-Identifier: AGPL-3.0-only
#include "SettingsSchema.hpp"

#include "Registry.hpp"

#include <boost/algorithm/string/constants.hpp>
#include <libslic3r/Config.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/split.hpp>

#include <algorithm>
#include <cfloat>
#include <cstdlib>
#include <map>
#include <memory>
#include <stdexcept>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

const std::map<std::string, PresetType>& owners()
{
    static const std::map<std::string, PresetType> map = [] {
        std::map<std::string, PresetType> m;
        for (const std::string& k : Preset::print_options())
            m.emplace(k, PresetType::Print);
        for (const std::string& k : Preset::filament_options())
            m.emplace(k, PresetType::Filament);
        for (const std::string& k : Preset::printer_options())
            m.emplace(k, PresetType::Printer);
        // ElegooSlicer lists keys (silent_mode) that handle_legacy() drops on load: a write to them never sticks.
        for (auto it = m.begin(); it != m.end();) {
            std::string key = it->first, value;
            PrintConfigDef::handle_legacy(key, value);
            it = key.empty() ? m.erase(it) : std::next(it);
        }
        return m;
    }();
    return map;
}

const char* const MODE_NAMES[] = {"simple", "advanced", "expert", "develop"};

const char* type_name(ConfigOptionType t)
{
    switch (t) {
    case coFloat: return "float";
    case coFloats: return "floats";
    case coInt: return "int";
    case coInts: return "ints";
    case coString: return "string";
    case coStrings: return "strings";
    case coPercent: return "percent";
    case coPercents: return "percents";
    case coFloatOrPercent: return "float_or_percent";
    case coFloatsOrPercents: return "floats_or_percents";
    case coPoint: return "point";
    case coPoints: return "points";
    case coPoint3: return "point3";
    case coBool: return "bool";
    case coBools: return "bools";
    case coEnum: return "enum";
    case coEnums: return "enums";
    default: return "serialized";
    }
}

ConfigOptionType element_type(ConfigOptionType t) { return ConfigOptionType(int(t) & ~int(coVectorType)); }

json element_schema(const ConfigOptionDef& def, ConfigOptionType t)
{
    json s;
    switch (t) {
    case coFloat:
    case coInt:
        s = {{"type", t == coInt ? "integer" : "number"}};
        if (def.min > -FLT_MAX)
            s["minimum"] = def.min;
        if (def.max < FLT_MAX)
            s["maximum"] = def.max;
        break;
    case coPercent: s = {{"type", json::array({"number", "string"})}, {"description", "Percent: 15 or \"15%\""}}; break;
    case coFloatOrPercent:
        s = {{"type", json::array({"number", "string"})}, {"description", "A number, or a percent as \"50%\""}};
        break;
    case coBool: s = {{"type", "boolean"}}; break;
    case coString: s = {{"type", "string"}}; break;
    case coEnum: s = {{"type", "string"}, {"enum", def.enum_values}}; break;
    case coPoint: s = {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2}}; break;
    default: s = {{"type", "string"}, {"description", "Orca's serialized text"}}; break;
    }
    if (def.nullable)
        s = {{"anyOf", json::array({s, {{"type", "null"}}})}};
    return s;
}

std::string number_text(const json& v)
{
    if (!v.is_number())
        throw std::invalid_argument("a number is required");
    return v.dump();
}

// One element (or a scalar) as serialized text. String options are escaped; for the other types a
// JSON string is taken as already serialized.
std::string element_text(ConfigOptionType t, const json& v)
{
    if (v.is_null())
        return "nil";
    if (t == coString) {
        if (!v.is_string())
            throw std::invalid_argument("a string is required");
        return v.get<std::string>();
    }
    if (v.is_string())
        return v.get<std::string>();
    switch (t) {
    case coFloat:
    case coFloatOrPercent: return number_text(v);
    case coInt:
        if (!v.is_number_integer())
            throw std::invalid_argument("an integer is required");
        return v.dump();
    case coPercent: return number_text(v) + "%";
    case coBool:
        if (!v.is_boolean())
            throw std::invalid_argument("true or false is required");
        return v.get<bool>() ? "1" : "0";
    case coPoint:
        if (!v.is_array() || v.size() != 2)
            throw std::invalid_argument("[x, y] is required");
        return number_text(v[0]) + "x" + number_text(v[1]);
    default: throw std::invalid_argument("Orca's serialized text (a string) is required");
    }
}

json element_json(ConfigOptionType t, const std::string& text)
{
    if (text == "nil")
        return nullptr;
    switch (t) {
    case coFloat: return std::strtod(text.c_str(), nullptr);
    case coInt: return std::strtoll(text.c_str(), nullptr, 10);
    case coBool: return text == "1" || text == "true";
    case coPoint: {
        // "XxY" in vectors, "X,Y" in a single point. Parsed in parts: strtod reads "0x200" as hex.
        size_t sep = text.find('x');
        if (sep == std::string::npos)
            sep = text.find(',');
        if (sep == std::string::npos)
            return text;
        return json::array({std::strtod(text.substr(0, sep).c_str(), nullptr), std::strtod(text.substr(sep + 1).c_str(), nullptr)});
    }
    default: return text;
    }
}

std::vector<std::string> element_texts(const ConfigOptionDef& def, const ConfigOption& opt)
{
    if (element_type(def.type) == coEnum) {
        // Enum options in static configs and some defaults carry no name table: copy into one that does.
        // create_empty_option() does not know nullable enum vectors.
        std::unique_ptr<ConfigOption> named(def.nullable && def.type == coEnums ?
                                                new ConfigOptionEnumsGenericNullable(def.enum_keys_map) :
                                                def.create_empty_option());
        named->set(&opt);
        return element_texts(ConfigOptionDef(), *named);
    }
    if (opt.is_scalar())
        return {opt.serialize()};
    return static_cast<const ConfigOptionVectorBase&>(opt).vserialize();
}

} // namespace

const char* preset_type_name(PresetType type)
{
    switch (type) {
    case PresetType::Print: return "print";
    case PresetType::Filament: return "filament";
    default: return "printer";
    }
}

PresetType parse_preset_type(const std::string& name)
{
    if (name == "print")
        return PresetType::Print;
    if (name == "filament")
        return PresetType::Filament;
    if (name == "printer")
        return PresetType::Printer;
    throw ToolError("INVALID_ARGUMENT", "Unknown preset type \"" + name + "\"; use print, filament or printer");
}

std::optional<PresetType> preset_type_of(const std::string& key)
{
    auto it = owners().find(key);
    if (it == owners().end() || print_config_def.get(key) == nullptr)
        return std::nullopt;
    return it->second;
}

const ConfigOptionDef& setting_def(const std::string& key)
{
    if (!preset_type_of(key))
        throw ToolError("INVALID_ARGUMENT", "Unknown setting \"" + key + "\"; find keys with settings.search",
                        {{"key", key}});
    return *print_config_def.get(key);
}

bool is_credential(const std::string& key)
{
    return boost::starts_with(key, "printhost_") || boost::starts_with(key, "print_host") || boost::ends_with(key, "_serial_number");
}

bool is_connection_setting(const std::string& key)
{
    return key == "host_type" || key == "printer_agent" || key == "bbl_use_printhost";
}

bool is_file_setting(const std::string& key) { return key == "bed_custom_texture" || key == "bed_custom_model"; }

bool needs_confirmation(const ConfigOptionDef& def)
{
    return def.opt_key == "post_process" ||
           (boost::ends_with(def.opt_key, "_gcode") && (def.type == coString || def.type == coStrings));
}

json value_schema(const ConfigOptionDef& def)
{
    if (def.type == coPoint3 || def.type == coPointsGroups || def.type == coIntsGroups)
        return element_schema(def, coNone);
    if (def.is_scalar())
        return element_schema(def, def.type);
    return {{"type", "array"}, {"items", element_schema(def, element_type(def.type))}};
}

json describe(const std::string& key)
{
    const ConfigOptionDef& def = setting_def(key);
    json d = {{"key", key},
              {"preset_type", preset_type_name(*preset_type_of(key))},
              {"type", type_name(def.type)},
              {"label", def.label},
              {"full_label", def.full_label},
              {"category", def.category},
              {"tooltip", def.tooltip},
              {"sidetext", def.sidetext},
              {"mode", MODE_NAMES[std::clamp(int(def.mode), 0, 3)]},
              {"schema", value_schema(def)},
              {"readonly", def.readonly},
              {"needs_confirmation", needs_confirmation(def)},
              {"credential", is_credential(key)}};
    if (def.min > -FLT_MAX)
        d["min"] = def.min;
    if (def.max < FLT_MAX)
        d["max"] = def.max;
    if (!def.enum_values.empty())
        d["enum_values"] = def.enum_values;
    if (!def.enum_labels.empty())
        d["enum_labels"] = def.enum_labels;
    if (def.default_value)
        d["default"] = to_json(def, *def.default_value);
    return d;
}

json search(const std::string& query, std::optional<PresetType> type, const std::string& max_mode, std::size_t limit)
{
    int mode_limit = 3;
    if (!max_mode.empty()) {
        auto it = std::find(std::begin(MODE_NAMES), std::end(MODE_NAMES), max_mode);
        if (it == std::end(MODE_NAMES))
            throw ToolError("INVALID_ARGUMENT", "Unknown mode \"" + max_mode + "\"; use simple, advanced, expert or develop");
        mode_limit = int(it - std::begin(MODE_NAMES));
    }
    const std::string q = boost::to_lower_copy(query);
    std::vector<std::string> words;
    boost::split(words, q, [](char c) { return c == ' ' || c == '_'; }, boost::token_compress_on);
    words.erase(std::remove(words.begin(), words.end(), std::string()), words.end());

    std::string as_key = q;
    std::replace(as_key.begin(), as_key.end(), ' ', '_');
    // Rank 0: the query is the key; 1: the key contains it; 2: the label does; 3: every word appears somewhere.
    std::vector<std::pair<int, std::string>> hits;
    for (const auto& [key, owner] : owners()) {
        const ConfigOptionDef* def = print_config_def.get(key);
        if (def == nullptr || (type && owner != *type) || int(def->mode) > mode_limit)
            continue;
        const std::string label = boost::to_lower_copy(def->label + " " + def->full_label);
        const std::string text  = key + " " + label + " " + boost::to_lower_copy(def->tooltip + " " + def->category);
        const bool all = std::all_of(words.begin(), words.end(),
                                     [&](const std::string& w) { return text.find(w) != std::string::npos; });
        if (!all)
            continue;
        const int rank = key == as_key                         ? 0 :
                         key.find(as_key) != std::string::npos ? 1 :
                         label.find(q) != std::string::npos    ? 2 :
                                                                 3;
        hits.emplace_back(rank, key);
    }
    std::stable_sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    json out = json::array();
    for (const auto& hit : hits) {
        if (out.size() >= limit)
            break;
        const ConfigOptionDef& def = *print_config_def.get(hit.second);
        out.push_back({{"key", hit.second},
                       {"label", def.label},
                       {"category", def.category},
                       {"preset_type", preset_type_name(owners().at(hit.second))},
                       {"type", type_name(def.type)},
                       {"sidetext", def.sidetext}});
    }
    return out;
}

json to_json(const ConfigOptionDef& def, const ConfigOption& opt)
{
    if (def.type == coString)
        return static_cast<const ConfigOptionString&>(opt).value;
    if (def.type == coStrings)
        return static_cast<const ConfigOptionStrings&>(opt).values;
    if (def.type == coPoint3 || def.type == coPointsGroups || def.type == coIntsGroups)
        return opt.serialize();
    const ConfigOptionType t = element_type(def.type);
    const std::vector<std::string> texts = element_texts(def, opt);
    if (def.is_scalar())
        return element_json(t, texts.front());
    json arr = json::array();
    for (const std::string& text : texts)
        arr.push_back(element_json(t, text));
    return arr;
}

std::string from_json(const ConfigOptionDef& def, const json& value)
{
    try {
        if (def.type == coPoint3 || def.type == coPointsGroups || def.type == coIntsGroups)
            return element_text(coNone, value);
        if (def.type == coString)
            return escape_string_cstyle(element_text(coString, value));
        if (def.is_scalar())
            return element_text(def.type, value);
        if (value.is_string() && def.type != coStrings)
            return value.get<std::string>();
        if (!value.is_array())
            throw std::invalid_argument("an array is required");
        if (def.type == coStrings) {
            std::vector<std::string> strs;
            for (const json& v : value)
                strs.push_back(element_text(coString, v));
            return escape_strings_cstyle(strs);
        }
        std::string text;
        for (const json& v : value)
            text += (text.empty() ? "" : ",") + element_text(element_type(def.type), v);
        return text;
    } catch (const std::invalid_argument& e) {
        throw ToolError("INVALID_ARGUMENT", "Invalid value for \"" + def.opt_key + "\": " + e.what(),
                        {{"key", def.opt_key}, {"schema", value_schema(def)}});
    }
}

void check_range(const ConfigOptionDef& def, const ConfigOption& opt)
{
    const ConfigOptionType t = element_type(def.type);
    if ((t != coFloat && t != coInt && t != coPercent && t != coFloatOrPercent) || (def.min <= -FLT_MAX && def.max >= FLT_MAX))
        return;
    for (const std::string& text : element_texts(def, opt)) {
        if (text == "nil" || (t == coFloatOrPercent && !text.empty() && text.back() == '%'))
            continue;
        const double v = std::strtod(text.c_str(), nullptr);
        if (v < def.min || v > def.max)
            throw ToolError("INVALID_ARGUMENT",
                            "Value " + text + " is out of range for \"" + def.opt_key + "\" (" + def.label + "): allowed " +
                                (def.min > -FLT_MAX ? json(def.min).dump() : std::string("-inf")) + " to " +
                                (def.max < FLT_MAX ? json(def.max).dump() : std::string("inf")),
                            {{"key", def.opt_key}, {"min", def.min}, {"max", def.max}});
    }
}

} // namespace Slic3r::AISlicer
