// SPDX-License-Identifier: AGPL-3.0-only
#include "Schema.hpp"

#include "Registry.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

bool is_type(const json& v, const std::string& type)
{
    if (type == "object")  return v.is_object();
    if (type == "array")   return v.is_array();
    if (type == "string")  return v.is_string();
    if (type == "boolean") return v.is_boolean();
    if (type == "null")    return v.is_null();
    if (type == "number")  return v.is_number();
    if (type == "integer") {
        // Beyond 2^53 a value no longer round-trips through double and overflows the tools' conversions.
        constexpr std::int64_t LIMIT = std::int64_t(1) << 53;
        if (v.is_number_unsigned()) return v.get<std::uint64_t>() <= std::uint64_t(LIMIT);
        if (v.is_number_integer()) return v.get<std::int64_t>() >= -LIMIT && v.get<std::int64_t>() <= LIMIT;
        if (!v.is_number_float()) return false;
        const double d = v.get<double>();
        return std::isfinite(d) && std::floor(d) == d && std::fabs(d) <= double(LIMIT);
    }
    return false;
}

[[noreturn]] void fail(const std::string& path, const std::string& what)
{
    throw ToolError("INVALID_ARGUMENT", path + ": " + what, {{"path", path}});
}

bool matches(const json& schema, const json& value)
{
    try {
        validate(schema, value);
        return true;
    } catch (const ToolError&) {
        return false;
    }
}

void validate_object(const json& schema, const json& value, const std::string& path)
{
    if (auto req = schema.find("required"); req != schema.end())
        for (const json& key : *req)
            if (!value.contains(key.get<std::string>()))
                fail(path, "missing required property \"" + key.get<std::string>() + "\"");

    if (auto mp = schema.find("minProperties"); mp != schema.end() && value.size() < mp->get<std::size_t>())
        fail(path, "needs at least " + std::to_string(mp->get<std::size_t>()) + " properties");
    if (auto mp = schema.find("maxProperties"); mp != schema.end() && value.size() > mp->get<std::size_t>())
        fail(path, "allows at most " + std::to_string(mp->get<std::size_t>()) + " properties");

    const auto props      = schema.find("properties");
    const auto additional = schema.find("additionalProperties");
    for (auto it = value.begin(); it != value.end(); ++it) {
        const std::string child = path + "." + it.key();
        if (props != schema.end() && props->contains(it.key()))
            validate((*props)[it.key()], it.value(), child);
        else if (additional != schema.end()) {
            if (additional->is_boolean() && !additional->get<bool>())
                fail(child, "unknown property");
            if (additional->is_object())
                validate(*additional, it.value(), child);
        }
    }
}

void validate_array(const json& schema, const json& value, const std::string& path)
{
    if (auto mi = schema.find("minItems"); mi != schema.end() && value.size() < mi->get<std::size_t>())
        fail(path, "needs at least " + std::to_string(mi->get<std::size_t>()) + " items");
    if (auto ma = schema.find("maxItems"); ma != schema.end() && value.size() > ma->get<std::size_t>())
        fail(path, "allows at most " + std::to_string(ma->get<std::size_t>()) + " items");
    if (auto items = schema.find("items"); items != schema.end())
        for (std::size_t i = 0; i < value.size(); ++i)
            validate(*items, value[i], path + "[" + std::to_string(i) + "]");
}

