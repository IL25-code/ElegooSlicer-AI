// SPDX-License-Identifier: AGPL-3.0-only
#include <Registry.hpp>
#include <Schema.hpp>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>

using Slic3r::AISlicer::ToolError;
using Slic3r::AISlicer::validate;
using json = nlohmann::json;

namespace {

// The model.import schema from docs/plan/03-tool-catalog.md.
const json import_schema = json::parse(R"({
  "type": "object", "required": ["paths"],
  "properties": {
    "paths": {"type": "array", "minItems": 1, "items": {"type": "string"}},
    "as_single_object": {"type": "boolean", "default": false},
    "plate": {"type": "integer", "minimum": 0}
  },
  "additionalProperties": false
})");

const json plate_schema = json::parse(R"({
  "type": "object",
  "properties": {"plate": {"oneOf": [{"type": "integer", "minimum": 0}, {"const": "all"}]}},
  "additionalProperties": false
})");

std::string error_of(const json& schema, const json& value)
{
    try {
        validate(schema, value);
    } catch (const ToolError& e) {
        CHECK(e.code() == "INVALID_ARGUMENT");
        return e.what();
    }
    return {};
}

} // namespace

TEST_CASE("Arguments that satisfy the schema are accepted", "[AISlicer]")
{
    CHECK(error_of(import_schema, {{"paths", {"/tmp/cube.stl"}}}).empty());
    CHECK(error_of(import_schema, {{"paths", {"a.stl"}}, {"plate", 2}, {"as_single_object", true}}).empty());
}

TEST_CASE("A missing required property is reported by name", "[AISlicer]")
{
    CHECK(error_of(import_schema, json::object()) == "$: missing required property \"paths\"");
}

TEST_CASE("An unknown property is rejected when additionalProperties is false", "[AISlicer]")
{
    CHECK(error_of(import_schema, {{"paths", {"a.stl"}}, {"pathz", 1}}) == "$.pathz: unknown property");
}

TEST_CASE("Type and range and size violations name the offending location", "[AISlicer]")
{
    CHECK(error_of(import_schema, {{"paths", "a.stl"}}).rfind("$.paths: expected", 0) == 0);
    CHECK(error_of(import_schema, {{"paths", json::array()}}) == "$.paths: needs at least 1 items");
    CHECK(error_of(import_schema, {{"paths", {1}}}).rfind("$.paths[0]: expected", 0) == 0);
    CHECK(error_of(import_schema, {{"paths", {"a"}}, {"plate", -1}}) == "$.plate: must be >= 0");
}

TEST_CASE("An integer property accepts integral floats only", "[AISlicer]")
{
    CHECK(error_of(import_schema, {{"paths", {"a"}}, {"plate", 1.0}}).empty());
    CHECK_FALSE(error_of(import_schema, {{"paths", {"a"}}, {"plate", 1.5}}).empty());
}

TEST_CASE("oneOf accepts exactly one matching form", "[AISlicer]")
{
    CHECK(error_of(plate_schema, {{"plate", 0}}).empty());
    CHECK(error_of(plate_schema, {{"plate", "all"}}).empty());
    CHECK(error_of(plate_schema, {{"plate", "some"}}) == "$.plate: matches none of the allowed forms");
}

TEST_CASE("Length, count and integer magnitude limits are enforced", "[AISlicer]")
{
    const json schema = json::parse(R"({
      "type": "object",
      "properties": {
        "name": {"type": "string", "maxLength": 3},
        "map": {"type": "object", "maxProperties": 1},
        "n": {"type": "integer"}
      }
    })");
    CHECK(error_of(schema, {{"name", "abc"}}).empty());
    CHECK(error_of(schema, {{"name", "abcd"}}) == "$.name: is longer than 3 bytes");
    CHECK(error_of(schema, {{"map", {{"a", 1}, {"b", 2}}}}) == "$.map: allows at most 1 properties");
    CHECK(error_of(schema, {{"n", 9007199254740992LL}}).empty());
    CHECK_FALSE(error_of(schema, {{"n", 9007199254740993ULL}}).empty());
    CHECK_FALSE(error_of(schema, {{"n", 1e300}}).empty());
}
