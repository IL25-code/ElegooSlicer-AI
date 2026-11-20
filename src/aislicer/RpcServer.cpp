// SPDX-License-Identifier: AGPL-3.0-only
#include "RpcServer.hpp"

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

#if defined(__linux__) || defined(__APPLE__)

#include <boost/asio/buffer.hpp>
#include <boost/asio/buffers_iterator.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>

#include <sys/socket.h>
#if defined(__linux__)
#include <asm-generic/socket.h> // SOL_SOCKET, SO_PEERCRED as include-cleaner maps them
#endif
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <thread>

namespace Slic3r::AISlicer {

namespace {

using stream = boost::asio::local::stream_protocol;
using boost::system::error_code;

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

json tool_error(const json& id, const std::string& code, const std::string& message, const json& details, const json& diagnostics)
{
    return rpc_error(id, -32000, message, {{"aislicer_code", code}, {"details", details}, {"diagnostics", diagnostics}});
}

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

} // namespace

struct RpcSession;

struct RpcServer::Impl
{
    Impl(const Registry& r, Options o) : registry(r), opt(std::move(o)) {}

    const Registry&                                                          registry;
    Options                                                                  opt;
    boost::asio::io_context                                                  io;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> guard{io.get_executor()};
    stream::acceptor                                                         acceptor{io};
    std::unique_ptr<boost::asio::thread_pool>                                pool;
    std::thread                                                              io_thread;
    std::set<std::shared_ptr<RpcSession>>                                       sessions; // I/O thread only
    std::atomic<bool>                                                        running{false};

    void prepare_socket_path();
    void accept();
};

// One connection. Every member is touched on the I/O thread only.
struct RpcSession : std::enable_shared_from_this<RpcSession>
{
    RpcSession(RpcServer::Impl& s, stream::socket sock) : srv(s), socket(std::move(sock)) {}

    RpcServer::Impl&                                          srv;
    stream::socket                                            socket;
    boost::asio::streambuf                                    buf{MAX_LINE};
    std::deque<std::string>                                   out;
    bool                                                      writing = false;
    bool                                                      authed  = false;
    bool                                                      closing = false; // close once `out` drains
    std::map<std::string, std::shared_ptr<std::atomic<bool>>> inflight;  // request id (dumped) -> cancel flag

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

    void handle(const std::string& line)
    {
        json msg = json::parse(line, nullptr, false);
        if (msg.is_discarded() || !msg.is_object()) {
            send(rpc_error(nullptr, -32700, "Parse error"));
            return;
        }
        const bool        is_request = msg.contains("id");
        const json        id         = msg.value("id", json());
        const std::string method     = msg.value("method", std::string());
        json              params     = msg.contains("params") ? msg["params"] : json::object();

        if (!authed) {
            hello(is_request, id, method, params);
            return;
        }
        if (!is_request) {
            if (method == "rpc.cancel" && params.is_object() && params.contains("id"))
                if (auto it = inflight.find(params["id"].dump()); it != inflight.end())
                    it->second->store(true, std::memory_order_release);
            return;
        }
        if (method == "rpc.describe")
            return send(rpc_result(id, srv.registry.describe()));
        const ToolDef* tool = srv.registry.find(method);
        if (tool == nullptr)
            return send(rpc_error(id, -32601, "Unknown tool \"" + method + "\""));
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
                BOOST_LOG_TRIVIAL(error) << "AISlicer MCP: " << tool.name << " failed: " << e.what();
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
        out.push_back(msg.dump(-1, ' ', false, json::error_handler_t::replace) + "\n");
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
        error_code ec;
        socket.close(ec);
        srv.sessions.erase(shared_from_this());
    }
};

void RpcServer::Impl::prepare_socket_path()
{
    const std::string& path = opt.socket_path;
    if (path.empty() || path.size() >= sizeof(sockaddr_un{}.sun_path))
        throw std::runtime_error("Invalid MCP socket path \"" + path + "\"");
    const auto slash = path.rfind('/');
    if (slash != std::string::npos && slash > 0 && ::mkdir(path.substr(0, slash).c_str(), 0700) != 0 && errno != EEXIST)
        throw std::runtime_error("Cannot create " + path.substr(0, slash) + ": " + std::strerror(errno));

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

void RpcServer::Impl::accept()
{
    acceptor.async_accept([this](const error_code& ec, stream::socket sock) {
        if (ec) {
            if (ec != boost::asio::error::operation_aborted && acceptor.is_open())
                accept();
            return;
        }
        if (peer_is_same_user(sock.native_handle())) {
            auto s = std::make_shared<RpcSession>(*this, std::move(sock));
            sessions.insert(s);
            s->read();
        } else {
            BOOST_LOG_TRIVIAL(warning) << "AISlicer MCP: refused a connection from another user";
            error_code ignore;
            sock.close(ignore);
        }
        accept();
    });
}

RpcServer::RpcServer(const Registry& registry, Options options) : m(std::make_unique<Impl>(registry, std::move(options))) {}

RpcServer::~RpcServer() { stop(); }

void RpcServer::start()
{
    if (m->running.load())
        return;
    m->prepare_socket_path();
    const stream::endpoint ep(m->opt.socket_path);
    m->acceptor.open(ep.protocol());
    m->acceptor.bind(ep);
    m->acceptor.listen();
    if (::chmod(m->opt.socket_path.c_str(), 0600) != 0) {
        m->acceptor.close();
        ::unlink(m->opt.socket_path.c_str());
        throw std::runtime_error("Cannot restrict " + m->opt.socket_path + ": " + std::strerror(errno));
    }
    m->pool = std::make_unique<boost::asio::thread_pool>(m->opt.workers);
    m->accept();
    m->running.store(true);
    m->io_thread = std::thread([impl = m.get()] { impl->io.run(); });
}

void RpcServer::stop()
{
    if (!m || !m->running.exchange(false))
        return;
    boost::asio::post(m->io, [impl = m.get()] {
        error_code ec;
        impl->acceptor.close(ec);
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
    ::unlink(m->opt.socket_path.c_str());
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

#else // no Unix sockets

namespace Slic3r::AISlicer {

struct RpcServer::Impl
{};

RpcServer::RpcServer(const Registry&, Options) {}
RpcServer::~RpcServer() = default;
void RpcServer::start() { throw std::runtime_error("The AISlicer MCP core is available on Linux and macOS only"); }
void RpcServer::stop() {}
void RpcServer::notify_all(const std::string&, const json&) {}

} // namespace Slic3r::AISlicer

#endif
