// SPDX-License-Identifier: AGPL-3.0-only
#include <Registry.hpp>
#include <Schema.hpp>
#include <SettingsSchema.hpp>

#include <libslic3r/Config.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::AISlicer;

namespace {

std::vector<std::string> settable_keys()
{
    std::vector<std::string> keys;
    for (const auto& [key, def] : print_config_def.options)
        if (preset_type_of(key))
            keys.push_back(key);
    return keys;
}

std::string code_of(const std::function<void()>& f)
{
    try {
        f();
    } catch (const ToolError& e) {
        return e.code();
    }
    return "OK";
}

} // namespace

TEST_CASE("Every preset setting's default round-trips through its JSON form", "[AISlicer][SettingsSchema]")
{
    const std::vector<std::string> keys = settable_keys();
    REQUIRE(keys.size() > 500);
    for (const std::string& key : keys) {
        const ConfigOptionDef& def = setting_def(key);
        CHECK(value_schema(def).is_object());
        if (!def.default_value)
            continue;
        const json value = to_json(def, *def.default_value);
        INFO(key << " = " << value.dump());
        // The generated schema accepts the value the option holds.
        CHECK_NOTHROW(validate(value_schema(def), value));
        DynamicPrintConfig config;
        CHECK_NOTHROW(config.set_deserialize_strict(key, from_json(def, value)));
        const ConfigOption* back = config.option(key);
        REQUIRE(back != nullptr);
        INFO(key << ": " << def.default_value->serialize() << " came back as " << back->serialize());
        // Equal values, or equal text where the option classes differ (a nullable def, a typed default).
        const bool same = *back == *def.default_value || back->serialize() == def.default_value->serialize();
        CHECK(same);
    }
}

TEST_CASE("Values are serialized the way the settings tab writes them", "[AISlicer][SettingsSchema]")
{
    CHECK(from_json(setting_def("layer_height"), 0.28) == "0.28");
    CHECK(from_json(setting_def("sparse_infill_density"), 15) == "15%");
    CHECK(from_json(setting_def("sparse_infill_density"), "15%") == "15%");
    CHECK(from_json(setting_def("enable_support"), true) == "1");
    CHECK(code_of([] { from_json(setting_def("enable_support"), "maybe"); }) == "OK"); // left to the strict parser
    CHECK(code_of([] { from_json(setting_def("layer_height"), json::array()); }) == "INVALID_ARGUMENT");
    CHECK(code_of([] { setting_def("layer_hight"); }) == "INVALID_ARGUMENT");
    CHECK(preset_type_of("layer_height") == PresetType::Print);
    CHECK(preset_type_of("nozzle_diameter") == PresetType::Printer);
    CHECK(preset_type_of("filament_type") == PresetType::Filament);
}

TEST_CASE("Out-of-range numbers are rejected with the allowed range", "[AISlicer][SettingsSchema]")
{
    const ConfigOptionDef& def = setting_def("sparse_infill_density");
    DynamicPrintConfig     config;
    config.set_deserialize_strict("sparse_infill_density", "150%");
    CHECK(code_of([&] { check_range(def, *config.option("sparse_infill_density")); }) == "INVALID_ARGUMENT");
    config.set_deserialize_strict("sparse_infill_density", "15%");
    CHECK(code_of([&] { check_range(def, *config.option("sparse_infill_density")); }) == "OK");
}

TEST_CASE("Code settings need confirmation and credentials are recognised", "[AISlicer][SettingsSchema]")
{
    CHECK(needs_confirmation(setting_def("machine_start_gcode")));
    CHECK(needs_confirmation(setting_def("post_process")));
    CHECK(needs_confirmation(setting_def("filament_start_gcode")));
    CHECK_FALSE(needs_confirmation(setting_def("layer_height")));
    CHECK(is_credential("printhost_apikey"));
    CHECK(is_credential("print_host"));
    CHECK(is_credential("flashforge_serial_number"));
    CHECK_FALSE(is_credential("printer_model"));
    CHECK(is_connection_setting("host_type"));
    CHECK(is_connection_setting("printer_agent"));
    CHECK_FALSE(is_connection_setting("printer_model"));
    CHECK(is_file_setting("bed_custom_texture"));
    CHECK_FALSE(is_file_setting("layer_height"));
}

TEST_CASE("Search ranks a key match first and honours the preset type", "[AISlicer][SettingsSchema]")
{
    const json hits = search("layer height", std::nullopt, "", 10);
    REQUIRE_FALSE(hits.empty());
    CHECK(hits[0]["key"] == "layer_height");
    for (const json& hit : search("temperature", PresetType::Filament, "", 50))
        CHECK(hit["preset_type"] == "filament");
    CHECK(search("layer", std::nullopt, "", 3).size() == 3);
    CHECK(code_of([] { search("x", std::nullopt, "wizard", 3); }) == "INVALID_ARGUMENT");
    const json d = describe("sparse_infill_density");
    CHECK(d["type"] == "percent");
    CHECK(d["max"] == 100);
    CHECK(d["preset_type"] == "print");
}
