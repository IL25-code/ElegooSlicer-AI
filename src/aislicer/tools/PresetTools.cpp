// SPDX-License-Identifier: AGPL-3.0-only
// presets.* and filaments.* tools (docs/plan/03-tool-catalog.md, "Settings and presets"). Selecting
// goes through the sidebar's preset combo box, as a click does, after the unsaved edits it would
// drop are resolved here the way the Unsaved Changes dialog resolves them. Like settings.set, preset
// changes take no undo snapshot (docs/plan/02-architecture.md §8).
#include "Tools.hpp"

#include "ModelAccess.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../Registry.hpp"
#include "../SettingsSchema.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/libslic3r.h>
#include <slic3r/GUI/GUI.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/I18N.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/PresetComboBoxes.hpp>
#include <slic3r/GUI/SavePresetDialog.hpp>
#include <slic3r/GUI/Tab.hpp>
#include <slic3r/GUI/format.hpp>

#include <boost/format.hpp>

#include <wx/event.h>
#include <wx/string.h>
#include <wx/window.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace {

enum class PresetNameStatus { Valid, Warning, Invalid };

// The rules of ElegooSlicer's SavePresetDialog::Item::update(), which checks the name inline, plus
// upstream Orca's control character check: the name comes from an agent.
PresetNameStatus check_preset_name(const PresetCollection& presets, const std::string& name, wxString& info)
{
    info.clear();
    const char* unusable_symbols = "<>[]:/\\|?*\"";
    if (name.find_first_of(unusable_symbols) != std::string::npos) {
        info = _L("Name is invalid;") + "\n" + _L("illegal characters:") + " " + unusable_symbols;
        return PresetNameStatus::Invalid;
    }
    if (std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7F; })) {
        info = "Name is invalid; control characters are not allowed.";
        return PresetNameStatus::Invalid;
    }
    if (name.find(PresetCollection::get_suffix_modified()) != std::string::npos) {
        info = _L("Name is invalid;") + "\n" + _L("illegal suffix:") + "\n\t" + GUI::from_u8(PresetCollection::get_suffix_modified());
        return PresetNameStatus::Invalid;
    }
    if (name == "Default Setting" || name == PresetBundle::ORCA_DEFAULT_FILAMENT_PLACEHOLDER || name == "Default Printer") {
        info = _L("Name is unavailable.");
        return PresetNameStatus::Invalid;
    }
    const Preset* existing = presets.find_preset(name, false);
    if (existing && !existing->can_overwrite()) {
        info = _L("Overwriting a system profile is not allowed.");
        return PresetNameStatus::Invalid;
    }
    if (name.empty()) {
        info = _L("The name is not allowed to be empty.");
        return PresetNameStatus::Invalid;
    }
    if (name.front() == ' ' || name.back() == ' ') {
        info = name.front() == ' ' ? _L("The name is not allowed to start with space character.") :
                                     _L("The name is not allowed to end with space character.");
        return PresetNameStatus::Invalid;
    }
    if (presets.get_preset_name_by_alias(name) != name) {
        info = _L("The name cannot be the same as a preset alias name.");
        return PresetNameStatus::Invalid;
    }
    if (existing && name != presets.get_selected_preset_name()) {
        info = GUI::from_u8((boost::format(_u8L("Preset \"%1%\" already exists.")) % name).str());
        return PresetNameStatus::Warning;
    }
    return PresetNameStatus::Valid;
}

// The user presets bound to this printer only (compatible_printers names it alone): upstream Orca's
// PresetCollection::get_user_presets_for_printer without its keep-the-parents pass, which ElegooSlicer lacks.
std::vector<const Preset*> user_presets_for_printer(const PresetCollection& presets, const std::string& printer_name)
{
    std::vector<const Preset*> out;
    for (const Preset& preset : presets) {
        if (!preset.is_user())
            continue;
        const auto* compatible = preset.config.option<ConfigOptionStrings>("compatible_printers");
        if (compatible != nullptr && !compatible->values.empty() &&
            std::all_of(compatible->values.begin(), compatible->values.end(), [&](const std::string& n) { return n == printer_name; }))
            out.push_back(&preset);
    }
    return out;
}

