// SPDX-License-Identifier: AGPL-3.0-only
// The RPC server and token file against a real Unix socket (docs/plan/08-core-protocol.md).
#include <Registry.hpp>
#include <RpcServer.hpp>
#include <Token.hpp>

#include <boost/asio/error.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#if defined(__linux__) || defined(__APPLE__)

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>

#include <sys/stat.h>

#include <chrono>
#include <fstream>
#include <istream>
#include <string>
#include <thread>

using namespace Slic3r::AISlicer;
using json   = nlohmann::json;
using stream = boost::asio::local::stream_protocol;
namespace fs = boost::filesystem;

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

    ToolDef progress;
    progress.name = "test.progress";
    progress.run  = [](const json&, CallContext& ctx) {
        ctx.progress(1, 2, "half");
        return ToolResult{};
    };
    r.add(progress);
    return r;
}

struct Client
{
    boost::asio::io_context io;
    stream::socket          socket{io};
    boost::asio::streambuf  buf;

    explicit Client(const std::string& path) { socket.connect(stream::endpoint(path)); }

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
        return ec == boost::asio::error::eof || ec == boost::asio::error::connection_reset;
    }
};

struct Fixture
{
    TempDir     dir;
    std::string socket_path = (dir.path / "rpc.sock").string();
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

TEST_CASE("The socket is accessible to its owner only", "[AISlicer]")
{
    Fixture     f;
    struct stat st{};
    REQUIRE(::stat(f.socket_path.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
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
    RpcServer::Options opt{(dir.path / "rpc.sock").string(), TOKEN, "AISlicer", "test", 1};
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
    RpcServer::Options opt{(dir.path / "rpc.sock").string(), TOKEN, "AISlicer", "test", 1};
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

TEST_CASE("Tokens compare equal only when identical", "[AISlicer]")
{
    CHECK(tokens_equal(TOKEN, TOKEN));
    CHECK_FALSE(tokens_equal(TOKEN, TOKEN.substr(0, 63) + "0"));
    CHECK_FALSE(tokens_equal(TOKEN, TOKEN.substr(0, 10)));
}

#else

TEST_CASE("The RPC server needs Unix sockets", "[AISlicer]") { SKIP("Linux and macOS only"); }

#endif
