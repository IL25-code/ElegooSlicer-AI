// SPDX-License-Identifier: AGPL-3.0-only
#include <catch2/catch_test_macros.hpp>

#include "PlateSettings.hpp"
#include "Registry.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/ParameterUtils.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <cstddef>
#include <string>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::AISlicer;

namespace {

std::string error_code(const PlateSettings& current, const json& args, size_t filaments = 2,
                       const std::vector<std::string>& unsupported = {})
{
    try {
        apply_plate_settings_args(current, args, filaments, unsupported);
    } catch (const ToolError& e) {
        return e.code();
    }
    return "";
}

} // namespace

TEST_CASE("Plate settings arguments keep the fields they leave out", "[AISlicer][PlateSettings]")
{
    PlateSettings current;
    current.bed_type                   = btPEI;
    current.first_layer_print_sequence = {2, 1};
    current.print_sequence             = 2;
    current.spiral_mode                = 2;

    const PlateSettings s = apply_plate_settings_args(current, {{"print_sequence", "by layer"}}, 2, {});
    CHECK(s.print_sequence == 1);
    CHECK(s.bed_type == btPEI);
    CHECK(s.first_layer_print_sequence == std::vector<int>{2, 1});
    CHECK(s.spiral_mode == 2);
}

TEST_CASE("Plate settings arguments map to the dialog's choices", "[AISlicer][PlateSettings]")
{
    const json args = {{"bed_type", "Textured PEI Plate"},
                       {"print_sequence", "default"},
                       {"spiral_mode", "off"},
                       {"first_layer_print_sequence", {2, 1}},
                       {"other_layers_print_sequence", {{{"from_layer", 2}, {"to_layer", 5}, {"sequence", {1, 2}}}}}};
    const PlateSettings s = apply_plate_settings_args(PlateSettings(), args, 2, {});
    CHECK(s.bed_type == btPTE);
    CHECK(s.print_sequence == 0);
    CHECK(s.spiral_mode == 2);
    CHECK(s.first_layer_print_sequence == std::vector<int>{2, 1});
    REQUIRE(s.other_layers_print_sequence.size() == 1);
    CHECK(s.other_layers_print_sequence[0] == LayerPrintSequence{{2, 5}, {1, 2}});
}

TEST_CASE("Plate settings arguments that the dialog cannot express are refused", "[AISlicer][PlateSettings]")
{
    const PlateSettings current;
    CHECK(error_code(current, {{"bed_type", "Glass Plate"}}) == "INVALID_ARGUMENT");
    CHECK(error_code(current, {{"first_layer_print_sequence", {3}}}) == "INVALID_ARGUMENT");
    CHECK(error_code(current, {{"first_layer_print_sequence", {1, 1}}}) == "INVALID_ARGUMENT");
    CHECK(error_code(current, {{"other_layers_print_sequence", {{{"from_layer", 6}, {"to_layer", 5}, {"sequence", {1}}}}}}) ==
          "INVALID_ARGUMENT");
    CHECK(error_code(current, {{"print_sequence", "by plate"}}) == "INVALID_ARGUMENT");
}

TEST_CASE("A bed type the printer model does not support is refused", "[AISlicer][PlateSettings]")
{
    // The printer model names unsupported bed types by their labels, as the plate settings dialog lists them.
    const ConfigOptionDef*   def       = print_config_def.get("curr_bed_type");
    const std::vector<std::string> unsupported = {def->enum_labels.at(0)};
    CHECK(error_code(PlateSettings(), {{"bed_type", def->enum_values.at(0)}}, 2, unsupported) == "INVALID_ARGUMENT");
    CHECK(error_code(PlateSettings(), {{"bed_type", def->enum_values.at(1)}}, 2, unsupported).empty());
}

TEST_CASE("Plate settings JSON names every bed type and choice", "[AISlicer][PlateSettings]")
{
    CHECK(bed_type_name(btDefault) == "default");
    for (int t = btDefault + 1; t < btCount; ++t) {
        const std::string name = bed_type_name(BedType(t));
        CHECK(name != "default");
        CHECK(apply_plate_settings_args(PlateSettings(), {{"bed_type", name}}, 1, {}).bed_type == BedType(t));
    }
    PlateSettings s;
    s.print_sequence = 2;
    s.spiral_mode    = 1;
    s.other_layers_print_sequence.push_back({{2, 3}, {1}});
    const json j = plate_settings_json(s);
    CHECK(j["print_sequence"] == "by object");
    CHECK(j["spiral_mode"] == "on");
    CHECK(j["bed_type"] == "default");
    CHECK(j["other_layers_print_sequence"][0]["to_layer"] == 3);
}