void check_subschema(const json& s, const std::string& at, std::vector<std::string>& out)
{
    if (s.is_boolean())
        return;
    if (!s.is_object()) {
        out.push_back(at + ": a schema must be an object or a boolean, not " + std::string(s.type_name()));
        return;
    }
    const auto bad = [&](const std::string& what) { out.push_back(at + ": " + what); };
    static const std::set<std::string> TYPES{"object", "array", "string", "number", "integer", "boolean", "null"};
    if (auto t = s.find("type"); t != s.end()) {
        const json names = t->is_array() ? *t : json::array({*t});
        if (names.empty())
            bad("type is an empty list");
        for (const json& n : names)
            if (!n.is_string() || TYPES.count(n.get<std::string>()) == 0)
                bad("type " + n.dump() + " is not a JSON Schema type");
    }
    if (auto p = s.find("properties"); p != s.end()) {
        if (!p->is_object())
            bad("properties must be an object");
        else
            for (const auto& [name, sub] : p->items())
                check_subschema(sub, at + ".properties." + name, out);
    }
    if (auto r = s.find("required"); r != s.end()) {
        if (!r->is_array())
            bad("required must be a list");
        else
            for (const json& name : *r)
                if (!name.is_string())
                    bad("required lists a non-string " + name.dump());
                else if (auto p = s.find("properties"); p != s.end() && p->is_object() && !p->contains(name.get<std::string>()))
                    bad("required names " + name.dump() + ", which is not in properties");
    }
    for (const char* key : {"items", "additionalProperties", "not"})
        if (auto sub = s.find(key); sub != s.end())
            check_subschema(*sub, at + "." + key, out);
    for (const char* key : {"oneOf", "anyOf", "allOf"})
        if (auto list = s.find(key); list != s.end()) {
            if (!list->is_array() || list->empty())
                bad(std::string(key) + " must be a non-empty list");
            else
                for (std::size_t i = 0; i < list->size(); ++i)
                    check_subschema((*list)[i], at + "." + key + "[" + std::to_string(i) + "]", out);
        }
    if (auto e = s.find("enum"); e != s.end() && (!e->is_array() || e->empty()))
        bad("enum must be a non-empty list");
    for (const char* key : {"minimum", "maximum"})
        if (auto n = s.find(key); n != s.end() && !n->is_number())
            bad(std::string(key) + " must be a number");
    for (const char* key : {"minLength", "maxLength", "minItems", "maxItems", "minProperties", "maxProperties"})
        if (auto n = s.find(key); n != s.end() && !(n->is_number_integer() && n->get<std::int64_t>() >= 0))
            bad(std::string(key) + " must be a non-negative integer");
}

} // namespace

std::vector<std::string> schema_problems(const json& schema)
{
    std::vector<std::string> out;
    if (!schema.is_object() || schema.value("type", json()) != "object")
        out.push_back("$: an input schema must be {\"type\": \"object\", ...}");
    for (const char* key : {"oneOf", "anyOf", "allOf"})
        if (schema.is_object() && schema.contains(key))
            out.push_back(std::string("$: ") + key + " is not allowed at the top level");
    check_subschema(schema, "$", out);
    return out;
}

void validate(const json& schema, const json& value, const std::string& path)
{
    if (!schema.is_object())
        return; // `true`/absent schema accepts everything

    if (auto t = schema.find("type"); t != schema.end()) {
        bool ok = false;
        if (t->is_string())
            ok = is_type(value, t->get<std::string>());
        else
            for (const json& one : *t)
                ok = ok || is_type(value, one.get<std::string>());
        if (!ok)
            fail(path, "expected " + t->dump() + ", got " + std::string(value.type_name()));
    }
    if (auto e = schema.find("enum"); e != schema.end()) {
        bool found = false;
        for (const json& option : *e)
            found = found || option == value;
        if (!found)
            fail(path, "must be one of " + e->dump());
    }
    if (auto c = schema.find("const"); c != schema.end() && *c != value)
        fail(path, "must be " + c->dump());

    if (value.is_number()) {
        const double d = value.get<double>();
        if (auto mn = schema.find("minimum"); mn != schema.end() && d < mn->get<double>())
            fail(path, "must be >= " + mn->dump());
        if (auto mx = schema.find("maximum"); mx != schema.end() && d > mx->get<double>())
            fail(path, "must be <= " + mx->dump());
    }
    if (value.is_string()) {
        const std::size_t length = value.get_ref<const std::string&>().size();
        if (auto ml = schema.find("minLength"); ml != schema.end() && length < ml->get<std::size_t>())
            fail(path, "is too short");
        if (auto ml = schema.find("maxLength"); ml != schema.end() && length > ml->get<std::size_t>())
            fail(path, "is longer than " + std::to_string(ml->get<std::size_t>()) + " bytes");
    }
    if (value.is_object())
        validate_object(schema, value, path);
    if (value.is_array())
        validate_array(schema, value, path);

    if (auto one = schema.find("oneOf"); one != schema.end()) {
        int n = 0;
        for (const json& alt : *one)
            n += matches(alt, value) ? 1 : 0;
        if (n != 1)
            fail(path, n == 0 ? "matches none of the allowed forms" : "matches more than one allowed form");
    }
    if (auto any = schema.find("anyOf"); any != schema.end()) {
        bool ok = false;
        for (const json& alt : *any)
            ok = ok || matches(alt, value);
        if (!ok)
            fail(path, "matches none of the allowed forms");
    }
}

} // namespace Slic3r::AISlicer
