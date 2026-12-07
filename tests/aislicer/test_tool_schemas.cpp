// SPDX-License-Identifier: AGPL-3.0-only
// Every registered tool's input schema passes schema_problems, so no client drops a tool for its
// schema (model.add_part and model.set_part_type once were). Links the GUI library for the tools.
#include <Registry.hpp>
#include <Schema.hpp>
#include <tools/Tools.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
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
