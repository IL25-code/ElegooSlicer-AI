// SPDX-License-Identifier: AGPL-3.0-only
#include "Service.hpp"

#include "AutomationScope.hpp"
#include "Dispatcher.hpp"
#include "EventHub.hpp"
#include "PrinterLogic.hpp"
#include "Registry.hpp"
#include "RpcServer.hpp"
#include "Token.hpp"
#include "tools/Tools.hpp"

#include <libslic3r/Utils.hpp>
#include <libslic3r_version.h>
#include <slic3r/GUI/GUI.hpp>
#include <slic3r/GUI/I18N.hpp>
#include <slic3r/GUI/format.hpp>

#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>

#include <wx/process.h>
#include <wx/utils.h>
#include <wx/stdpaths.h>

#ifdef _WIN32
#include "WinSecurity.hpp"

#include <boost/nowide/convert.hpp>

#include <windows.h>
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
#elif defined(__APPLE__)
    // macOS has no XDG_RUNTIME_DIR. From HOME, not data_dir(): aislicer-mcp must find the same path.
    const std::string home = env("HOME");
    if (home.empty())
        throw std::runtime_error("HOME is not set; set AISLICER_SOCKET to choose the socket path");
    return home + "/Library/Application Support/ElegooSlicerAI/aislicer/rpc.sock";
#else
    const std::string runtime = env("XDG_RUNTIME_DIR");
    if (runtime.empty())
        throw std::runtime_error("XDG_RUNTIME_DIR is not set; set AISLICER_SOCKET to choose the socket path");
    return runtime + "/elegooslicerai/rpc.sock";
#endif
}

// The `aislicer-mcp --http` child process. It quitting on its own is an error (most likely the port
// is taken); stop() detaches it first so a deliberate stop shows nothing.
class HttpAdapter : public wxProcess
{
public:
    explicit HttpAdapter(int port) : m_port(port) {}
    int  port() const { return m_port; }
    void OnTerminate(int /*pid*/, int status) override;

private:
    int m_port;
};

HttpAdapter* g_http     = nullptr;
long         g_http_pid = 0;

void HttpAdapter::OnTerminate(int, int status)
{
    if (g_http == this)
        g_http = nullptr;
    BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: the HTTP adapter on port " << m_port << " exited with code " << status;
    // TRN %1% is a port number, %2% a process exit code.
    GUI::show_error(nullptr, GUI::format_wxstr(_L("The MCP HTTP server on port %1% stopped (exit code %2%). Another program may be "
                                                  "using that port: choose another one in Preferences > General > Features and restart."),
                                               m_port, status));
    delete this;
}

void start_http_adapter(int port)
{
    const boost::filesystem::path exe_dir = boost::filesystem::path(wxStandardPaths::Get().GetExecutablePath().ToStdWstring()).parent_path();
#ifdef _WIN32
    const boost::filesystem::path adapter = exe_dir / "aislicer-mcp.exe";
#else
    const boost::filesystem::path adapter = exe_dir / "aislicer-mcp";
#endif
    if (!boost::filesystem::exists(adapter)) {
        BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: no HTTP server, " << adapter.string() << " is missing";
        GUI::show_error(nullptr, GUI::format_wxstr(_L("The MCP HTTP server can't start: %1% is missing."), wxString(adapter.wstring())));
        return;
    }
    const std::wstring  exe  = adapter.wstring();
    const std::wstring  addr = L"127.0.0.1:" + std::to_wstring(port);
    const wchar_t*      argv[] = {exe.c_str(), L"--http", addr.c_str(), nullptr};
    auto*               proc = new HttpAdapter(port);
    // The adapter's default token path is the default data folder's; with --datadir the token is elsewhere.
    wxExecuteEnv env;
    wxGetEnvMap(&env.env);
    if (env.env.find("AISLICER_TOKEN_FILE") == env.env.end())
        env.env["AISLICER_TOKEN_FILE"] = wxString((boost::filesystem::path(data_dir()) / "aislicer" / "mcp_token").wstring());
    // No output redirect: nobody would read the pipe, and a full pipe would block the adapter.
    const long pid = wxExecute(argv, wxEXEC_ASYNC | wxEXEC_HIDE_CONSOLE, proc, &env);
    if (pid <= 0) {
        delete proc;
        BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: could not start " << adapter.string();
        GUI::show_error(nullptr, GUI::format_wxstr(_L("The MCP HTTP server can't start: running %1% failed."), wxString(adapter.wstring())));
        return;
    }
#ifdef _WIN32
    // A job that kills its processes when its last handle closes: the adapter dies with the app,
    // even after a crash. The handle is kept open on purpose until this process ends.
    static HANDLE job = [] {
        HANDLE h = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (h != nullptr)
            SetInformationJobObject(h, JobObjectExtendedLimitInformation, &info, sizeof(info));
        return h;
    }();
    if (HANDLE child = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid))) {
        if (job == nullptr || !AssignProcessToJobObject(job, child))
            BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: the HTTP adapter would outlive a crash of the app";
        CloseHandle(child);
    }
#endif
    // shortcut: on Linux and macOS the adapter outlives a crash of the app; add PR_SET_PDEATHSIG or a
    // parent watch to the adapter if those builds ship the HTTP port.
    g_http     = proc;
    g_http_pid = pid;
    BOOST_LOG_TRIVIAL(info) << "AISlicer MCP: HTTP adapter started for http://127.0.0.1:" << port << "/mcp";
}

void stop_http_adapter()
{
    if (g_http == nullptr)
        return;
    g_http->Detach(); // it now deletes itself when it ends, without OnTerminate
    g_http = nullptr;
    wxProcess::Kill(g_http_pid, wxSIGKILL);
}

} // namespace

void register_all_tools(Registry& registry)
{
    register_app_tools(registry);
    register_settings_tools(registry);
    register_model_tools(registry);
    register_part_tools(registry);
    register_paint_tools(registry);
    register_preset_tools(registry);
    register_project_tools(registry);
    register_slice_tools(registry);
    register_export_tools(registry);
    register_plate_tools(registry);
    register_render_tools(registry);
    register_printer_tools(registry);
}

void start(bool enabled_in_settings, int http_port)
{
    if ((!enabled_in_settings && env("AISLICER_MCP") != "1") || g_server)
        return;
    try {
        set_shutting_down(false);
        auto registry = std::make_unique<Registry>();
        register_all_tools(*registry);

        RpcServer::Options opt;
        opt.socket_path    = socket_path();
        opt.token          = load_or_create_token(data_dir() + "/aislicer/mcp_token");
        opt.server_name    = SLIC3R_APP_NAME;
        opt.server_version = ELEGOOSLICER_VERSION;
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
        if (http_port > 0)
            start_http_adapter(http_port);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: not started: " << e.what();
    }
}

void stop()
{
    stop_http_adapter();
    set_shutting_down(true);
    stop_event_hub();
    remove_prompt_hook();
    set_background_hold(false);
    if (g_server)
        g_server->stop();
    upload_jobs().shutdown();
    g_server.reset();
    g_registry.reset();
}

} // namespace Slic3r::AISlicer
