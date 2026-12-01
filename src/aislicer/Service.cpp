// SPDX-License-Identifier: AGPL-3.0-only
#include "Service.hpp"

#include "AutomationScope.hpp"
#include "Dispatcher.hpp"
#include "EventHub.hpp"
#include "PrinterLogic.hpp"
#include "Registry.hpp"
#include "RpcServer.hpp"
#include "Token.hpp"
#include "elegoo/ElegooCloud.hpp"
#include "tools/Tools.hpp"

#include <libslic3r/Utils.hpp>
#include <libslic3r_version.h>

#include <boost/log/trivial.hpp>

#ifdef _WIN32
#include "WinSecurity.hpp"

#include <boost/nowide/convert.hpp>
#endif

#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace Slic3r::AISlicer {

namespace {

std::unique_ptr<Registry>  g_registry;
std::unique_ptr<RpcServer> g_server;

std::string env(const char* name)
{
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

std::string socket_path()
{
    if (std::string path = env("AISLICER_SOCKET"); !path.empty())
        return path;
#ifdef _WIN32
    // Pipe names share one namespace for all sessions, so the user's SID makes the name per user.
    // ElegooSlicer AI: its own pipe name, so it can run next to AISlicer.
    return R"(\\.\pipe\elegooslicerai-)" + boost::nowide::narrow(win::current_user_sid());
#else
    const std::string runtime = env("XDG_RUNTIME_DIR");
    if (runtime.empty())
        throw std::runtime_error("XDG_RUNTIME_DIR is not set; set AISLICER_SOCKET to choose the socket path");
    return runtime + "/elegooslicerai/rpc.sock";
#endif
}

} // namespace

void start(bool enabled_in_settings)
{
    if ((!enabled_in_settings && env("AISLICER_MCP") != "1") || g_server)
        return;
    try {
        set_shutting_down(false);
        auto registry = std::make_unique<Registry>();
        register_app_tools(*registry);
        register_settings_tools(*registry);
        register_model_tools(*registry);
        register_part_tools(*registry);
        register_paint_tools(*registry);
        register_preset_tools(*registry);
        register_project_tools(*registry);
        register_slice_tools(*registry);
        register_export_tools(*registry);
        register_plate_tools(*registry);
        register_render_tools(*registry);
        register_printer_tools(*registry);

        RpcServer::Options opt;
        opt.socket_path    = socket_path();
        opt.token          = load_or_create_token(data_dir() + "/aislicer/mcp_token");
        opt.server_name    = SLIC3R_APP_NAME;
        opt.server_version = SoftFever_VERSION;
        const std::string path = opt.socket_path;

        auto server = std::make_unique<RpcServer>(*registry, std::move(opt));
        server->start();
        g_registry = std::move(registry);
        g_server   = std::move(server);
        // start() runs on the UI thread, where both live.
        start_event_hub([](const json& event) {
            if (g_server)
                g_server->notify_all("event", event);
        });
        install_prompt_hook();
        install_log_scrubber();
        collect_printer_secrets();
        BOOST_LOG_TRIVIAL(info) << "AISlicer MCP: serving on " << path;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: not started: " << e.what();
    }
}

void stop()
{
    set_shutting_down(true);
    stop_event_hub();
    remove_prompt_hook();
    set_background_hold(false);
    if (g_server)
        g_server->stop();
    upload_jobs().shutdown();
    elegoo::shutdown();
    g_server.reset();
    g_registry.reset();
}

} // namespace Slic3r::AISlicer
