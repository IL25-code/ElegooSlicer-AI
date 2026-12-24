// SPDX-License-Identifier: AGPL-3.0-only
// The RPC server and token file against a real Unix socket, or a named pipe on Windows
// (docs/plan/08-core-protocol.md).
#include <PrinterLogic.hpp>
#include <Registry.hpp>
#include <RpcServer.hpp>
#include <Token.hpp>

#include "fuzz_utils.hpp"

#include <boost/asio/error.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>

#ifdef _WIN32
#include <WinSecurity.hpp>

#include <boost/asio/windows/stream_handle.hpp>
#include <boost/nowide/convert.hpp>

#include <sddl.h>
#include <windows.h>

#include <cstdlib>
#include <stdexcept>
#else
#include <boost/asio/local/stream_protocol.hpp>

#include <sys/stat.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <fstream>
#include <istream>
#include <string>
#include <thread>

using namespace Slic3r::AISlicer;
using json   = nlohmann::json;
namespace fs = boost::filesystem;
#ifdef _WIN32
using Connection = boost::asio::windows::stream_handle;
#else
using stream     = boost::asio::local::stream_protocol;
using Connection = stream::socket;
#endif

namespace {

// A dummy shared secret of the real length (64 hex characters).
const std::string TOKEN(64, 'a');

struct TempDir
{
    fs::path path = fs::temp_directory_path() / fs::unique_path("aislicer-%%%%%%%%");
    TempDir()
    {
        fs::create_directories(path);
        fs::permissions(path, fs::owner_all); // the server refuses a socket folder others can reach
    }
    ~TempDir()
    {
        boost::system::error_code ec;
        fs::remove_all(path, ec);
    }
};

Registry test_registry()
{
    Registry r;
    ToolDef  echo;
    echo.name         = "test.echo";
    echo.input_schema = {{"type", "object"},
                         {"required", {"text"}},
                         {"properties", {{"text", {{"type", "string"}}}}},
                         {"additionalProperties", false}};
    echo.run          = [](const json& args, CallContext& ctx) {
        ctx.diagnostics.push_back({{"kind", "warning"}, {"message", "echoed"}});
        ToolResult res;
        res.content = {{"text", args["text"]}};
        return res;
    };
    r.add(echo);

    ToolDef wait;
    wait.name = "test.wait_for_cancel";
    wait.run  = [](const json&, CallContext& ctx) -> ToolResult {
        const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!ctx.is_cancelled() && std::chrono::steady_clock::now() < give_up)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        throw ToolError(ctx.is_cancelled() ? "CANCELLED" : "TIMEOUT", "stopped");
    };
    r.add(wait);

    // Errors that carry a known secret, as upstream host code puts URLs and replies in messages.
    ToolDef leak;
    leak.name         = "test.leak";
    leak.input_schema = {{"type", "object"}, {"properties", {{"tool_error", {{"type", "boolean"}}}}}, {"additionalProperties", false}};
    leak.run  = [](const json& args, CallContext&) -> ToolResult {
        if (args.value("tool_error", false))
            throw ToolError("PRECONDITION_FAILED", "refused Rpc-Secret-7731", {{"url", "http://h/?k=Rpc-Secret-7731"}});
        throw std::runtime_error("upload to http://h/?k=Rpc-Secret-7731 failed");
    };
    r.add(leak);

    ToolDef progress;
    progress.name = "test.progress";
    progress.run  = [](const json&, CallContext& ctx) {
        ctx.progress(1, 2, "half");
        return ToolResult{};
    };
    r.add(progress);
    return r;
}

#ifdef _WIN32
// A pipe name unique to `dir`, whose folder name is random.
std::string test_address(const TempDir& dir) { return R"(\\.\pipe\)" + dir.path.filename().string(); }

// Opens a client end of the pipe. The server makes its next instance only after the previous
// client connected, so a busy pipe is waited for.
HANDLE open_pipe(const std::string& name, DWORD access = GENERIC_READ | GENERIC_WRITE)
{
    const std::wstring w = boost::nowide::widen(name);
    for (int attempt = 0; attempt < 50; ++attempt) {
        const HANDLE h = ::CreateFileW(w.c_str(), access, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (h != INVALID_HANDLE_VALUE)
            return h;
        if (::GetLastError() != ERROR_PIPE_BUSY)
            break;
        ::WaitNamedPipeW(w.c_str(), 200);
    }
    throw std::runtime_error("Cannot open the pipe " + name);
}

// A file or folder created with the access list in `sddl`.
void create_with_sddl(const fs::path& p, const std::wstring& sddl, bool folder)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    REQUIRE(::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr));
    SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
    if (folder) {
        REQUIRE(::CreateDirectoryW(p.wstring().c_str(), &sa));
    } else {
        const HANDLE h = ::CreateFileW(p.wstring().c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        DWORD written = 0;
        ::WriteFile(h, TOKEN.data(), static_cast<DWORD>(TOKEN.size()), &written, nullptr);
        ::CloseHandle(h);
    }
    ::LocalFree(sd);
}

