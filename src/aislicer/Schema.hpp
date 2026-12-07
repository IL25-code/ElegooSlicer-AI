// SPDX-License-Identifier: AGPL-3.0-only
// Validation of tool arguments against the tool's JSON Schema, so the schema the agent sees is the
// only definition of what a tool accepts.
#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace Slic3r::AISlicer {

// Throws ToolError(INVALID_ARGUMENT) naming the first offending location.
// Supported keywords (the subset AISlicer schemas use): type (string or list; "integer" accepts
// integral numbers up to 2^53 in magnitude), enum, const, required, properties,
// additionalProperties (bool or schema), minProperties, maxProperties, items, minItems, maxItems,
// minimum, maximum, minLength, maxLength (bytes), oneOf, anyOf.
// Annotations (default, description, title, x-*) are ignored.
void validate(const nlohmann::json& schema, const nlohmann::json& value, const std::string& path = "$");

// What makes a tool's input schema unusable for MCP clients ("<location>: <problem>", empty when
// none). Claude's API checks input schemas against JSON Schema draft 2020-12 and drops a tool whose
// schema fails (a property schema that is a list, not an object or boolean, for example). Checks:
// the root is {"type": "object"} (a top-level oneOf, as model.delete has, is accepted); every
// subschema is an object or boolean; type, properties, items, additionalProperties, not, oneOf/anyOf/allOf, required, enum
// and the numeric limits have their draft 2020-12 forms; required names are listed properties.
std::vector<std::string> schema_problems(const nlohmann::json& schema);

} // namespace Slic3r::AISlicer
