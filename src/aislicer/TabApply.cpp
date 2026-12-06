// SPDX-License-Identifier: AGPL-3.0-only
// Tab::apply_preset_config_values, which upstream OrcaSlicer has and ElegooSlicer 1.5.3 lacks
// (settings.set). A member so it can use the tab's own commit path; the body lives here to keep the
// upstream diff to one declaration (src/slic3r/GUI/Tab.hpp).
#include <slic3r/GUI/Tab.hpp>

#include <libslic3r/Config.hpp>
#include <slic3r/GUI/Field.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::GUI {

void Tab::apply_preset_config_values(const std::vector<std::pair<std::string, std::string>>& values)
{
    if (m_config == nullptr)
        throw std::runtime_error("The preset configuration is not available");
    if (wxGetApp().plater() == nullptr)
        throw std::runtime_error("The main window is not available");
    if (values.empty())
        return;

    // Check the whole batch on a scratch copy first, so a bad key or value writes nothing.
    std::set<std::string> seen;
    DynamicPrintConfig    scratch(*m_config);
    for (const auto& [key, value] : values) {
        if (!m_config->has(key))
            throw std::invalid_argument("\"" + key + "\" is not a setting of this preset");
        if (!seen.insert(key).second)
            throw std::invalid_argument("\"" + key + "\" is set more than once in the same update");
        try {
            scratch.set_deserialize_strict(key, value);
        } catch (const ConfigurationError& err) {
            throw std::invalid_argument(err.what());
        }
    }

    // A setting's change callback is GUI code that can still throw: then the whole edited config is
    // put back and the state derived from it recomputed.
    const DynamicPrintConfig before(*m_config);
    try {
        for (const auto& [key, value] : values) {
            m_config->set_deserialize_strict(key, value);
            Page* page = nullptr;
            if (Field* field = get_field(key, &page); field != nullptr && page != nullptr) {
                // The field shows the new value, then reports it as a hand edit does (on_value_change).
                page->reload_config();
                field->field_changed();
            } else {
                // No field on any page (a custom widget, or a page not built yet): the no-field path.
                load_key_value(key, boost::any(), /*saved_value=*/true);
            }
        }
    } catch (...) {
        *m_config = before;
        m_preset_bundle->update_compatible(PresetSelectCompatibleType::Never);
        reload_config();
        update_dirty();
        update();
        throw;
    }
    reload_config();
    update_dirty();
    update();
}

} // namespace Slic3r::GUI
