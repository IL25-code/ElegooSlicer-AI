// SPDX-License-Identifier: AGPL-3.0-only
#include <Registry.hpp>
#include <Schema.hpp>

#include "fuzz_utils.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

using Slic3r::AISlicer::schema_problems;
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

namespace {

// Schemas shaped like the tools' own: bounded strings, arrays and integers, enums, oneOf, nesting.
const json fuzz_schemas[] = {
    json::parse(R"({"type": "object", "required": ["path"], "additionalProperties": false, "properties": {
        "path": {"type": "string", "minLength": 1, "maxLength": 64},
        "plate": {"oneOf": [{"type": "integer", "minimum": 0, "maximum": 1000}, {"const": "all"}]},
        "overwrite": {"type": "boolean"},
        "timeout_ms": {"type": "integer", "minimum": 1, "maximum": 3600000},
        "keys": {"type": "array", "minItems": 1, "maxItems": 8, "items": {"type": "string", "minLength": 1, "maxLength": 16}}}})"),
    json::parse(R"({"type": "object", "required": ["target", "state"], "additionalProperties": false, "properties": {
        "target": {"type": "object", "required": ["object_id"], "additionalProperties": false, "properties": {
            "object_id": {"type": "integer", "minimum": 0},
            "volume_ids": {"type": "array", "maxItems": 4, "items": {"type": "integer", "minimum": 0}}}},
        "state": {"enum": ["enforce", "block", "none"]},
        "direction": {"type": "array", "minItems": 3, "maxItems": 3, "items": {"type": "number", "minimum": -1, "maximum": 1}}}})"),
};

// The rules of the keywords these schemas use, written apart from Schema.cpp: the oracle the
// validator is checked against.
bool within(const json& s, const json& v)
{
    if (s.contains("oneOf")) {
        int n = 0;
        for (const json& alt : s["oneOf"])
            n += within(alt, v) ? 1 : 0;
        return n == 1;
    }
    if (s.contains("const"))
        return v == s["const"];
    if (s.contains("enum"))
        return std::find(s["enum"].begin(), s["enum"].end(), v) != s["enum"].end();
    const std::string type = s.value("type", "");
    if (type == "boolean")
        return v.is_boolean();
    if (type == "integer" || type == "number") {
        if (!v.is_number())
            return false;
        const double       d     = v.get<double>();
        const std::int64_t limit = std::int64_t(1) << 53; // integers further out lose precision as doubles
        if (type == "integer") {
            if (v.is_number_unsigned() ? v.get<std::uint64_t>() > std::uint64_t(limit) :
                v.is_number_integer()  ? v.get<std::int64_t>() < -limit || v.get<std::int64_t>() > limit :
                                         std::floor(d) != d || std::fabs(d) > double(limit))
                return false;
        }
        return d >= s.value("minimum", -1e300) && d <= s.value("maximum", 1e300);
    }
    if (type == "string")
        return v.is_string() && v.get<std::string>().size() >= s.value("minLength", 0u) &&
               v.get<std::string>().size() <= s.value("maxLength", 1u << 30);
    if (type == "array") {
        if (!v.is_array() || v.size() < s.value("minItems", 0u) || v.size() > s.value("maxItems", 1u << 30))
            return false;
        return std::all_of(v.begin(), v.end(), [&](const json& item) { return within(s["items"], item); });
    }
    if (type == "object") {
        if (!v.is_object())
            return false;
        for (const json& key : s["required"])
            if (!v.contains(key.get<std::string>()))
                return false;
        for (auto it = v.begin(); it != v.end(); ++it)
            if (!s["properties"].contains(it.key()) || !within(s["properties"][it.key()], it.value()))
                return false;
        return true;
    }
    return true;
}

