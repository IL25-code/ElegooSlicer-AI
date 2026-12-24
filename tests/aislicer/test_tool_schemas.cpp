// SPDX-License-Identifier: AGPL-3.0-only
// Every registered tool's input schema passes schema_problems, so no client drops a tool for its
// schema (model.add_part and model.set_part_type once were). Links the GUI library for the tools.
#include <Registry.hpp>
#include <Schema.hpp>
#include <tools/Tools.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "../../src/dev-utils/CrashReporter.h"

// MainFrame (pulled in by the tools) calls this; the real one lives in the app DLL with sentry.
void CrashReporter::close() {}

using namespace Slic3r::AISlicer;
using json = nlohmann::json;

TEST_CASE("Every tool's input schema is one Claude's API accepts", "[AISlicer]")
{
    Registry registry;
    register_all_tools(registry);
    const json tools = registry.describe()["tools"];
    CHECK(tools.size() >= 70);
    for (const json& tool : tools) {
        INFO(tool["name"].get<std::string>());
        CHECK(schema_problems(tool["input_schema"]) == std::vector<std::string>{});
    }
    CHECK(registry.find("model.add_part") != nullptr);
    CHECK(registry.find("model.set_part_type") != nullptr);
}

// The MCP adapter lists these tools while the slicer is closed. After changing a tool, run this test
// once with AISLICER_UPDATE_TOOLS=1 to rewrite the file, then rebuild the adapter.
TEST_CASE("The MCP adapter's bundled tool list matches the registered tools", "[AISlicer]")
{
    Registry registry;
    register_all_tools(registry);
    const json described = registry.describe();
    if (std::getenv("AISLICER_UPDATE_TOOLS") != nullptr) {
        std::ofstream out(AISLICER_BUNDLED_TOOLS);
        out << described.dump(1) << '\n';
        REQUIRE(out.flush().good());
    }
    std::ifstream in(AISLICER_BUNDLED_TOOLS);
    REQUIRE(in.good());
    const json bundled = json::parse(in).at("tools");
    for (const json& tool : described["tools"]) {
        INFO(tool["name"].get<std::string>());
        CHECK(std::count(bundled.begin(), bundled.end(), tool) == 1);
    }
    CHECK(bundled.size() == described["tools"].size());
}
