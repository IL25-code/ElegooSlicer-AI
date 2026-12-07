// SPDX-License-Identifier: AGPL-3.0-only
// app.* tools.
#include "Tools.hpp"

#include "../AutomationScope.hpp"
#include "../Dispatcher.hpp"
#include "../Registry.hpp"
#include "../RpcServer.hpp"

#include <libslic3r/Utils.hpp>
#include <libslic3r_version.h>
#include <libslic3r_version.h>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/Plater.hpp>
#include <slic3r/GUI/OpenGLManager.hpp>

#include <utility>
#include <wx/app.h>

namespace Slic3r::AISlicer {

GUI::Plater& plater()
{
    GUI::Plater* p = wxTheApp != nullptr ? GUI::wxGetApp().plater() : nullptr;
    if (p == nullptr)
        throw ToolError("PRECONDITION_FAILED", "AISlicer's main window is not ready yet");
    return *p;
}

void register_app_tools(Registry& registry)
{
    ToolDef info;
    info.name        = "app.info";
    info.title       = "AISlicer status";
    info.description = "Version, build, data directory and OpenGL renderer of the running AISlicer. "
                       "gl is null until the 3D view has been initialised. dialogs counts the dialogs AISlicer "
                       "answered for agents and the dialogs shown to the user since MCP started.";
    info.run         = [](const json&, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [] {
                const GUI::OpenGLManager::GLInfo& gl = GUI::OpenGLManager::get_gl_info();
                json gl_json;
                if (!gl.get_version().empty()) // ElegooSlicer's GLInfo has no is_detected(); detected at startup
                    gl_json = {{"vendor", gl.get_vendor()},
                               {"renderer", gl.get_renderer()},
                               {"version", gl.get_version()},
                               {"glsl_version", gl.get_glsl_version()},
                               {"core_profile", gl.is_core_profile()}};
                const DialogCounts dialogs = dialog_counts();
                return json{{"name", SLIC3R_APP_NAME},
                            {"version", ELEGOOSLICER_VERSION},
                            {"build", GIT_COMMIT_HASH},
                            {"data_dir", data_dir()},
                            {"gl", gl_json},
                            {"mcp_protocol", PROTOCOL_VERSION},
                            {"dialogs", {{"answered", dialogs.answered}, {"shown", dialogs.shown}}}};
            },
            ctx);
        return r;
    };
    registry.add(std::move(info));
}

} // namespace Slic3r::AISlicer