const json TYPE_ENUM = json::array({"print", "filament", "printer"});

json type_property() { return {{"enum", TYPE_ENUM}}; }
json name_property() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", 255}}; }
json slot_property() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", int(MAXIMUM_EXTRUDER_NUMBER)}}; }

PresetBundle& bundle() { return *GUI::wxGetApp().preset_bundle; }

Preset& find_preset(PresetType type, const std::string& name)
{
    Preset* p = preset_collection(type).find_preset(name, false, true);
    if (p == nullptr)
        throw ToolError("NOT_FOUND", std::string("No ") + preset_type_name(type) + " preset is named \"" + name + "\"", {{"name", name}});
    return *p;
}

// The 0-based index of a 1-based filament slot.
size_t slot_index(size_t slot)
{
    if (slot > bundle().filament_presets.size())
        throw ToolError("INVALID_ARGUMENT", "There are " + std::to_string(bundle().filament_presets.size()) + " filament slots",
                        {{"slots", bundle().filament_presets.size()}});
    return slot - 1;
}

bool is_selected(PresetType type, const Preset& p)
{
    if (type != PresetType::Filament)
        return preset_collection(type).get_selected_preset_name() == p.name;
    const auto& slots = bundle().filament_presets;
    return std::find(slots.begin(), slots.end(), p.name) != slots.end();
}

json masked(const std::string& key, const DynamicPrintConfig& config)
{
    const ConfigOption* opt = config.option(key);
    if (opt == nullptr)
        return nullptr;
    if (is_credential(key))
        return opt->serialize().empty() ? "<empty>" : "<set>";
    const ConfigOptionDef* def = print_config_def.get(key);
    return def != nullptr ? to_json(*def, *opt) : json(opt->serialize());
}

