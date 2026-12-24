// SPDX-License-Identifier: AGPL-3.0-only
#include "RpcServer.hpp"

#include "PrinterLogic.hpp"
#include "Registry.hpp"
#include "Token.hpp"

#include <boost/asio/error.hpp>
#include <boost/log/trivial.hpp>

#include <memory>
#include <cstddef>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)

#include <boost/asio/buffer.hpp>
#include <boost/asio/buffers_iterator.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>

#ifdef _WIN32
#include "WinSecurity.hpp"

#include <boost/asio/windows/overlapped_ptr.hpp>
#include <boost/asio/windows/stream_handle.hpp>
#include <boost/nowide/convert.hpp>

#include <windows.h>

#include <cstring>
#else
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include <sys/socket.h>
#if defined(__linux__)
#include <asm-generic/socket.h> // SOL_SOCKET, SO_PEERCRED as include-cleaner maps them
#endif
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <set>
#include <thread>

namespace Slic3r::AISlicer {

namespace {

using boost::system::error_code;
#ifdef _WIN32
using Connection = boost::asio::windows::stream_handle; // a connected instance of the named pipe
#else
using stream     = boost::asio::local::stream_protocol;
using Connection = stream::socket;
#endif

// Largest accepted line; rendered PNGs travel base64-encoded in replies, requests are small.
constexpr std::size_t MAX_LINE = 64 * 1024 * 1024;

json rpc_result(const json& id, json result)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}

json rpc_error(const json& id, int code, const std::string& message, json data = nullptr)
{
    json err = {{"code", code}, {"message", message}};
    if (!data.is_null())
        err["data"] = std::move(data);
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", std::move(err)}};
}

// Every tool error passes scrub(), so no tool can leak a printer secret through an exception text
// (upstream host code puts URLs and replies into its messages).
json tool_error(const json& id, const std::string& code, const std::string& message, const json& details, const json& diagnostics)
{
    return rpc_error(id, -32000, scrub(message), {{"aislicer_code", code}, {"details", scrub(details)}, {"diagnostics", scrub(diagnostics)}});
}

// True when `text` nests arrays and objects deeper than `limit`. Checked before parsing, because
// copying or printing a deeply nested json value recurses once per level and can overflow the stack.
bool nesting_exceeds(const std::string& text, int limit)
{
    int  depth     = 0;
    bool in_string = false;
    bool escaped   = false;
    for (const char c : text) {
        if (in_string) {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                in_string = false;
        } else if (c == '"') {
            in_string = true;
        } else if (c == '[' || c == '{') {
            if (++depth > limit)
                return true;
        } else if (c == ']' || c == '}') {
            --depth;
        }
    }
    return false;
}

// JSON-RPC ids are strings, integers or null; anything else is refused before it is copied around.
bool valid_id(const json& id) { return id.is_null() || id.is_string() || id.is_number_integer(); }

#ifdef _WIN32
// The pipe's DACL already keeps other accounts out; this is the peer-UID check of the Unix socket.
bool peer_is_same_user(HANDLE pipe)
{
    ULONG pid = 0;
    return ::GetNamedPipeClientProcessId(pipe, &pid) && win::process_is_current_user(pid);
}
#else
bool peer_is_same_user(int fd)
{
#if defined(__linux__)
    struct ucred cred{};
    socklen_t    len = sizeof cred;
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 && cred.uid == ::getuid();
#else
    uid_t uid = 0;
    gid_t gid = 0;
    return ::getpeereid(fd, &uid, &gid) == 0 && uid == ::getuid();
#endif
}
#endif

} // namespace

struct RpcSession;

struct RpcServer::Impl
{
    Impl(const Registry& r, Options o) : registry(r), opt(std::move(o)) {}

    const Registry&                                                          registry;
    Options                                                                  opt;
    boost::asio::io_context                                                  io;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> guard{io.get_executor()};
#ifdef _WIN32
    std::wstring                                                             pipe_name;
    std::unique_ptr<Connection>                                              listening; // the instance waiting for a client
#else
    stream::acceptor                                                         acceptor{io};
#endif
    boost::asio::steady_timer                                                accept_retry{io};
    std::unique_ptr<boost::asio::thread_pool>                                pool;
    std::thread                                                              io_thread;
    std::set<std::shared_ptr<RpcSession>>                                       sessions; // I/O thread only
    std::atomic<bool>                                                        running{false};

