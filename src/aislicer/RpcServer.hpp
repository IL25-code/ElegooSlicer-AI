// SPDX-License-Identifier: AGPL-3.0-only
// Newline-delimited JSON-RPC 2.0 over a Unix socket, or a named pipe on Windows
// (docs/plan/08-core-protocol.md). One I/O thread owns the connections; tool bodies run on a small worker pool so a call that waits (for the UI
// thread, for slicing) never blocks other connections or rpc.cancel.
#pragma once

#include "Registry.hpp"

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

namespace Slic3r::AISlicer {

constexpr int PROTOCOL_VERSION = 1;

class RpcServer
{
public:
    // The limits keep one misbehaving local client from exhausting AISlicer's memory, file
    // descriptors or worker threads; a client that exceeds one is disconnected or refused.
    struct Options
    {
        std::string               socket_path; // on Windows the pipe name, \\.\pipe\<name>
        std::string               token;
        std::string               server_name = "AISlicer";
        std::string               server_version;
        std::size_t               workers          = 8;
        std::size_t               max_sessions     = 8;    // open connections, authenticated or not
        std::chrono::milliseconds hello_timeout{5000};      // to send a valid rpc.hello
        std::size_t               max_inflight     = 16;   // concurrent calls per connection
        std::size_t               max_queued_bytes = 128 * 1024 * 1024; // unread output per connection
        int                       max_depth        = 64;   // JSON nesting of an incoming message
    };

    // `registry` must outlive the server.
    RpcServer(const Registry& registry, Options options);
    ~RpcServer();
    RpcServer(const RpcServer&)            = delete;
    RpcServer& operator=(const RpcServer&) = delete;

    // Binds the socket (mode 0600) and starts serving. The parent directory is created with mode
    // 0700 when missing; an existing one must belong to this user, be no symlink and be closed to
    // group and others. A leftover socket is removed only if nothing answers on it. On Windows it
    // creates the named pipe's first instance instead, open to this user and to local clients only,
    // and fails if any process already serves that name. Clients of another user are refused (the
    // peer UID, or on Windows the user SID of the pipe client's process). Throws std::runtime_error.
    void start();
    // Closes every connection, cancels running calls, waits for them and removes the socket (a pipe
    // goes away with its last handle).
    // Idempotent; also run by the destructor.
    void stop();
    // Sends a notification to every authenticated connection. Thread-safe.
    void notify_all(const std::string& method, const json& params);

    struct Impl;

private:
    std::unique_ptr<Impl> m;
};

} // namespace Slic3r::AISlicer