void register_list(Registry& registry)
{
    ToolDef t;
    t.name        = "presets.list";
    t.title       = "List presets";
    t.description = "The presets of a type the preset combo boxes offer: system, user and project presets, with "
                    "whether each is compatible with the selected printer (and print) and selected.";
    t.input_schema = {{"type", "object"},
                      {"required", {"preset_type"}},
                      {"properties",
                       {{"preset_type", type_property()},
                        {"compatible_only", {{"type", "boolean"}, {"default", true}}},
                        {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 5000}, {"default", 1000}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                const PresetType type   = parse_preset_type(args["preset_type"]);
                const bool       compat = args.value("compatible_only", true);
                const size_t     limit  = args.value("limit", 1000);
                json             out    = json::array();
                bool             more   = false;
                for (const Preset& p : preset_collection(type).get_presets()) {
                    if (!p.is_visible || (compat && !p.is_compatible))
                        continue;
                    if (out.size() == limit) {
                        more = true;
                        break;
                    }
                    out.push_back({{"name", p.name},
                                   {"alias", p.alias},
                                   {"inherits", p.inherits()},
                                   {"is_system", p.is_system},
                                   {"is_user", p.is_user()},
                                   {"is_project", p.is_project_embedded},
                                   {"is_default", p.is_default},
                                   {"is_compatible", p.is_compatible},
                                   {"is_selected", is_selected(type, p)}});
                }
                return json{{"presets", out}, {"truncated", more}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    registry.add(std::move(t));
}

void register_active(Registry& registry)
{
    ToolDef t;
    t.name         = "presets.active";
    t.title        = "Active presets";
    t.description  = "The selected printer and print presets, the filament preset and colour of each slot, and which "
                     "preset types have unsaved edits.";
    t.input_schema = {{"type", "object"}, {"properties", {{"timeout_ms", timeout_property()}}}, {"additionalProperties", false}};
    t.run          = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui([] { return active_presets(); }, ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    registry.add(std::move(t));
}

void register_compare(Registry& registry)
{
    ToolDef t;
    t.name        = "presets.compare";
    t.title       = "Compare presets";
    t.description = "The settings that differ between two saved presets of a type, with each one's value "
                    "(as the Compare Presets dialog lists them).";
    t.input_schema = {{"type", "object"},
                      {"required", {"preset_type", "a", "b"}},
                      {"properties", {{"preset_type", type_property()}, {"a", name_property()}, {"b", name_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                const PresetType type = parse_preset_type(args["preset_type"]);
                const Preset&    a    = find_preset(type, args["a"]);
                const Preset&    b    = find_preset(type, args["b"]);
                json             out  = json::array();
                for (const std::string& key : a.config.diff(b.config))
                    out.push_back({{"key", key}, {"a", masked(key, a.config)}, {"b", masked(key, b.config)}});
                return json{{"differences", out}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    registry.add(std::move(t));
}

// A preset whose unsaved edits selecting another preset would replace.
struct DirtyPreset
{
    PresetType type;
    bool       dependent; // replaced because it is not compatible with the new selection
};

// What Tab::select_preset asks the user about before it switches: its own edited preset, when the
// switch reloads it, and dependent presets that become incompatible and are replaced.
std::vector<DirtyPreset> dirty_presets(PresetType type, const Preset& target)
{
    PresetBundle&            b = bundle();
    std::vector<DirtyPreset> out;
    // The sidebar switches the filament tab only with one filament (Plater::priv::on_select_preset).
    if (preset_collection(type).current_is_dirty() && (type != PresetType::Filament || !plater().sidebar().is_multifilament()))
        out.push_back({type, false});
    if (type == PresetType::Printer) {
        const PresetWithVendorProfile printer = b.printers.get_preset_with_vendor_profile(target);
        for (PresetType dep : {PresetType::Print, PresetType::Filament}) {
            PresetCollection& c = preset_collection(dep);
            if (c.current_is_dirty() && !is_compatible_with_printer(c.get_edited_preset_with_vendor_profile(), printer))
                out.push_back({dep, true});
        }
    } else if (type == PresetType::Print && b.filaments.current_is_dirty() &&
               !is_compatible_with_print(b.filaments.get_edited_preset_with_vendor_profile(), b.prints.get_preset_with_vendor_profile(target),
                                         b.printers.get_edited_preset_with_vendor_profile()))
        out.push_back({PresetType::Filament, true});
    return out;
}

// Whether the Unsaved Changes dialog offers to transfer the edits (Tab::select_preset's no_transfer).
bool can_transfer(PresetType type, const Preset& target)
{
    if (type == PresetType::Printer)
        return false;
    if (type == PresetType::Filament) {
        const auto first = [](const ConfigOptionStrings* o) { return o != nullptr && !o->values.empty() ? o->values.front() : std::string(); };
        return first(bundle().filaments.get_edited_preset().config.option<ConfigOptionStrings>("filament_type")) ==
               first(target.config.option<ConfigOptionStrings>("filament_type"));
    }
    return true;
}

GUI::PlaterPresetComboBox* find_combo(wxWindow* w, Preset::Type type)
{
    for (wxWindow* child : w->GetChildren()) {
        if (auto* combo = dynamic_cast<GUI::PlaterPresetComboBox*>(child); combo != nullptr && combo->get_type() == type)
            return combo;
        if (GUI::PlaterPresetComboBox* found = find_combo(child, type))
            return found;
    }
    return nullptr;
}

GUI::PlaterPresetComboBox& sidebar_combo(PresetType type, size_t slot)
{
    GUI::Sidebar& sidebar = plater().sidebar();
    if (type == PresetType::Filament) {
        for (GUI::PlaterPresetComboBox* combo : sidebar.combos_filament())
            if (combo->get_filament_idx() == int(slot))
                return *combo;
        throw ToolError("INVALID_ARGUMENT", "Filament slot " + std::to_string(slot + 1) + " is a mixed colour slot and has no preset");
    }
    GUI::PlaterPresetComboBox* combo = find_combo(&sidebar, preset_collection(type).type());
    if (combo == nullptr)
        throw ToolError("INTERNAL", "The sidebar has no preset box for this type");
    return *combo;
}

int combo_item(GUI::PlaterPresetComboBox& combo, const std::string& name)
{
    for (unsigned int i = 0; i < combo.GetCount(); ++i) {
        const auto marker = reinterpret_cast<std::size_t>(combo.GetClientData(i));
        if (marker >= GUI::PresetComboBox::LABEL_ITEM_PHYSICAL_PRINTER && marker < GUI::PresetComboBox::LABEL_ITEM_MAX)
            continue;
        // As Plater::priv::on_select_preset reads the item's preset name.
        const wxString    alias = combo.GetItemAlias(i);
        const std::string item  = !alias.empty() ? Preset::remove_suffix_modified(GUI::into_u8(alias)) :
                                                   bundle().get_preset_name_by_alias(combo.get_type(),
                                                                                     Preset::remove_suffix_modified(GUI::into_u8(combo.GetString(i))));
        if (item == name)
            return int(i);
    }
    return -1;
}

json select(const json& args, CallContext& ctx)
{
    const PresetType  type = parse_preset_type(args["preset_type"]);
    const std::string name = args["name"];
    const std::string mode = args.value("on_unsaved", std::string("fail"));
    if (args.contains("filament_slot") && type != PresetType::Filament)
        throw ToolError("INVALID_ARGUMENT", "filament_slot is only for filament presets");
    const size_t  slot   = type == PresetType::Filament ? slot_index(args.value("filament_slot", 1)) : 0;
    const Preset& target = find_preset(type, name);
    if (type != PresetType::Printer && !target.is_compatible)
        throw ToolError("PRECONDITION_FAILED", "\"" + name + "\" is not compatible with the selected printer");
    const auto is_now = [&] {
        return type == PresetType::Filament ? bundle().filament_presets[slot] == name : preset_collection(type).get_selected_preset_name() == name;
    };
    if (is_now() && !preset_collection(type).current_is_dirty())
        return {{"selected", name}, {"changed", false}};

    const std::vector<DirtyPreset> dirty = dirty_presets(type, target);
    if (!dirty.empty()) {
        json list = json::array();
        for (const DirtyPreset& d : dirty)
            list.push_back({{"preset_type", preset_type_name(d.type)},
                            {"preset", preset_collection(d.type).get_edited_preset().name},
                            {"keys", preset_collection(d.type).current_dirty_options()},
                            {"replaced_as_incompatible", d.dependent}});
        if (mode == "fail")
            throw ToolError("CONFLICT", "Selecting \"" + name + "\" would drop unsaved edits; save them or pass on_unsaved", {{"dirty", list}});
        if (mode == "transfer" && !dirty.front().dependent && !can_transfer(type, target))
            throw ToolError("INVALID_ARGUMENT",
                            type == PresetType::Printer ? "Edits to a printer preset cannot be transferred to another printer; save or discard them" :
                                                          "Edits cannot be transferred to a filament of another type; save or discard them",
                            {{"dirty", list}});
    }

    // The process box is the print tab's own (TabPresetComboBox), which hands the name to
    // Tab::select_preset; printers and filaments go through the sidebar's boxes.
    GUI::PlaterPresetComboBox* combo = type == PresetType::Print ? nullptr : &sidebar_combo(type, slot);
    const int                  item  = combo != nullptr ? combo_item(*combo, name) : -1;
    if (combo != nullptr ? item < 0 : !target.is_visible)
        throw ToolError("PRECONDITION_FAILED", "The preset box does not offer \"" + name + "\"");

    AutomationScope scope(ctx);
    // The Unsaved Changes dialog's Transfer and Discard: the tab keeps the transferred values in its
    // cache and Tab::select_preset applies them to the newly selected preset.
    for (const DirtyPreset& d : dirty) {
        PresetCollection& c = preset_collection(d.type);
        if (mode == "transfer")
            preset_tab(d.type).cache_config_diff(c.current_dirty_options());
        c.discard_current_changes();
    }
    if (combo == nullptr) {
        preset_tab(type).select_preset(name);
    } else {
        combo->SetSelection(item);
        wxCommandEvent evt(wxEVT_COMBOBOX, combo->GetId());
        evt.SetEventObject(combo);
        evt.SetInt(item);
        combo->GetEventHandler()->ProcessEvent(evt);
    }

    if (!is_now())
        throw ToolError("CONFLICT", "The preset was not selected");
    return {{"selected", name}, {"changed", true}, {"presets", active_presets()}};
}

void register_select(Registry& registry)
{
    ToolDef t;
    t.name        = "presets.select";
    t.title       = "Select a preset";
    t.description = "Select a printer, print or filament preset as the preset boxes do; filament_slot "
                    "(1-based, default 1) picks the filament slot. When the switch would drop unsaved edits, "
                    "on_unsaved decides as the Unsaved Changes dialog does: fail (default) changes nothing and "
                    "returns CONFLICT with the edited keys, discard drops them, transfer keeps them on the new "
                    "preset (not offered for printers or for a filament of another type).";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"preset_type", "name"}},
                      {"properties",
                       {{"preset_type", type_property()},
                        {"name", name_property()},
                        {"filament_slot", slot_property()},
                        {"on_unsaved", {{"enum", {"fail", "transfer", "discard"}}, {"default", "fail"}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui([&] { return select(args, ctx); }, ctx, timeout_of(args, std::chrono::minutes(2)));
        return r;
    };
    registry.add(std::move(t));
}

json save(const json& args, CallContext& ctx)
{
    const PresetType  type   = parse_preset_type(args["preset_type"]);
    PresetCollection& coll   = preset_collection(type);
    const Preset&     edited = coll.get_edited_preset();
    if (!args.contains("name") && (edited.is_system || edited.is_default))
        throw ToolError("INVALID_ARGUMENT", "\"" + edited.name + "\" is a system preset; pass a name to save it as a user preset");
    const std::string name = args.value("name", edited.name);
    wxString          info;
    // The Save Preset dialog's name check.
    const PresetNameStatus status = check_preset_name(coll, name, info);
    if (status == PresetNameStatus::Invalid)
        throw ToolError("INVALID_ARGUMENT", GUI::into_u8(info), {{"name", name}});
    if (status == PresetNameStatus::Warning && name != edited.name && !args.value("overwrite", false))
        throw ToolError("CONFLICT", "A preset named \"" + name + "\" exists; pass overwrite: true to replace it", {{"name", name}});
    AutomationScope scope(ctx);
    // ElegooSlicer's save_preset returns nothing: a save a dialog stopped leaves another preset selected, or it dirty.
    preset_tab(type).save_preset(name, args.value("detach", false));
    if (coll.get_selected_preset_name() != name || coll.current_is_dirty())
        throw ToolError("PRECONDITION_FAILED", "The preset was not saved; the diagnostics list the dialog that stopped it");
    return {{"name", name}, {"presets", active_presets()}};
}

void register_save(Registry& registry)
{
    ToolDef t;
    t.name        = "presets.save";
    t.title       = "Save a preset";
    t.description = "Save the edited preset of a type, as the settings tab's Save button does: under its own name "
                    "(user presets), or as a new user preset `name`. detach saves it without its parent preset. "
                    "Saving over another existing preset needs overwrite: true.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"preset_type"}},
                      {"properties",
                       {{"preset_type", type_property()},
                        {"name", name_property()},
                        {"detach", {{"type", "boolean"}, {"default", false}}},
                        {"overwrite", {{"type", "boolean"}, {"default", false}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui([&] { return save(args, ctx); }, ctx, timeout_of(args, std::chrono::minutes(2)));
        return r;
    };
    registry.add(std::move(t));
}

json remove(const json& args, CallContext& ctx)
{
    const PresetType  type = parse_preset_type(args["preset_type"]);
    const std::string name = args["name"];
    PresetCollection& coll = preset_collection(type);
    const Preset&     p    = find_preset(type, name);
    if (p.is_system || p.is_default || !p.can_overwrite())
        throw ToolError("PERMISSION_DENIED", "Only user and project presets can be deleted", {{"name", name}});
    if (is_selected(type, p))
        throw ToolError("PRECONDITION_FAILED", "\"" + name + "\" is in use; select another preset first", {{"name", name}});
    // Deleting reorders the collection and re-selects the current preset, which would drop its edits.
    if (coll.current_is_dirty())
        throw ToolError("CONFLICT", std::string("The edited ") + preset_type_name(type) + " preset has unsaved edits; save or discard them first");
    json inheriting = json::array();
    for (const Preset& other : coll.get_presets())
        if (other.inherits() == name)
            inheriting.push_back(other.name);
    if (!inheriting.empty())
        throw ToolError("PRECONDITION_FAILED", "Other presets inherit \"" + name + "\"", {{"presets", inheriting}});
    if (type == PresetType::Printer) {
        // The GUI deletes these along with the printer; an agent deletes them one by one instead.
        json attached = json::array();
        for (const Preset* other : user_presets_for_printer(bundle().filaments, name))
            attached.push_back(other->name);
        for (const Preset* other : user_presets_for_printer(bundle().prints, name))
            attached.push_back(other->name);
        if (!attached.empty() || !bundle().physical_printers.get_printers_with_preset(name).empty())
            throw ToolError("PRECONDITION_FAILED", "Presets or physical printers are attached to this printer preset", {{"presets", attached}});
    }

    // TRN %1% is the name of a printer, print or filament preset.
    const wxString msg = GUI::format_wxstr(_L("An AI agent wants to delete the preset \"%1%\". Deleting cannot be undone.\n\nDelete it?"),
                                           GUI::from_u8(name));
    if (!confirm_with_human(_L("Confirm AI agent change"), msg, confirm_timeout(args, std::chrono::minutes(3))))
        throw ToolError("CONFIRMATION_DECLINED", "The user did not allow deleting \"" + name + "\"");

    AutomationScope   scope(ctx);
    const Preset      copy     = p;
    const std::string selected = coll.get_selected_preset_name();
    if (!copy.setting_id.empty()) // as Tab::delete_preset does
        GUI::wxGetApp().delete_preset_from_cloud(copy.setting_id, copy.file);
    if (!coll.delete_preset(name))
        throw ToolError("INTERNAL", "The preset could not be deleted");
    bundle().update_compatible(PresetSelectCompatibleType::Never);
    coll.select_preset_by_name(selected, true);
    preset_tab(type).update_tab_ui();
    plater().sidebar().update_presets(coll.type());
    return {{"deleted", name}};
}

void register_delete(Registry& registry)
{
    ToolDef t;
    t.name        = "presets.delete";
    t.title       = "Delete a preset";
    t.description = "Delete a user or project preset that is not selected, after the user confirms it on screen. "
                    "System presets cannot be deleted, nor presets other presets inherit from.";
    t.read_only    = false;
    t.destructive  = true;
    t.input_schema = {{"type", "object"},
                      {"required", {"preset_type", "name"}},
                      {"properties", {{"preset_type", type_property()}, {"name", name_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui([&] { return remove(args, ctx); }, ctx, timeout_of(args, std::chrono::minutes(3)));
        return r;
    };
    registry.add(std::move(t));
}

void register_discard(Registry& registry)
{
    ToolDef t;
    t.name        = "presets.discard_changes";
    t.title       = "Discard preset edits";
    t.description = "Drop the unsaved edits of the edited preset of a type, or of all types when preset_type is left "
                    "out, as the Unsaved Changes dialog's Discard does.";
    t.read_only    = false;
    t.destructive  = true;
    t.input_schema = {{"type", "object"},
                      {"properties", {{"preset_type", type_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                std::vector<PresetType> types = {PresetType::Print, PresetType::Filament, PresetType::Printer};
                if (args.contains("preset_type"))
                    types = {parse_preset_type(args["preset_type"])};
                json discarded = json::array();
                for (PresetType type : types)
                    if (preset_collection(type).current_is_dirty())
                        discarded.push_back(preset_type_name(type));
                AutomationScope scope(ctx);
                for (PresetType type : types)
                    preset_collection(type).discard_current_changes();
                // As GUI_App resets all modifications: the tabs reload the saved presets.
                GUI::wxGetApp().load_current_presets(false);
                return json{{"discarded", discarded}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    registry.add(std::move(t));
}

void register_filament_count(Registry& registry)
{
    ToolDef t;
    t.name        = "filaments.set_count";
    t.title       = "Set the number of filaments";
    t.description = "Add or remove filament slots, as the sidebar's + and - buttons do: new slots get the next "
                    "colour, removed slots are the last ones and objects printed with them move to slot 1.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"count"}},
                      {"properties", {{"count", slot_property()}, {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                const size_t count = args["count"];
                if (const auto* mixed = bundle().project_config.option<ConfigOptionBools>("filament_is_mixed");
                    mixed != nullptr && std::find(mixed->values.begin(), mixed->values.end(), true) != mixed->values.end())
                    throw ToolError("PRECONDITION_FAILED", "The project has mixed colour slots; change the count in the sidebar");
                GUI::Sidebar&   sidebar = plater().sidebar();
                AutomationScope scope(ctx);
                for (size_t n = sidebar.combos_filament().size(); n != count; n = sidebar.combos_filament().size()) {
                    if (n < count)
                        sidebar.add_filament();
                    else
                        sidebar.delete_filament();
                    if (sidebar.combos_filament().size() == n)
                        throw ToolError("PRECONDITION_FAILED", "The sidebar did not change the filament count", {{"slots", n}});
                }
                return json{{"filaments", active_presets()["filaments"]}};
            },
            ctx, timeout_of(args, std::chrono::seconds(60)));
        return r;
    };
    registry.add(std::move(t));
}

void register_filament_color(Registry& registry)
{
    ToolDef t;
    t.name        = "filaments.set_color";
    t.title       = "Set a filament colour";
    t.description = "Set the colour of a filament slot (1-based), as the sidebar's colour picker does.";
    t.read_only    = false;
    t.input_schema = {{"type", "object"},
                      {"required", {"slot", "color"}},
                      {"properties",
                       {{"slot", slot_property()},
                        {"color", {{"type", "string"}, {"pattern", "^#[0-9A-Fa-f]{6}$"}}},
                        {"timeout_ms", timeout_property()}}},
                      {"additionalProperties", false}};
    t.run = [](const json& args, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [&] {
                std::string color = args["color"];
                std::transform(color.begin(), color.end(), color.begin(), [](unsigned char c) { return char(std::toupper(c)); });
                const size_t               slot  = slot_index(args["slot"].get<size_t>());
                GUI::PlaterPresetComboBox& combo = sidebar_combo(PresetType::Filament, slot);
                AutomationScope            scope(ctx);
                combo.sync_colour_config({color}, false);
                // What the colour picker posts after it closes.
                auto* evt = new wxCommandEvent(GUI::EVT_FILAMENT_COLOR_CHANGED);
                evt->SetInt(int(slot));
                wxQueueEvent(&plater(), evt);
                return json{{"filaments", active_presets()["filaments"]}};
            },
            ctx, timeout_of(args, std::chrono::seconds(30)));
        return r;
    };
    registry.add(std::move(t));
}

} // namespace

void register_preset_tools(Registry& registry)
{
    register_list(registry);
    register_active(registry);
    register_compare(registry);
    register_select(registry);
    register_save(registry);
    register_delete(registry);
    register_discard(registry);
    register_filament_count(registry);
    register_filament_color(registry);
}

} // namespace Slic3r::AISlicer
