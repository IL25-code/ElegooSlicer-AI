// SPDX-License-Identifier: AGPL-3.0-only
// settings.* tools, preset scope (docs/plan/03-tool-catalog.md, "Settings and presets").
#include "Tools.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../PathPolicy.hpp"
#include "../Registry.hpp"
#include "../SettingsSchema.hpp"

#include <chrono>
#include <cstddef>
#include <exception>
#include <libslic3r/Config.hpp>
#include <libslic3r/Utils.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <slic3r/GUI/format.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/I18N.hpp>
#include <slic3r/GUI/Tab.hpp>

#include <boost/log/trivial.hpp>

#include <algorithm>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <wx/string.h>

namespace Slic3r::AISlicer {

namespace {

const json PRESET_TYPE_ENUM = json::array({"print", "filament", "printer"});

json scope_schema()
{
    return {{"type", "object"},
            {"required", {"preset_type"}},
            {"properties", {{"preset_type", {{"enum", PRESET_TYPE_ENUM}}}}},
            {"additionalProperties", false},
            {"description", "The edited preset of this type (the one the settings tab shows). Default: the preset that owns each key."}};
}

json keys_schema() { return {{"type", "array"}, {"minItems", 1}, {"maxItems", 500}, {"items", {{"type", "string"}, {"maxLength", 200}}}}; }

Preset::Type preset_enum(PresetType t)
{
    switch (t) {
    case PresetType::Print: return Preset::TYPE_PRINT;
    case PresetType::Filament: return Preset::TYPE_FILAMENT;
    default: return Preset::TYPE_PRINTER;
    }
}

PresetCollection& collection(PresetType t)
{
    PresetBundle& b = *GUI::wxGetApp().preset_bundle;
    switch (t) {
    case PresetType::Print: return b.prints;
    case PresetType::Filament: return b.filaments;
    default: return b.printers;
    }
}

// The owning preset type of `key`, checked against the call's scope.
PresetType owner_in_scope(const std::string& key, const json& args)
{
    setting_def(key); // unknown keys fail here
    const PresetType owner = *preset_type_of(key);
    if (args.contains("scope") && parse_preset_type(args["scope"]["preset_type"]) != owner)
        throw ToolError("INVALID_ARGUMENT",
                        "\"" + key + "\" is a " + preset_type_name(owner) + " setting, not a " +
                            args["scope"]["preset_type"].get<std::string>() + " setting",
                        {{"key", key}});
    return owner;
}

json value_of(const ConfigOptionDef& def, const DynamicPrintConfig& config)
{
    const ConfigOption* opt = config.option(def.opt_key);
    if (opt == nullptr)
        return nullptr;
    if (is_credential(def.opt_key))
        return opt->serialize().empty() ? "<empty>" : "<set>";
    return to_json(def, *opt);
}

void register_search(Registry& registry)
{
    ToolDef t;
    t.name        = "settings.search";
    t.title       = "Search settings";
    t.description = "Find print, filament and printer setting keys by words in their key, label or tooltip. "
                    "Use settings.describe for a key's type, range and default.";
    t.input_schema = {{"type", "object"},
                      {"required", {"query"}},
                      {"properties",
                       {{"query", {{"type", "string"}, {"maxLength", 1000}}},
                        {"preset_type", {{"enum", PRESET_TYPE_ENUM}}},
                        {"mode", {{"enum", {"simple", "advanced", "expert", "develop"}}, {"description", "Only settings shown up to this mode"}}},
                        {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}, {"default", 25}}}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext&) {
        std::optional<PresetType> type;
        if (args.contains("preset_type"))
            type = parse_preset_type(args["preset_type"]);
        ToolResult r;
        r.content = {{"settings", search(args["query"], type, args.value("mode", std::string()), args.value("limit", 25))}};
        return r;
    };
    registry.add(std::move(t));
}

void register_describe(Registry& registry)
{
    ToolDef t;
    t.name        = "settings.describe";
    t.title       = "Describe settings";
    t.description = "Type, JSON Schema of the value, range, enum values, default, tooltip and owning preset of setting keys.";
    t.input_schema = {{"type", "object"},
                      {"required", {"keys"}},
                      {"properties", {{"keys", keys_schema()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext&) {
        ToolResult r;
        r.content = {{"settings", json::object()}};
        for (const std::string key : args["keys"])
            r.content["settings"][key] = describe(key);
        return r;
    };
    registry.add(std::move(t));
}

void register_get(Registry& registry)
{
    ToolDef t;
    t.name        = "settings.get";
    t.title       = "Read settings";
    t.description = "Current values of setting keys in the edited presets, including unsaved edits. "
                    "Printer host credentials are returned as \"<set>\" or \"<empty>\".";
    t.input_schema = {{"type", "object"},
                      {"required", {"keys"}},
                      {"properties", {{"keys", keys_schema()}, {"scope", scope_schema()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                json out = json::object();
                // Computing the dirty list compares whole presets: once per preset type, not per key.
                std::map<PresetType, std::vector<std::string>> dirty;
                for (const std::string key : args["keys"]) {
                    const PresetType  owner = owner_in_scope(key, args);
                    PresetCollection& coll  = collection(owner);
                    const Preset&     ed    = coll.get_edited_preset();
                    auto              d     = dirty.find(owner);
                    if (d == dirty.end())
                        d = dirty.emplace(owner, coll.current_dirty_options()).first;
                    out[key] = {{"value", value_of(setting_def(key), ed.config)},
                                {"preset_type", preset_type_name(owner)},
                                {"preset", ed.name},
                                {"is_dirty", std::find(d->second.begin(), d->second.end(), key) != d->second.end()}};
                }
                return json{{"settings", out}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    registry.add(std::move(t));
}

struct Change
{
    const ConfigOptionDef* def;
    PresetType             owner;
    std::string            text;     // serialized new value
    std::string            previous; // serialized old value, to revert
};

// Validates every value before anything is written, so a bad batch changes nothing.
std::vector<Change> prepare(const json& args)
{
    std::map<PresetType, DynamicPrintConfig> scratch;
    std::vector<Change>                      changes;
    for (const auto& [key, value] : args["values"].items()) {
        const PresetType       owner = owner_in_scope(key, args);
        const ConfigOptionDef& def   = setting_def(key);
        if (is_credential(key))
            throw ToolError("PERMISSION_DENIED", "\"" + key + "\" is a printer connection setting; only the user sets it in AISlicer",
                            {{"key", key}});
        if (is_connection_setting(key))
            throw ToolError("PERMISSION_DENIED", "\"" + key + "\" chooses how prints reach the printer; only the user changes it in AISlicer",
                            {{"key", key}});
        if (def.readonly)
            throw ToolError("PERMISSION_DENIED", "\"" + key + "\" is read-only", {{"key", key}});
        if (!scratch.count(owner))
            scratch.emplace(owner, collection(owner).get_edited_preset().config);
        DynamicPrintConfig& cfg      = scratch.at(owner);
        const std::string   text     = from_json(def, value);
        const ConfigOption* old      = cfg.option(key);
        const std::string   previous = old != nullptr ? old->serialize() : std::string();
        try {
            cfg.set_deserialize_strict(key, text);
        } catch (const ConfigurationError& e) {
            throw ToolError("INVALID_ARGUMENT", e.what(), {{"key", key}, {"schema", value_schema(def)}});
        }
        check_range(def, *cfg.option(key));
        if (is_file_setting(key) && !cfg.opt_string(key).empty())
            check_read_path(default_path_policy(data_dir()), cfg.opt_string(key));
        changes.push_back({&def, owner, text, previous});
    }
    return changes;
}

json apply(const json& args, CallContext& ctx)
{
    const std::vector<Change> changes = prepare(args);

    std::vector<std::string> code_keys;
    for (const Change& c : changes)
        if (needs_confirmation(*c.def))
            code_keys.push_back(c.def->opt_key);

    std::map<PresetType, DynamicPrintConfig> before;
    for (const Change& c : changes)
        if (!before.count(c.owner))
            before.emplace(c.owner, collection(c.owner).get_edited_preset().config);

    json applied = json::object();
    if (args.value("dry_run", false)) {
        for (const Change& c : changes)
            applied[c.def->opt_key] = {{"previous", value_of(*c.def, before.at(c.owner))}, {"value", args["values"][c.def->opt_key]}};
        return {{"applied", applied}, {"dry_run", true}, {"needs_confirmation", code_keys}};
    }

    if (!code_keys.empty()) {
        // The user decides on what will run, so each new value is shown, not only its key.
        constexpr std::size_t SHOWN = 400;
        wxString         list;
        for (const Change& c : changes) {
            if (!needs_confirmation(*c.def))
                continue;
            wxString value = wxString::FromUTF8(c.text);
            if (value.length() > SHOWN)
                // TRN Marks a setting value cut short in a confirmation dialog.
                value = value.Left(SHOWN) + " " + _L("[shortened]");
            list += "\n\n" + wxString::FromUTF8(c.def->opt_key) + " = " + value;
        }
        // TRN %1% is a list of setting keys with their new values, as "key = value" paragraphs.
        const wxString msg = GUI::format_wxstr(_L("An AI agent wants to change settings that run code on this computer or on the printer:%1%\n\nAllow this change?"), list);
        if (!confirm_with_human(_L("Confirm AI agent change"), msg)) {
            std::string keys;
            for (const std::string& k : code_keys)
                keys += (keys.empty() ? "" : ", ") + k;
            throw ToolError("CONFIRMATION_DECLINED", "The user did not allow changing " + keys, {{"keys", code_keys}});
        }
    }

    std::map<PresetType, std::vector<std::pair<std::string, std::string>>> groups, undo;
    for (const Change& c : changes) {
        groups[c.owner].emplace_back(c.def->opt_key, c.text);
        undo[c.owner].emplace_back(c.def->opt_key, c.previous);
    }

    AutomationScope         scope(ctx);
    std::vector<PresetType> done;
    for (auto& [owner, values] : groups) {
        GUI::Tab* tab = GUI::wxGetApp().get_tab(preset_enum(owner));
        if (tab == nullptr)
            throw ToolError("PRECONDITION_FAILED", std::string("The ") + preset_type_name(owner) + " settings tab is not available");
        try {
            tab->apply_preset_config_values(values);
            done.push_back(owner);
        } catch (const std::exception& e) {
            // The failing tab restored its own preset; put back the presets written before it.
            for (PresetType t : done) {
                try {
                    GUI::wxGetApp().get_tab(preset_enum(t))->apply_preset_config_values(undo[t]);
                } catch (const std::exception& revert) {
                    BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: could not revert " << preset_type_name(t) << " settings: " << revert.what();
                }
            }
            throw ToolError(dynamic_cast<const std::invalid_argument*>(&e) != nullptr ? "INVALID_ARGUMENT" : "INTERNAL", e.what());
        }
    }

    json side_effects = json::array();
    for (auto& [owner, old_config] : before) {
        const DynamicPrintConfig& now = collection(owner).get_edited_preset().config;
        for (const std::string& key : old_config.diff(now))
            if (!args["values"].contains(key))
                side_effects.push_back(key);
    }
    for (const Change& c : changes)
        applied[c.def->opt_key] = {{"previous", value_of(*c.def, before.at(c.owner))},
                                   {"value", value_of(*c.def, collection(c.owner).get_edited_preset().config)}};
    return {{"applied", applied}, {"side_effects", side_effects}};
}

void register_set(Registry& registry)
{
    ToolDef t;
    t.name        = "settings.set";
    t.title       = "Change settings";
    t.description = "Change settings of the edited print, filament or printer preset, as typing them in the settings tab "
                    "would: the preset becomes modified (unsaved). The whole batch is validated first; nothing changes "
                    "when any value is rejected. Values take the JSON form settings.describe shows, or Orca's text form "
                    "as a string. Settings that run code (post_process, *_gcode) need the user's confirmation on screen. "
                    "To undo, call again with the returned previous values.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"values"}},
                      {"properties",
                       {{"values", {{"type", "object"}, {"minProperties", 1}, {"maxProperties", 500}}},
                        {"scope", scope_schema()},
                        {"dry_run", {{"type", "boolean"}, {"default", false}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui([&] { return apply(args, ctx); }, ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    registry.add(std::move(t));
}

} // namespace

void register_settings_tools(Registry& registry)
{
    register_search(registry);
    register_describe(registry);
    register_get(registry);
    register_set(registry);
}

} // namespace Slic3r::AISlicer