// A junction (a reparse point any user may create, unlike a symlink) from `link` to `target`.
bool make_junction(const fs::path& link, const fs::path& target)
{
    return std::system(("mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >nul").c_str()) == 0;
}

// The access list of an object the server or the token code created.
std::string problem_of(const fs::path& p, bool folder)
{
    const HANDLE h = ::CreateFileW(p.wstring().c_str(), READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                   folder ? FILE_FLAG_BACKUP_SEMANTICS : 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return "cannot open";
    std::string problem = win::owner_only_problem(h, SE_FILE_OBJECT);
    ::CloseHandle(h);
    return problem;
}
#else
std::string test_address(const TempDir& dir) { return (dir.path / "rpc.sock").string(); }
#endif

struct Client
{
    boost::asio::io_context io;
    Connection              socket{io};
    boost::asio::streambuf  buf;

#ifdef _WIN32
    explicit Client(const std::string& path) { socket.assign(open_pipe(path)); }
#else
    explicit Client(const std::string& path) { socket.connect(stream::endpoint(path)); }
#endif

    void send(const json& msg) { send_raw(msg.dump()); }
    void send_raw(const std::string& text)
    {
        const std::string line = text + "\n";
        boost::asio::write(socket, boost::asio::buffer(line));
    }
    json receive()
    {
        boost::asio::read_until(socket, buf, '\n');
        std::istream in(&buf);
        std::string  line;
        std::getline(in, line);
        return json::parse(line);
    }
    json call(int id, const std::string& method, const json& params = json::object())
    {
        send({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}});
        return receive();
    }
    json hello(const std::string& token = TOKEN, int protocol = PROTOCOL_VERSION)
    {
        return call(1, "rpc.hello", {{"protocol", protocol}, {"token", token}, {"client", {{"name", "test"}}}});
    }
    bool closed_by_server()
    {
        char                      c;
        boost::system::error_code ec;
        socket.read_some(boost::asio::buffer(&c, 1), ec);
        return ec == boost::asio::error::eof || ec == boost::asio::error::connection_reset || ec == boost::asio::error::broken_pipe;
    }
};

struct Fixture
{
    TempDir     dir;
    std::string socket_path = test_address(dir);
    Registry    registry    = test_registry();
    RpcServer   server{registry, RpcServer::Options{socket_path, TOKEN, "AISlicer", "test", 2}};

    Fixture() { server.start(); }
};

} // namespace

TEST_CASE("A client with the right token can list and call tools", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    json    hello = c.hello();
    CHECK(hello["result"]["protocol"] == PROTOCOL_VERSION);
    CHECK(hello["result"]["server"]["name"] == "AISlicer");

    json described = c.call(2, "rpc.describe");
    REQUIRE(described["result"]["tools"].is_array());
    CHECK(described["result"]["tools"][0]["name"] == "test.echo");

    json echoed = c.call(3, "test.echo", {{"text", "hi"}, {"_meta", {{"progress_token", "x"}}}});
    CHECK(echoed["id"] == 3);
    CHECK(echoed["result"]["content"]["text"] == "hi");
    CHECK(echoed["result"]["diagnostics"][0]["message"] == "echoed");
}

TEST_CASE("A wrong token is refused and the connection closed", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    CHECK(c.hello("wrong")["error"]["code"] == -32001);
    CHECK(c.closed_by_server());
}

TEST_CASE("The first message on a connection must be rpc.hello", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    CHECK(c.call(1, "rpc.describe")["error"]["code"] == -32600);
    CHECK(c.closed_by_server());
}

TEST_CASE("An unsupported protocol version is refused with the supported list", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    json    reply = c.hello(TOKEN, 99);
    CHECK(reply["error"]["code"] == -32002);
    CHECK(reply["error"]["data"]["supported"] == json::array({PROTOCOL_VERSION}));
}

