// SPDX-License-Identifier: AGPL-3.0-only
#include "PlateSettings.hpp"

#include "Registry.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/ParameterUtils.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

const char* const PRINT_SEQUENCES[] = {"default", "by layer", "by object"};
const char* const SPIRAL_MODES[]    = {"default", "on", "off"};

int index_of(const char* const (&names)[3], const std::string& name)
{
    for (int i = 0; i < 3; ++i)
        if (name == names[i])
            return i;
    throw ToolError("INVALID_ARGUMENT", "Unknown value \"" + name + "\"");
}

BedType parse_bed_type(const std::string& name, const std::vector<std::string>& unsupported_labels)
{
    if (name == "default")
        return btDefault;
    const ConfigOptionDef* def   = print_config_def.get("curr_bed_type");
    const auto             found = std::find(def->enum_values.begin(), def->enum_values.end(), name);
    if (found == def->enum_values.end())
        throw ToolError("INVALID_ARGUMENT", "Unknown bed type \"" + name + "\"");
    // The Plate Settings dialog leaves out the labels the printer model does not support.
    const size_t k = size_t(found - def->enum_values.begin());
    if (k < def->enum_labels.size() &&
        std::find(unsupported_labels.begin(), unsupported_labels.end(), def->enum_labels[k]) != unsupported_labels.end())
        throw ToolError("INVALID_ARGUMENT", "This printer does not offer the bed type \"" + name + "\"");
    return BedType(ConfigOptionEnum<BedType>::get_enum_values().at(name));
}

std::vector<int> parse_slots(const json& slots, std::size_t filaments)
{
    std::vector<int> out;
    std::set<int>    seen;
    for (const json& s : slots) {
        const int slot = s.get<int>();
        if (slot < 1 || size_t(slot) > filaments || !seen.insert(slot).second)
            throw ToolError("INVALID_ARGUMENT", "A print order lists filament slots 1 to " + std::to_string(filaments) + ", each once");
        out.push_back(slot);
    }
    return out;
}

} // namespace

std::string bed_type_name(BedType type)
{
    if (type == btDefault)
        return "default";
    for (const auto& [name, value] : ConfigOptionEnum<BedType>::get_enum_values())
        if (value == int(type))
            return name;
    return "default";
}

json plate_settings_json(const PlateSettings& s)
{
    json other = json::array();
    for (const LayerPrintSequence& r : s.other_layers_print_sequence)
        other.push_back({{"from_layer", r.first.first}, {"to_layer", r.first.second}, {"sequence", r.second}});
    return {{"bed_type", bed_type_name(s.bed_type)},
            {"print_sequence", PRINT_SEQUENCES[s.print_sequence]},
            {"first_layer_print_sequence", s.first_layer_print_sequence},
            {"other_layers_print_sequence", other},
            {"spiral_mode", SPIRAL_MODES[s.spiral_mode]}};
}

PlateSettings apply_plate_settings_args(const PlateSettings& current, const json& args, std::size_t filaments,
                                        const std::vector<std::string>& unsupported_bed_labels)
{
    PlateSettings s = current;
    if (args.contains("bed_type"))
        s.bed_type = parse_bed_type(args["bed_type"], unsupported_bed_labels);
    if (args.contains("print_sequence"))
        s.print_sequence = index_of(PRINT_SEQUENCES, args["print_sequence"]);
    if (args.contains("spiral_mode"))
        s.spiral_mode = index_of(SPIRAL_MODES, args["spiral_mode"]);
    if (args.contains("first_layer_print_sequence"))
        s.first_layer_print_sequence = parse_slots(args["first_layer_print_sequence"], filaments);
    if (args.contains("other_layers_print_sequence")) {
        s.other_layers_print_sequence.clear();
        for (const json& range : args["other_layers_print_sequence"]) {
            const int from = range["from_layer"], to = range["to_layer"];
            if (from > to)
                throw ToolError("INVALID_ARGUMENT", "A layer range starts after it ends");
            s.other_layers_print_sequence.push_back({{from, to}, parse_slots(range["sequence"], filaments)});
        }
    }
    return s;
}

} // namespace Slic3r::AISlicer
