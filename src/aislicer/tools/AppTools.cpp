// SPDX-License-Identifier: AGPL-3.0-only
// app.* tools.
#include "Tools.hpp"

#include "../Dispatcher.hpp"
#include "../Registry.hpp"
#include "../RpcServer.hpp"

#include <libslic3r/Utils.hpp>
#include <libslic3r_version.h>
#include <slic3r/GUI/BuildCommit.hpp>
#include <slic3r/GUI/OpenGLManager.hpp>

#include <utility>

namespace Slic3r::AISlicer {

void register_app_tools(Registry& registry)
{
    ToolDef info;
    info.name        = "app.info";
    info.title       = "AISlicer status";
    info.description = "Version, build, data directory and OpenGL renderer of the running AISlicer. "
                       "gl is null until the 3D view has been initialised.";
    info.run         = [](const json&, CallContext& ctx) {
        ToolResult r;
        r.content = run_on_ui(
            [] {
                const GUI::OpenGLManager::GLInfo& gl = GUI::OpenGLManager::get_gl_info();
                json gl_json;
                if (gl.is_detected())
                    gl_json = {{"vendor", gl.get_vendor()},
                               {"renderer", gl.get_renderer()},
                               {"version", gl.get_version()},
                               {"glsl_version", gl.get_glsl_version()},
                               {"core_profile", gl.is_core_profile()}};
                return json{{"name", SLIC3R_APP_NAME},
                            {"version", SoftFever_VERSION},
                            {"build", GUI::build_commit_label},
                            {"data_dir", data_dir()},
                            {"gl", gl_json},
                            {"mcp_protocol", PROTOCOL_VERSION}};
            },
            ctx);
        return r;
    };
    registry.add(std::move(info));
}

} // namespace Slic3r::AISlicer