// A value for `s` that is often valid and often just outside a bound, sometimes anything at all.
json sample(aislicer_fuzz::Gen& g, const json& s)
{
    if (g.percent(5))
        return g.value(3);
    if (s.contains("oneOf"))
        return sample(g, s["oneOf"][std::size_t(g.below(s["oneOf"].size()))]);
    if (s.contains("const"))
        return s["const"];
    if (s.contains("enum"))
        return g.percent(90) ? s["enum"][std::size_t(g.below(s["enum"].size()))] : json(g.text(8));
    const std::string type = s.value("type", "");
    auto edge = [&](std::uint64_t lo, std::uint64_t hi) { // a size at or next to a bound
        const std::uint64_t pick[] = {lo, hi, lo == 0 ? 0 : lo - 1, hi + 1, lo + g.below(hi - lo + 1)};
        return pick[g.below(5)];
    };
    if (type == "boolean")
        return g.percent(50);
    if (type == "integer" || type == "number") {
        const double lo = s.value("minimum", -1e6), hi = s.value("maximum", 1e6);
        const double pick[] = {lo, hi, lo - 1, hi + 1, lo + double(g.below(1000)) / 1000.0 * (hi - lo), 0.5};
        const double d      = pick[g.below(6)];
        return type == "integer" && std::floor(d) == d && g.percent(80) ? json(std::int64_t(d)) : json(d);
    }
    if (type == "string")
        return std::string(std::size_t(edge(s.value("minLength", 0u), s.value("maxLength", 64u))), 'x');
    if (type == "array") {
        json a = json::array();
        for (std::uint64_t n = edge(s.value("minItems", 0u), s.value("maxItems", 8u)); n > 0; --n)
            a.push_back(sample(g, s["items"]));
        return a;
    }
    json o = json::object();
    for (auto it = s["properties"].begin(); it != s["properties"].end(); ++it)
        if (g.percent(60) || (std::find(s["required"].begin(), s["required"].end(), it.key()) != s["required"].end() && g.percent(95)))
            o[it.key()] = sample(g, it.value());
    if (g.percent(5))
        o[g.text(6)] = g.value(1);
    return o;
}

} // namespace

TEST_CASE("Validation agrees with the schema rules on fuzzed arguments", "[AISlicer][Fuzz]")
{
    aislicer_fuzz::Gen g(aislicer_fuzz::env_or("AISLICER_FUZZ_SEED", 1));
    const std::uint64_t iterations = aislicer_fuzz::env_or("AISLICER_FUZZ_ITERATIONS", 20000);
    std::size_t         accepted = 0, mismatches = 0;
    std::string         first_mismatch;
    for (std::uint64_t i = 0; i < iterations; ++i) {
        const json& schema = fuzz_schemas[i % 2];
        const json  value  = sample(g, schema);
        bool        ok     = false;
        try {
            validate(schema, value);
            ok = true;
        } catch (const ToolError& e) {
            if (e.code() != "INVALID_ARGUMENT" || std::string(e.what()).empty())
                FAIL("unexpected error " << e.code() << " for " << value.dump());
        }
        accepted += ok ? 1 : 0;
        if (ok != within(schema, value) && mismatches++ == 0)
            first_mismatch = value.dump(-1, ' ', false, json::error_handler_t::replace) + (ok ? " accepted" : " refused");
    }
    INFO("first mismatch: " << first_mismatch);
    CHECK(mismatches == 0);
    // Both outcomes are exercised.
    CHECK(accepted > iterations / 10);
    CHECK(accepted < iterations - iterations / 10);
}

TEST_CASE("schema_problems accepts well-formed input schemas", "[AISlicer]")
{
    CHECK(schema_problems(import_schema).empty());
    CHECK(schema_problems(plate_schema).empty());
    CHECK(schema_problems(json{{"type", "object"}, {"properties", {{"type", {{"type", "string"}, {"enum", {"part", "modifier"}}}}}}})
              .empty());
}

TEST_CASE("schema_problems names what Claude's API rejects", "[AISlicer]")
{
    // The model.add_part bug: a property named "type" whose schema was the bare list of names.
    const json list_property = {{"type", "object"}, {"properties", {{"type", {"part", "modifier"}}}}};
    CHECK(schema_problems(list_property) ==
          std::vector<std::string>{"$.properties.type: a schema must be an object or a boolean, not array"});
    CHECK_FALSE(schema_problems(json{{"type", "array"}}).empty());
    CHECK_FALSE(schema_problems(json{{"type", "object"}, {"oneOf", {json::object()}}}).empty());
    CHECK_FALSE(schema_problems(json{{"type", "object"}, {"properties", {{"a", {{"type", "float"}}}}}}).empty());
    CHECK_FALSE(schema_problems(json{{"type", "object"}, {"properties", {{"a", {{"items", {1}}}}}}}).empty());
    CHECK_FALSE(schema_problems(json{{"type", "object"}, {"properties", {{"a", {{"enum", json::array()}}}}}}).empty());
    CHECK_FALSE(schema_problems(json{{"type", "object"}, {"required", {"a"}}, {"properties", json::object()}}).empty());
    CHECK_FALSE(schema_problems(json{{"type", "object"}, {"properties", {{"a", {{"minLength", -1}}}}}}).empty());
}