TEST_CASE("Invalid arguments fail with INVALID_ARGUMENT and the connection stays usable", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    c.hello();
    json bad = c.call(2, "test.echo", {{"text", 5}});
    CHECK(bad["error"]["code"] == -32000);
    CHECK(bad["error"]["data"]["aislicer_code"] == "INVALID_ARGUMENT");
    CHECK(c.call(3, "test.echo", {{"text", "ok"}})["result"]["content"]["text"] == "ok");
}

TEST_CASE("Tool errors are scrubbed of known secrets", "[AISlicer]")
{
    add_secret("Rpc-Secret-7731");
    Fixture f;
    Client  c(f.socket_path);
    c.hello();
    const json internal = c.call(2, "test.leak");
    CHECK(internal["error"]["data"]["aislicer_code"] == "INTERNAL");
    CHECK(internal["error"]["message"] == "upload to http://h/?k=*** failed");
    const json refused = c.call(3, "test.leak", {{"tool_error", true}});
    CHECK(refused["error"]["message"] == "refused ***");
    CHECK(refused["error"]["data"]["details"]["url"] == "http://h/?k=***");
}

TEST_CASE("An unknown tool is a method-not-found error", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    c.hello();
    CHECK(c.call(2, "test.nope")["error"]["code"] == -32601);
}

TEST_CASE("rpc.cancel ends a running call with CANCELLED", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    c.hello();
    c.send({{"jsonrpc", "2.0"}, {"id", 7}, {"method", "test.wait_for_cancel"}, {"params", json::object()}});
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    c.send({{"jsonrpc", "2.0"}, {"method", "rpc.cancel"}, {"params", {{"id", 7}}}});
    json reply = c.receive();
    CHECK(reply["id"] == 7);
    CHECK(reply["error"]["data"]["aislicer_code"] == "CANCELLED");
}

TEST_CASE("Progress notifications arrive before the call's result", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    c.hello();
    c.send({{"jsonrpc", "2.0"}, {"id", 4}, {"method", "test.progress"}, {"params", {{"_meta", {{"progress_token", "p1"}}}}}});
    json first = c.receive();
    CHECK(first["method"] == "progress");
    CHECK(first["params"]["progress_token"] == "p1");
    CHECK(first["params"]["total"] == 2.0);
    CHECK(c.receive()["id"] == 4);
}

#ifdef _WIN32

TEST_CASE("The pipe is open to its owner only", "[AISlicer]")
{
    Fixture      f;
    const HANDLE h = open_pipe(f.socket_path, READ_CONTROL);
    CHECK(win::owner_only_problem(h, SE_KERNEL_OBJECT).empty());
    ::CloseHandle(h);
}

TEST_CASE("A pipe name another program already serves is refused", "[AISlicer]")
{
    TempDir           dir;
    const std::string name = test_address(dir);
    // Created first and open to everyone, as a program squatting on the name would.
    const HANDLE squatter = ::CreateNamedPipeW(boost::nowide::widen(name).c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE,
                                               PIPE_UNLIMITED_INSTANCES, 0, 0, 0, nullptr);
    REQUIRE(squatter != INVALID_HANDLE_VALUE);
    Registry  registry = test_registry();
    RpcServer server(registry, {name, TOKEN, "AISlicer", "test", 1});
    CHECK_THROWS(server.start());
    ::CloseHandle(squatter);
    CHECK_NOTHROW(server.start());
}

TEST_CASE("A second server refuses a pipe name a running one serves", "[AISlicer]")
{
    TempDir           dir;
    const std::string name     = test_address(dir);
    Registry          registry = test_registry();
    RpcServer         first(registry, {name, TOKEN, "AISlicer", "test", 1});
    REQUIRE_NOTHROW(first.start());
    RpcServer second(registry, {name, TOKEN, "AISlicer", "test", 1});
    CHECK_THROWS(second.start());
    Client c(name); // the refused start left the running server alone
    CHECK(c.hello()["result"]["protocol"] == PROTOCOL_VERSION);
}

TEST_CASE("A pipe name outside the pipe namespace is refused", "[AISlicer]")
{
    Registry  registry = test_registry();
    RpcServer server(registry, {R"(C:\aislicer\rpc.sock)", TOKEN, "AISlicer", "test", 1});
    CHECK_THROWS(server.start());
}

TEST_CASE("Only processes of the current user pass the peer check", "[AISlicer]")
{
    CHECK(win::process_is_current_user(::GetCurrentProcessId()));
    CHECK_FALSE(win::process_is_current_user(4)); // the System process
    CHECK_FALSE(win::process_is_current_user(0)); // the idle process, no token
}

