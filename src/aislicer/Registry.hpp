// SPDX-License-Identifier: AGPL-3.0-only
// AISlicer automation core: tool definitions and the registry the RPC server serves.
// Wire contract: docs/plan/08-core-protocol.md. Error codes: docs/plan/02-architecture.md §7.
#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

using json = nlohmann::json;

// A tool failure the agent should see. `code` is an aislicer_code such as INVALID_ARGUMENT.
class ToolError : public std::runtime_error
{
public:
    ToolError(std::string code, const std::string& message, json details = json::object())
        : std::runtime_error(message), m_code(std::move(code)), m_details(std::move(details))
    {}
    const std::string& code() const { return m_code; }
    const json&        details() const { return m_details; }

private:
    std::string m_code;
    json        m_details;
};

struct Image
{
    std::string mime;
    std::string data_base64;
};

struct ToolResult
{
    json               content = json::object();
    std::vector<Image> images;
};

// State of one tool call, shared between the RPC server and the tool body.
struct CallContext
{
    std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    // Sends a progress notification when the client passed a progress token; a no-op otherwise.
    std::function<void(double progress, double total, const std::string& message)> progress =
        [](double, double, const std::string&) {};
    // Captured prompts and warnings ({kind, message, answer?}), returned with the result or error.
    json diagnostics = json::array();

    bool is_cancelled() const { return cancelled->load(std::memory_order_acquire); }
};

struct ToolDef
{
    std::string name; // [a-z0-9_.], for example "model.import"
    std::string title;
    std::string description;
    json        input_schema = {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}};
    json        output_schema; // null when the tool declares none
    bool        read_only   = true;
    bool        destructive = false;
    bool        idempotent  = true;
    std::function<ToolResult(const json& args, CallContext& ctx)> run;
};

class Registry
{
public:
    // Throws std::invalid_argument for a malformed name, a missing body or a duplicate.
    void           add(ToolDef def);
    const ToolDef* find(const std::string& name) const;
    // The rpc.describe result: {"tools": [...]}.
    json describe() const;

private:
    std::map<std::string, ToolDef> m_tools;
};

// Validates `args` against the tool's input schema (without `_meta`), runs it and builds the
// rpc result {content, images?, diagnostics?}. Throws ToolError; other exceptions become INTERNAL
// in the caller.
json call_tool(const ToolDef& tool, json args, CallContext& ctx);

} // namespace Slic3r::AISlicer