    void listen();         // throws when the address is taken or cannot be secured
    void close_listener(); // I/O thread
    void remove_address();
    void accept();
    void serve(Connection conn, bool same_user);
#ifdef _WIN32
    HANDLE create_instance(bool first);
#else
    void prepare_socket_path();
#endif
};

// One connection. Every member is touched on the I/O thread only.
struct RpcSession : std::enable_shared_from_this<RpcSession>
{
    RpcSession(RpcServer::Impl& s, Connection sock) : srv(s), socket(std::move(sock)), hello_timer(s.io) {}

    RpcServer::Impl&                                          srv;
    Connection                                                socket;
    boost::asio::steady_timer                                 hello_timer;
    boost::asio::streambuf                                    buf{MAX_LINE};
    std::deque<std::string>                                   out;
    std::size_t                                               queued_bytes = 0; // total size of `out`
    bool                                                      writing = false;
    bool                                                      authed  = false;
    bool                                                      closing = false; // close once `out` drains
    std::map<std::string, std::shared_ptr<std::atomic<bool>>> inflight;  // request id (dumped) -> cancel flag

    // A connection that does not authenticate in time is dropped, so idle connections cannot hold
    // file descriptors and buffers.
    void start()
    {
        std::weak_ptr<RpcSession> weak = shared_from_this();
        hello_timer.expires_after(srv.opt.hello_timeout);
        hello_timer.async_wait([weak](const error_code& ec) {
            if (auto s = weak.lock(); s && !ec && !s->authed) {
                BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: dropped a connection that did not send rpc.hello in time";
                s->close();
            }
        });
        read();
    }

    void read()
    {
        auto self = shared_from_this();
        boost::asio::async_read_until(socket, buf, '\n', [self](const error_code& ec, std::size_t n) {
            if (ec)
                return self->close(); // also a line over MAX_LINE (not_found)
            // The iterator refers to the buffer sequence, so keep the sequence alive in a variable.
            const auto  data = self->buf.data();
            std::string line(boost::asio::buffers_begin(data), boost::asio::buffers_begin(data) + static_cast<std::ptrdiff_t>(n) - 1);
            self->buf.consume(n);
            self->handle(line);
            if (!self->closing && self->socket.is_open())
                self->read();
        });
    }

    // Never throws: an exception here would leave the I/O thread and end the whole process.
    void handle(const std::string& line)
    {
        try {
            handle_message(line);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: rejected a malformed message: " << e.what();
            if (!authed)
                closing = true;
            send(rpc_error(nullptr, -32600, "Invalid request"));
        }
    }

    void handle_message(const std::string& line)
    {
        if (nesting_exceeds(line, srv.opt.max_depth)) {
            if (!authed)
                closing = true;
            return send(rpc_error(nullptr, -32700, "Parse error: nested too deeply"));
        }
        json msg = json::parse(line, nullptr, false);
        if (msg.is_discarded() || !msg.is_object()) {
            if (!authed)
                closing = true;
            return send(rpc_error(nullptr, -32700, "Parse error"));
        }
        const bool is_request = msg.contains("id");
        const auto method_it  = msg.find("method");
        if ((is_request && !valid_id(msg["id"])) || method_it == msg.end() || !method_it->is_string()) {
            if (!authed)
                closing = true;
            return send(rpc_error(is_request && valid_id(msg["id"]) ? msg["id"] : json(), -32600, "Invalid request"));
        }
        const json        id     = is_request ? msg["id"] : json();
        const std::string method = method_it->get<std::string>();
        json              params = msg.contains("params") ? msg["params"] : json::object();

        if (!authed) {
            hello(is_request, id, method, params);
            return;
        }
        if (!is_request) {
            if (method == "rpc.cancel" && params.is_object() && params.contains("id") && valid_id(params["id"]))
                if (auto it = inflight.find(params["id"].dump()); it != inflight.end())
                    it->second->store(true, std::memory_order_release);
            return;
        }
        if (method == "rpc.describe")
            return send(rpc_result(id, srv.registry.describe()));
        const ToolDef* tool = srv.registry.find(method);
        if (tool == nullptr)
            return send(rpc_error(id, -32601, "Unknown tool \"" + method + "\""));
        if (inflight.count(id.dump()) != 0)
            return send(rpc_error(id, -32600, "Request id " + id.dump() + " is already in use by a running call"));
        if (inflight.size() >= srv.opt.max_inflight)
            return send(tool_error(id, "BUSY",
                                   "Too many calls are running on this connection (limit " + std::to_string(srv.opt.max_inflight) + ")",
                                   json::object(), json::array()));
        start_call(*tool, id, std::move(params));
    }