#else

TEST_CASE("The socket is accessible to its owner only", "[AISlicer]")
{
    Fixture     f;
    struct stat st{};
    REQUIRE(::stat(f.socket_path.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
}

TEST_CASE("The socket's folder is created with the folders above it", "[AISlicer]")
{
    TempDir           dir;
    const std::string path     = (dir.path / "a" / "b" / "rpc.sock").string();
    Registry          registry = test_registry();
    RpcServer         server(registry, {path, TOKEN, "AISlicer", "test", 1});
    REQUIRE_NOTHROW(server.start());
    CHECK((fs::status(dir.path / "a" / "b").permissions() & fs::perms_mask) == fs::owner_all);
}

TEST_CASE("A second server refuses a live socket and replaces a stale one", "[AISlicer]")
{
    TempDir           dir;
    const std::string path     = (dir.path / "rpc.sock").string();
    Registry          registry = test_registry();
    {
        // A socket file nobody listens on, as a crashed instance leaves behind.
        boost::asio::io_context io;
        stream::acceptor        stale(io, stream::endpoint(path));
    }
    RpcServer first(registry, {path, TOKEN, "AISlicer", "test", 1});
    REQUIRE_NOTHROW(first.start());
    RpcServer second(registry, {path, TOKEN, "AISlicer", "test", 1});
    CHECK_THROWS(second.start());
    CHECK(fs::exists(path)); // the refused start left the live socket alone
}

#endif

TEST_CASE("A message with a non-string method is rejected and the connection stays usable", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    c.hello();
    c.send({{"jsonrpc", "2.0"}, {"id", 2}, {"method", 5}});
    json bad = c.receive();
    CHECK(bad["id"] == 2);
    CHECK(bad["error"]["code"] == -32600);
    CHECK(c.call(3, "test.echo", {{"text", "ok"}})["result"]["content"]["text"] == "ok");
}

TEST_CASE("A message nested too deeply is rejected before parsing", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    c.hello();
    c.send_raw(std::string(1000, '[') + std::string(1000, ']'));
    CHECK(c.receive()["error"]["code"] == -32700);
    CHECK(c.call(3, "test.echo", {{"text", "ok"}})["result"]["content"]["text"] == "ok");
}

TEST_CASE("A request id already running is refused", "[AISlicer]")
{
    Fixture f;
    Client  c(f.socket_path);
    c.hello();
    c.send({{"jsonrpc", "2.0"}, {"id", 7}, {"method", "test.wait_for_cancel"}, {"params", json::object()}});
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(c.call(7, "test.wait_for_cancel")["error"]["code"] == -32600);
    c.send({{"jsonrpc", "2.0"}, {"method", "rpc.cancel"}, {"params", {{"id", 7}}}});
    CHECK(c.receive()["error"]["data"]["aislicer_code"] == "CANCELLED");
}

TEST_CASE("A client that does not say hello in time is disconnected", "[AISlicer]")
{
    TempDir            dir;
    RpcServer::Options opt{test_address(dir), TOKEN, "AISlicer", "test", 1};
    opt.hello_timeout = std::chrono::milliseconds(100);
    Registry  registry = test_registry();
    RpcServer server(registry, opt);
    server.start();
    Client c(opt.socket_path);
    CHECK(c.closed_by_server());
}

TEST_CASE("Connections beyond the session limit are refused", "[AISlicer]")
{
    TempDir            dir;
    RpcServer::Options opt{test_address(dir), TOKEN, "AISlicer", "test", 1};
    opt.max_sessions = 1;
    Registry  registry = test_registry();
    RpcServer server(registry, opt);
    server.start();
    Client first(opt.socket_path);
    CHECK(first.hello()["result"]["protocol"] == PROTOCOL_VERSION);
    Client second(opt.socket_path);
    CHECK(second.closed_by_server());
    CHECK(first.call(2, "test.echo", {{"text", "ok"}})["result"]["content"]["text"] == "ok");
}

#ifdef _WIN32

TEST_CASE("A token folder others can write is refused", "[AISlicer]")
{
    TempDir            dir;
    const fs::path     shared = dir.path / "shared";
    const std::wstring me     = win::current_user_sid();
    create_with_sddl(shared, L"D:P(A;OICI;GA;;;" + me + L")(A;OICI;GA;;;WD)", true);
    CHECK_THROWS(load_or_create_token((shared / "mcp_token").string()));
}

TEST_CASE("The token file is created private and then reused", "[AISlicer]")
{
    TempDir           dir;
    const fs::path    folder = dir.path / "aislicer";
    const std::string file   = (folder / "mcp_token").string();
    const std::string token  = load_or_create_token(file);
    CHECK(token.size() == 64);
    CHECK(problem_of(folder, true).empty());
    CHECK(problem_of(file, false).empty());
    CHECK(load_or_create_token(file) == token);
}

TEST_CASE("A token file that others can read is refused", "[AISlicer]")
{
    TempDir            dir;
    const fs::path     folder = dir.path / "aislicer";
    const std::wstring me     = win::current_user_sid();
    create_with_sddl(folder, L"D:P(A;OICI;GA;;;" + me + L")", true);
    create_with_sddl(folder / "own_token", L"D:P(A;;GA;;;" + me + L")", false);
    CHECK(load_or_create_token((folder / "own_token").string()) == TOKEN); // the folder itself is fine
    create_with_sddl(folder / "mcp_token", L"D:P(A;;GA;;;" + me + L")(A;;GR;;;WD)", false);
    CHECK_THROWS(load_or_create_token((folder / "mcp_token").string()));
}

TEST_CASE("A token file or folder behind a junction is refused", "[AISlicer]")
{
    TempDir         dir;
    const fs::path  real = dir.path / "real";
    load_or_create_token((real / "mcp_token").string()); // a private folder with a valid token
    REQUIRE(make_junction(dir.path / "aislicer", real));
    CHECK_THROWS(load_or_create_token((dir.path / "aislicer" / "mcp_token").string()));
    REQUIRE(make_junction(real / "linked_token", real));
    CHECK_THROWS(load_or_create_token((real / "linked_token").string()));
}

#else

TEST_CASE("A socket folder others can reach is refused", "[AISlicer]")
{
    TempDir         dir;
    const fs::path  open = dir.path / "open";
    fs::create_directories(open);
    fs::permissions(open, fs::owner_all | fs::group_read | fs::group_exe | fs::others_read | fs::others_exe);
    Registry  registry = test_registry();
    RpcServer server(registry, {(open / "rpc.sock").string(), TOKEN, "AISlicer", "test", 1});
    CHECK_THROWS(server.start());
}

TEST_CASE("A token folder others can write is refused", "[AISlicer]")
{
    TempDir        dir;
    const fs::path shared = dir.path / "shared";
    fs::create_directories(shared);
    fs::permissions(shared, fs::all_all);
    CHECK_THROWS(load_or_create_token((shared / "mcp_token").string()));
}

TEST_CASE("The token file is created private and then reused", "[AISlicer]")
{
    TempDir           dir;
    const std::string file  = (dir.path / "aislicer" / "mcp_token").string();
    const std::string token = load_or_create_token(file);
    CHECK(token.size() == 64);
    struct stat st{};
    REQUIRE(::stat(file.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
    CHECK(load_or_create_token(file) == token);
}

TEST_CASE("A token file that others can read is refused", "[AISlicer]")
{
    TempDir           dir;
    const std::string file = (dir.path / "mcp_token").string();
    std::ofstream(file) << TOKEN;
    ::chmod(file.c_str(), 0644);
    CHECK_THROWS(load_or_create_token(file));
}

#endif

TEST_CASE("Tokens compare equal only when identical", "[AISlicer]")
{
    CHECK(tokens_equal(TOKEN, TOKEN));
    CHECK_FALSE(tokens_equal(TOKEN, TOKEN.substr(0, 63) + "0"));
    CHECK_FALSE(tokens_equal(TOKEN, TOKEN.substr(0, 10)));
}


namespace {

// The next line from the server, or nullopt when none arrives within `wait`. Throws
// boost::system::system_error when the server closed the connection.
std::optional<std::string> receive_line(Client& c, std::chrono::milliseconds wait)
{
    boost::system::error_code ec;
    bool                      done = false;
    boost::asio::async_read_until(c.socket, c.buf, '\n', [&](const boost::system::error_code& e, std::size_t) {
        ec   = e;
        done = true;
    });
    c.io.restart();
    c.io.run_for(wait);
    if (!done) {
        c.socket.cancel();
        c.io.restart();
        c.io.run();
        return std::nullopt;
    }
    if (ec)
        throw boost::system::system_error(ec);
    std::istream in(&c.buf);
    std::string  line;
    std::getline(in, line);
    return line;
}

// Why `line` is not a well-formed JSON-RPC 2.0 message from the server; empty when it is one.
std::string malformed(const std::string& line)
{
    const json msg = json::parse(line, nullptr, false);
    if (msg.is_discarded() || !msg.is_object() || msg.value("jsonrpc", "") != "2.0")
        return "not a JSON-RPC 2.0 object";
    if (msg.contains("method"))
        return msg["method"].is_string() ? "" : "a notification whose method is no string";
    if (!msg.contains("id") || msg.contains("result") == msg.contains("error"))
        return "a reply needs an id and exactly one of result and error";
    if (msg.contains("error") && !(msg["error"].value("code", json()).is_number_integer() && msg["error"].value("message", json()).is_string()))
        return "an error needs an integer code and a message";
    return "";
}

} // namespace

TEST_CASE("Fuzzed JSON-RPC messages get well-formed replies and leave the server serving", "[AISlicer][Fuzz]")
{
    // One message of each kind the server handles. Each round sends one of them edited at the byte
    // level, or an arbitrary JSON value, then an echo call that must still be answered.
    const std::string corpus[] = {
        R"({"jsonrpc":"2.0","id":7,"method":"test.echo","params":{"text":"hi"}})",
        R"({"jsonrpc":"2.0","id":"d","method":"rpc.describe","params":{}})",
        R"({"jsonrpc":"2.0","method":"rpc.cancel","params":{"id":7}})",
        R"({"jsonrpc":"2.0","id":8,"method":"test.leak","params":{"tool_error":true}})",
        R"({"jsonrpc":"2.0","id":9,"method":"test.progress","params":{"_meta":{"progress_token":1}}})",
        R"({"jsonrpc":"2.0","id":10,"method":"no.such_tool","params":{"a":[1,2.5,null,true]}})",
        R"([{"jsonrpc":"2.0","id":11,"method":"test.echo","params":{"text":"batch"}}])",
        R"({"jsonrpc":"2.0","id":12,"method":"rpc.hello","params":{"protocol":1,"token":"x","client":{"name":"f"}}})",
        R"({"jsonrpc":"1.0","id":null,"method":"test.echo","params":"text"})",
    };
    aislicer_fuzz::Gen      g(aislicer_fuzz::env_or("AISLICER_FUZZ_SEED", 1));
    const std::uint64_t     iterations = aislicer_fuzz::env_or("AISLICER_FUZZ_ITERATIONS", 1500);
    Fixture                 f;
    std::unique_ptr<Client> c;
    auto                    connect = [&] {
        c = std::make_unique<Client>(f.socket_path);
        REQUIRE(c->hello()["result"]["protocol"] == PROTOCOL_VERSION);
    };
    connect();
    std::size_t reconnects = 0;
    std::string problem;
    for (std::uint64_t i = 0; i < iterations && problem.empty(); ++i) {
        const std::size_t n    = std::size(corpus);
        std::string       line = g.percent(20) ? g.value(4).dump(-1, ' ', false, json::error_handler_t::replace) :
                                                 g.mutate(corpus[g.below(n)], corpus[g.below(n)]);
        std::replace(line.begin(), line.end(), '\n', ' ');
        const std::string probe = "probe-" + std::to_string(i);
        try {
            c->send_raw(line);
            c->send({{"jsonrpc", "2.0"}, {"id", probe}, {"method", "test.echo"}, {"params", {{"text", probe}}}});
            for (;;) {
                const std::optional<std::string> reply = receive_line(*c, std::chrono::seconds(10));
                if (!reply) {
                    problem = "no answer to the echo call after " + line;
                    break;
                }
                if (const std::string bad = malformed(*reply); !bad.empty()) {
                    problem = bad + ": " + *reply + " after " + line;
                    break;
                }
                const json msg = json::parse(*reply);
                if (msg.contains("id") && msg["id"] == probe) {
                    if (msg["result"]["content"]["text"] != probe)
                        problem = "a wrong echo answer " + *reply + " after " + line;
                    break;
                }
            }
        } catch (const boost::system::system_error&) {
            // The server may close a connection that broke the protocol; a new one must still work.
            ++reconnects;
            connect();
        }
    }
    INFO(problem);
    CHECK(problem.empty());
    UNSCOPED_INFO("connections the server closed: " << reconnects);
    connect();
    CHECK(c->call(2, "test.echo", {{"text", "still here"}})["result"]["content"]["text"] == "still here");
}
#else

TEST_CASE("The RPC server needs Unix sockets", "[AISlicer]") { SKIP("Linux and macOS only"); }

#endif
