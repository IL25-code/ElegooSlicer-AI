// SPDX-License-Identifier: AGPL-3.0-only
// The plate settings as plates.list shows them and plates.set_settings takes them
// (docs/plan/03-tool-catalog.md, "Plates"): what the Plate Settings dialog edits, in its own terms.
#pragma once

#include "Registry.hpp"

#include <libslic3r/ParameterUtils.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r::AISlicer {

struct PlateSettings
{
    BedType                         bed_type = btDefault;
    std::vector<int>                first_layer_print_sequence;  // filament slots; empty: Auto
    std::vector<LayerPrintSequence> other_layers_print_sequence; // empty: Auto
    int                             print_sequence = 0; // the dialog's choice: 0 default, 1 by layer, 2 by object
    int                             spiral_mode    = 0; // the dialog's choice: 0 default, 1 on, 2 off
};

// "default" for btDefault, else the bed type's config name ("Cool Plate", ...).
std::string bed_type_name(BedType type);

json plate_settings_json(const PlateSettings& s);

// `current` with the plates.set_settings arguments in `args` applied over it. Throws ToolError
// INVALID_ARGUMENT, before anything is used, for an unknown bed type or one in `unsupported_bed_labels`
// (the printer model's not_support_bed_types, which name the bed types by their labels), a print
// order that is not slots 1..`filaments` each at most once, or a layer range that ends before it starts.
PlateSettings apply_plate_settings_args(const PlateSettings& current, const json& args, std::size_t filaments,
                                        const std::vector<std::string>& unsupported_bed_labels);

} // namespace Slic3r::AISlicer