    void hello(bool is_request, const json& id, const std::string& method, const json& params)
    {
        closing = true; // every failure below ends the connection
        if (!is_request || method != "rpc.hello")
            return send(rpc_error(id, -32600, "The first message must be rpc.hello"));
        if (!params.is_object() || params.value("protocol", json()) != json(PROTOCOL_VERSION))
            return send(rpc_error(id, -32002, "Unsupported protocol", {{"supported", {PROTOCOL_VERSION}}}));
        const auto token = params.find("token");
        if (token == params.end() || !token->is_string() || !tokens_equal(token->get<std::string>(), srv.opt.token)) {
            BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: rejected a connection with a wrong token";
            return send(rpc_error(id, -32001, "Unauthorized"));
        }
        closing = false;
        authed  = true;
        send(rpc_result(id, {{"protocol", PROTOCOL_VERSION},
                             {"server", {{"name", srv.opt.server_name}, {"version", srv.opt.server_version}}}}));
    }

    void start_call(const ToolDef& tool, const json& id, json params)
    {
        auto              ctx = std::make_shared<CallContext>();
        const std::string key = id.dump();
        inflight[key]         = ctx->cancelled;

        json progress_token;
        if (params.is_object() && params.contains("_meta") && params["_meta"].is_object())
            progress_token = params["_meta"].value("progress_token", json());
        if (!progress_token.is_null()) {
            std::weak_ptr<RpcSession> weak = shared_from_this();
            ctx->progress = [weak, progress_token, &io = srv.io](double p, double total, const std::string& message) {
                boost::asio::post(io, [weak, progress_token, p, total, message] {
                    if (auto s = weak.lock()) {
                        json n = {{"progress_token", progress_token}, {"progress", p}};
                        if (total > 0)
                            n["total"] = total;
                        if (!message.empty())
                            n["message"] = message;
                        s->send({{"jsonrpc", "2.0"}, {"method", "progress"}, {"params", std::move(n)}});
                    }
                });
            };
        }

        auto self = shared_from_this();
        boost::asio::post(*srv.pool, [self, &tool, id, key, ctx, params = std::move(params)]() mutable {
            json reply;
            try {
                reply = rpc_result(id, call_tool(tool, std::move(params), *ctx));
            } catch (const ToolError& e) {
                reply = tool_error(id, e.code(), e.what(), e.details(), ctx->diagnostics);
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: " << tool.name << " failed: " << scrub(std::string(e.what()));
                reply = tool_error(id, "INTERNAL", e.what(), json::object(), ctx->diagnostics);
            }
            boost::asio::post(self->srv.io, [self, key, reply = std::move(reply)]() {
                self->inflight.erase(key);
                self->send(reply);
            });
        });
    }

    void send(const json& msg)
    {
        if (!socket.is_open())
            return;
        std::string line = msg.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
        if (queued_bytes + line.size() > srv.opt.max_queued_bytes) {
            // The client is not reading what it asked for; keeping the output would grow without bound.
            BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: dropped a connection that stopped reading its replies";
            return close();
        }
        queued_bytes += line.size();
        out.push_back(std::move(line));
        if (!writing)
            write_next();
    }

    void write_next()
    {
        writing   = true;
        auto self = shared_from_this();
        boost::asio::async_write(socket, boost::asio::buffer(out.front()), [self](const error_code& ec, std::size_t) {
            if (ec) {
                self->writing = false;
                return self->close();
            }
            self->queued_bytes -= self->out.front().size();
            self->out.pop_front();
            if (!self->out.empty())
                return self->write_next();
            self->writing = false;
            if (self->closing)
                self->close();
        });
    }

    void close()
    {
        for (auto& [key, flag] : inflight)
            flag->store(true, std::memory_order_release);
        inflight.clear();
        hello_timer.cancel();
        error_code ec;
        socket.close(ec);
        srv.sessions.erase(shared_from_this());
    }
};

