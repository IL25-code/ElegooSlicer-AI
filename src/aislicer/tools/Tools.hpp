// SPDX-License-Identifier: AGPL-3.0-only
// Tool registration, one function per domain (docs/plan/03-tool-catalog.md).
#pragma once

namespace Slic3r::AISlicer {

class Registry;

void register_app_tools(Registry& registry);

} // namespace Slic3r::AISlicer
