// SPDX-License-Identifier: AGPL-3.0-only
// Entry points GUI_App calls. Kept free of other AISlicer headers so the upstream include stays light.
#pragma once

namespace Slic3r::AISlicer {

// Starts the MCP core when the Preferences switch is on (enabled_in_settings) or the environment
// variable AISLICER_MCP is "1". Never throws: a failure is logged and the app runs without it.
// Call from the UI thread once the main window is up.
void start(bool enabled_in_settings);
// Stops it; safe to call when it never started. Call from the UI thread before the app tears down.
void stop();

} // namespace Slic3r::AISlicer