void RpcServer::Impl::serve(Connection conn, bool same_user)
{
    error_code ignore;
    if (!same_user) {
        BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: refused a connection from another user";
        conn.close(ignore);
    } else if (sessions.size() >= opt.max_sessions) {
        BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: refused a connection, " << opt.max_sessions << " are already open";
        conn.close(ignore);
    } else {
        auto s = std::make_shared<RpcSession>(*this, std::move(conn));
        sessions.insert(s);
        s->start();
    }
}

#ifdef _WIN32

HANDLE RpcServer::Impl::create_instance(bool first)
{
    // The first instance fixes who may add more (its DACL: this user only) and fails if the name is
    // taken, so nobody else can serve under it while this server runs.
    win::OwnerOnly security;
    return ::CreateNamedPipeW(pipe_name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                              PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES,
                              64 * 1024, 64 * 1024, 0, security.get());
}

void RpcServer::Impl::listen()
{
    const std::string& name   = opt.socket_path;
    const std::string  prefix = R"(\\.\pipe\)";
    if (name.size() <= prefix.size() || name.size() > 256 || _strnicmp(name.c_str(), prefix.c_str(), prefix.size()) != 0)
        throw std::runtime_error("Invalid MCP pipe name \"" + name + "\": it must start with " + prefix);
    pipe_name      = boost::nowide::widen(name);
    const HANDLE h = create_instance(true);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_ACCESS_DENIED || err == ERROR_PIPE_BUSY)
            throw std::runtime_error("Another AISlicer instance or another program is already serving " + name);
        throw std::runtime_error("Cannot create the pipe " + name + ": error " + std::to_string(err));
    }
    listening = std::make_unique<Connection>(io, h);
}

void RpcServer::Impl::close_listener()
{
    error_code ec;
    if (listening)
        listening->close(ec);
}

void RpcServer::Impl::remove_address() {} // a pipe disappears with its last handle

void RpcServer::Impl::accept()
{
    if (!listening) {
        const HANDLE h = create_instance(false);
        if (h == INVALID_HANDLE_VALUE) {
            // For example out of handles: retrying at once would spin the I/O thread.
            BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: cannot create a pipe instance: error " << ::GetLastError();
            accept_retry.expires_after(std::chrono::milliseconds(200));
            accept_retry.async_wait([this](const error_code& wait_ec) {
                if (!wait_ec && running.load())
                    accept();
            });
            return;
        }
        listening = std::make_unique<Connection>(io, h);
    }
    boost::asio::windows::overlapped_ptr op(io, [this](const error_code& ec, std::size_t) {
        std::unique_ptr<Connection> conn = std::move(listening);
        if (!running.load() || ec == boost::asio::error::operation_aborted)
            return;
        // A new instance waits before this one is served or closed, so the name never lapses.
        accept();
        if (ec) {
            BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: accept failed: " << ec.message();
            return;
        }
        const bool same_user = peer_is_same_user(conn->native_handle());
        serve(std::move(*conn), same_user);
    });
    const BOOL  ok  = ::ConnectNamedPipe(listening->native_handle(), op.get());
    const DWORD err = ::GetLastError();
    if (!ok && err == ERROR_PIPE_CONNECTED)
        op.complete(error_code(), 0); // the client connected between create and connect
    else if (!ok && err != ERROR_IO_PENDING)
        op.complete(error_code(static_cast<int>(err), boost::asio::error::get_system_category()), 0);
    else
        op.release();
}

#else

void RpcServer::Impl::prepare_socket_path()
{
    const std::string& path = opt.socket_path;
    if (path.empty() || path.size() >= sizeof(sockaddr_un{}.sun_path))
        throw std::runtime_error("Invalid MCP socket path \"" + path + "\"");
    const auto slash = path.rfind('/');
    if (slash == std::string::npos || slash == 0)
        throw std::runtime_error("The MCP socket path \"" + path + "\" must be inside a directory of its own");
    const std::string dir = path.substr(0, slash);
    error_code        parent_ec; // not needed: mkdir() below fails too, and says why
    boost::filesystem::create_directories(boost::filesystem::path(dir).parent_path(), parent_ec);
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        throw std::runtime_error("Cannot create " + dir + ": " + std::strerror(errno));
    // Only the 0700 directory keeps other users away from the socket before chmod() below runs and
    // from replacing it afterwards, so an existing directory has to be private too.
    struct stat dir_st{};
    if (::lstat(dir.c_str(), &dir_st) != 0 || !S_ISDIR(dir_st.st_mode) || dir_st.st_uid != ::geteuid() ||
        (dir_st.st_mode & 077) != 0)
        throw std::runtime_error("Refusing to serve in " + dir +
                                 ": it must be a real directory owned by this user with mode 0700");

    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0)
        return;
    if (!S_ISSOCK(st.st_mode))
        throw std::runtime_error(path + " exists and is not a socket");
    stream::socket probe(io);
    error_code     ec;
    probe.connect(stream::endpoint(path), ec);
    if (!ec)
        throw std::runtime_error("Another AISlicer instance is already serving " + path);
    ::unlink(path.c_str()); // stale: left behind by a crashed instance
}

