// SPDX-License-Identifier: AGPL-3.0-only
// Newline-delimited JSON-RPC 2.0 over a Unix socket (docs/plan/08-core-protocol.md). One I/O
// thread owns the sockets; tool bodies run on a small worker pool so a call that waits (for the UI
// thread, for slicing) never blocks other connections or rpc.cancel.
#pragma once

#include "Registry.hpp"

#include <cstddef>
#include <memory>
#include <string>

namespace Slic3r::AISlicer {

constexpr int PROTOCOL_VERSION = 1;

class RpcServer
{
public:
    struct Options
    {
        std::string socket_path;
        std::string token;
        std::string server_name = "AISlicer";
        std::string server_version;
        std::size_t workers = 4;
    };

    // `registry` must outlive the server.
    RpcServer(const Registry& registry, Options options);
    ~RpcServer();
    RpcServer(const RpcServer&)            = delete;
    RpcServer& operator=(const RpcServer&) = delete;

    // Binds the socket (mode 0600; parent directory created 0700 if missing) and starts serving.
    // A leftover socket is removed only if nothing answers on it. Throws std::runtime_error.
    void start();
    // Closes every connection, cancels running calls, waits for them and removes the socket.
    // Idempotent; also run by the destructor.
    void stop();
    // Sends a notification to every authenticated connection. Thread-safe.
    void notify_all(const std::string& method, const json& params);

    struct Impl;

private:
    std::unique_ptr<Impl> m;
};

} // namespace Slic3r::AISlicer
