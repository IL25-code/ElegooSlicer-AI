// SPDX-License-Identifier: AGPL-3.0-only
#include "Registry.hpp"

#include "Schema.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>

namespace Slic3r::AISlicer {

namespace {

bool valid_tool_name(const std::string& name)
{
    return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
    });
}

} // namespace

void Registry::add(ToolDef def)
{
    if (!valid_tool_name(def.name))
        throw std::invalid_argument("Invalid tool name \"" + def.name + "\"");
    if (!def.run)
        throw std::invalid_argument("Tool \"" + def.name + "\" has no body");
    const std::string name = def.name;
    if (!m_tools.emplace(name, std::move(def)).second)
        throw std::invalid_argument("Tool \"" + name + "\" is registered twice");
}

const ToolDef* Registry::find(const std::string& name) const
{
    auto it = m_tools.find(name);
    return it == m_tools.end() ? nullptr : &it->second;
}

json Registry::describe() const
{
    json tools = json::array();
    for (const auto& [name, def] : m_tools) {
        json t = {{"name", name},
                  {"title", def.title},
                  {"description", def.description},
                  {"input_schema", def.input_schema},
                  {"read_only", def.read_only},
                  {"destructive", def.destructive},
                  {"idempotent", def.idempotent}};
        if (!def.output_schema.is_null())
            t["output_schema"] = def.output_schema;
        tools.push_back(std::move(t));
    }
    return {{"tools", std::move(tools)}};
}

json call_tool(const ToolDef& tool, json args, CallContext& ctx)
{
    if (args.is_null())
        args = json::object();
    if (args.is_object())
        args.erase("_meta");
    validate(tool.input_schema, args);

    ToolResult r = tool.run(args, ctx);
    json       out = {{"content", std::move(r.content)}};
    if (!r.images.empty()) {
        json images = json::array();
        for (const Image& img : r.images)
            images.push_back({{"mime", img.mime}, {"data", img.data_base64}});
        out["images"] = std::move(images);
    }
    if (!ctx.diagnostics.empty())
        out["diagnostics"] = ctx.diagnostics;
    return out;
}

} // namespace Slic3r::AISlicer