void RpcServer::Impl::listen()
{
    prepare_socket_path();
    const stream::endpoint ep(opt.socket_path);
    acceptor.open(ep.protocol());
    acceptor.bind(ep);
    acceptor.listen();
    if (::chmod(opt.socket_path.c_str(), 0600) != 0) {
        acceptor.close();
        ::unlink(opt.socket_path.c_str());
        throw std::runtime_error("Cannot restrict " + opt.socket_path + ": " + std::strerror(errno));
    }
}

void RpcServer::Impl::close_listener()
{
    error_code ec;
    acceptor.close(ec);
}

void RpcServer::Impl::remove_address() { ::unlink(opt.socket_path.c_str()); }

void RpcServer::Impl::accept()
{
    acceptor.async_accept([this](const error_code& ec, stream::socket sock) {
        if (ec) {
            if (ec == boost::asio::error::operation_aborted || !acceptor.is_open())
                return;
            // For example out of file descriptors: retrying at once would spin the I/O thread.
            BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: accept failed: " << ec.message();
            accept_retry.expires_after(std::chrono::milliseconds(200));
            accept_retry.async_wait([this](const error_code& wait_ec) {
                if (!wait_ec && acceptor.is_open())
                    accept();
            });
            return;
        }
        const bool same_user = peer_is_same_user(sock.native_handle());
        serve(std::move(sock), same_user);
        accept();
    });
}

#endif

RpcServer::RpcServer(const Registry& registry, Options options) : m(std::make_unique<Impl>(registry, std::move(options))) {}

RpcServer::~RpcServer() { stop(); }

void RpcServer::start()
{
    if (m->running.load())
        return;
    m->listen();
    m->pool = std::make_unique<boost::asio::thread_pool>(m->opt.workers);
    m->running.store(true);
    m->accept();
    m->io_thread = std::thread([impl = m.get()] {
        // Handlers do not throw; this is the last line of defence, since an escaping exception
        // would terminate AISlicer.
        for (;;) {
            try {
                impl->io.run();
                return;
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: I/O handler failed: " << e.what();
            }
        }
    });
}

void RpcServer::stop()
{
    if (!m || !m->running.exchange(false))
        return;
    boost::asio::post(m->io, [impl = m.get()] {
        impl->close_listener();
        impl->accept_retry.cancel();
        auto open = impl->sessions; // close() erases from the set
        for (const auto& s : open)
            s->close();
    });
    // Running calls see their cancel flag (set by close() above) and return; their replies are
    // posted to the I/O thread, which keeps running until they are done.
    m->pool->join();
    m->guard.reset();
    m->io.stop();
    if (m->io_thread.joinable())
        m->io_thread.join();
    m->remove_address();
}

void RpcServer::notify_all(const std::string& method, const json& params)
{
    if (!m->running.load())
        return;
    boost::asio::post(m->io, [impl = m.get(), msg = json{{"jsonrpc", "2.0"}, {"method", method}, {"params", params}}] {
        for (const auto& s : impl->sessions)
            if (s->authed)
                s->send(msg);
    });
}

} // namespace Slic3r::AISlicer

#else // no supported transport

namespace Slic3r::AISlicer {

struct RpcServer::Impl
{};

RpcServer::RpcServer(const Registry&, Options) {}
RpcServer::~RpcServer() = default;
void RpcServer::start() { throw std::runtime_error("The AISlicer MCP core is available on Linux, macOS and Windows only"); }
void RpcServer::stop() {}
void RpcServer::notify_all(const std::string&, const json&) {}

} // namespace Slic3r::AISlicer

#endif
