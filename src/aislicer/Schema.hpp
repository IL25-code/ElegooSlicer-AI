// SPDX-License-Identifier: AGPL-3.0-only
// Validation of tool arguments against the tool's JSON Schema, so the schema the agent sees is the
// only definition of what a tool accepts.
#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace Slic3r::AISlicer {

// Throws ToolError(INVALID_ARGUMENT) naming the first offending location.
// Supported keywords (the subset AISlicer schemas use): type (string or list; "integer" accepts
// integral numbers up to 2^53 in magnitude), enum, const, required, properties,
// additionalProperties (bool or schema), minProperties, maxProperties, items, minItems, maxItems,
// minimum, maximum, minLength, maxLength (bytes), oneOf, anyOf.
// Annotations (default, description, title, x-*) are ignored.
void validate(const nlohmann::json& schema, const nlohmann::json& value, const std::string& path = "$");

} // namespace Slic3r::AISlicer
