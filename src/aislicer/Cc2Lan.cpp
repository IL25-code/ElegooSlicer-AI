// SPDX-License-Identifier: AGPL-3.0-only
#include "Cc2Lan.hpp"

#include "Registry.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::AISlicer {

namespace mqtt {

namespace {

std::string remaining_length(std::size_t n)
{
    std::string out;
    do {
        unsigned char byte = n % 128;
        n /= 128;
        if (n > 0)
            byte |= 0x80;
        out += char(byte);
    } while (n > 0);
    return out;
}

std::string u16(std::uint16_t v) { return {char(v >> 8), char(v & 0xff)}; }
std::string str(const std::string& s) { return u16(std::uint16_t(s.size())) + s; }
std::string packet(std::uint8_t first, const std::string& body) { return char(first) + remaining_length(body.size()) + body; }

} // namespace

std::string connect_packet(const std::string& client_id, const std::string& user, const std::string& password, std::uint16_t keepalive_s)
{
    // Protocol "MQTT" level 4 (3.1.1); flags: user name, password, clean session.
    return packet(0x10, str("MQTT") + char(4) + char(0xC2) + u16(keepalive_s) + str(client_id) + str(user) + str(password));
}

std::string subscribe_packet(std::uint16_t packet_id, const std::vector<std::string>& topics)
{
    std::string body = u16(packet_id);
    for (const std::string& topic : topics)
        body += str(topic) + char(1);
    return packet(0x82, body);
}

std::string publish_packet(const std::string& topic, const std::string& payload, std::uint16_t packet_id)
{
    return packet(packet_id == 0 ? 0x30 : 0x32, str(topic) + (packet_id == 0 ? std::string() : u16(packet_id)) + payload);
}

std::string puback_packet(std::uint16_t packet_id) { return packet(0x40, u16(packet_id)); }
std::string disconnect_packet() { return packet(0xE0, {}); }

std::optional<Packet> take_packet(std::string& buffer)
{
    if (buffer.size() < 2)
        return std::nullopt;
    std::size_t length = 0, i = 1;
    for (std::size_t shift = 0;; shift += 7, ++i) {
        if (i > 4)
            throw std::runtime_error("MQTT: malformed remaining length");
        if (i >= buffer.size())
            return std::nullopt;
        const auto byte = static_cast<unsigned char>(buffer[i]);
        length |= std::size_t(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0)
            break;
    }
    const std::size_t start = i + 1;
    if (buffer.size() < start + length)
        return std::nullopt;
    const auto first = static_cast<unsigned char>(buffer[0]);
    Packet     p{std::uint8_t(first >> 4), std::uint8_t(first & 0x0f), buffer.substr(start, length)};
    buffer.erase(0, start + length);
    return p;
}

Publish parse_publish(const Packet& p)
{
    auto read_u16 = [&p](std::size_t at) {
        if (at + 2 > p.body.size())
            throw std::runtime_error("MQTT: truncated PUBLISH");
        return std::uint16_t((static_cast<unsigned char>(p.body[at]) << 8) | static_cast<unsigned char>(p.body[at + 1]));
    };
    Publish           out;
    const std::size_t topic_len = read_u16(0);
    if (2 + topic_len > p.body.size())
        throw std::runtime_error("MQTT: truncated PUBLISH");
    out.topic       = p.body.substr(2, topic_len);
    std::size_t at  = 2 + topic_len;
    if (((p.flags >> 1) & 3) != 0) {
        out.packet_id = read_u16(at);
        at += 2;
    }
    out.payload = p.body.substr(at);
    return out;
}

} // namespace mqtt

namespace cc2 {

std::string make_client_id()
{
    std::random_device rd;
    const unsigned     n = std::uniform_int_distribution<unsigned>(0, 9999)(rd);
    std::string        digits = std::to_string(n);
    return "1_PC_" + std::string(4 - digits.size(), '0') + digits;
}

json register_message(const std::string& client_id) { return {{"client_id", client_id}, {"request_id", client_id + "_req"}}; }

std::string normalize_color(const std::string& color)
{
    std::string hex = color;
    if (hex.rfind("0x", 0) == 0 || hex.rfind("0X", 0) == 0)
        hex = hex.substr(2);
    else if (!hex.empty() && hex[0] == '#')
        hex = hex.substr(1);
    else
        return {};
    if (hex.size() == 8)
        hex.resize(6); // RRGGBBAA
    if (hex.size() != 6 || !std::all_of(hex.begin(), hex.end(), [](unsigned char c) { return std::isxdigit(c) != 0; }))
        return {};
    std::transform(hex.begin(), hex.end(), hex.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return "#" + hex;
}

namespace {

double color_distance(const std::string& a, const std::string& b)
{
    double sum = 0;
    for (int i = 0; i < 3; ++i) {
        const int d = std::stoi(a.substr(1 + 2 * i, 2), nullptr, 16) - std::stoi(b.substr(1 + 2 * i, 2), nullptr, 16);
        sum += double(d) * d;
    }
    return std::sqrt(sum);
}

bool same_type(const std::string& a, const std::string& b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

const char* status_name(int status) { return status == 2 ? "loaded" : status == 1 ? "preloaded" : status == 0 ? "empty" : "error"; }

} // namespace

std::vector<Tray> parse_trays(const json& result)
{
    std::vector<Tray> out;
    const json        list = result.value("canvas_info", json::object()).value("canvas_list", json::array());
    for (const json& unit : list) {
        const json connected = unit.value("connected", json(0));
        if (!(connected.is_boolean() ? connected.get<bool>() : connected.is_number() && connected.get<int>() != 0))
            continue;
        for (const json& t : unit.value("tray_list", json::array())) {
            Tray tray;
            tray.canvas_id = unit.value("canvas_id", 0);
            tray.tray_id   = t.value("tray_id", 0);
            tray.status    = t.value("status", 0);
            tray.type      = t.value("filament_type", "");
            tray.name      = t.value("filament_name", "");
            tray.color     = normalize_color(t.value("filament_color", ""));
            tray.usable    = (tray.status == 1 || tray.status == 2) && !tray.type.empty() && !tray.name.empty() && !tray.color.empty();
            out.push_back(tray);
        }
    }
    return out;
}

json trays_to_json(const std::vector<Tray>& trays)
{
    json out = json::array();
    for (const Tray& t : trays)
        out.push_back({{"canvas_id", t.canvas_id}, {"tray_id", t.tray_id}, {"status", status_name(t.status)}, {"filament_type", t.type},
                       {"filament_name", t.name}, {"color", t.color}, {"usable", t.usable}});
    return out;
}

std::vector<FilamentUse> parse_color_map(const json& result)
{
    std::vector<FilamentUse> out;
    for (const json& c : result.value("color_map", json::array()))
        out.push_back({c.value("t", 0), normalize_color(c.value("color", "")), c.value("name", "")});
    return out;
}

json auto_slot_map(const std::vector<FilamentUse>& uses, const std::vector<Tray>& trays)
{
    json               out = json::array();
    std::vector<bool>  taken(trays.size(), false);
    std::vector<int>   unmatched;
    for (const FilamentUse& use : uses) {
        int    best   = -1;
        double best_d = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < trays.size(); ++i) {
            if (!trays[i].usable || taken[i] || !same_type(trays[i].type, use.type) || use.color.empty())
                continue;
            const double d = color_distance(trays[i].color, use.color);
            if (d < best_d) {
                best   = int(i);
                best_d = d;
            }
        }
        if (best < 0 || best_d > 100) {
            unmatched.push_back(use.t + 1);
            continue;
        }
        taken[best] = true;
        out.push_back({{"t", use.t}, {"canvas_id", trays[best].canvas_id}, {"tray_id", trays[best].tray_id}});
    }
    if (!unmatched.empty())
        throw ToolError("PRECONDITION_FAILED",
                        "No loaded CANVAS tray matches the type and colour of every filament the print uses; pass slot_map "
                        "(see printer.slots)",
                        {{"unmatched_filaments", unmatched}, {"trays", trays_to_json(trays)}});
    return out;
}

json check_slot_map(const json& given, const std::vector<FilamentUse>& uses, const std::vector<Tray>& trays)
{
    std::map<int, json>           by_t;
    std::set<std::pair<int, int>> used_trays;
    for (const json& entry : given) {
        const int t = entry.at("filament").get<int>() - 1;
        if (std::none_of(uses.begin(), uses.end(), [t](const FilamentUse& u) { return u.t == t; }))
            throw ToolError("INVALID_ARGUMENT", "slot_map: filament " + std::to_string(t + 1) + " is not used by this print");
        if (by_t.count(t))
            throw ToolError("INVALID_ARGUMENT", "slot_map: filament " + std::to_string(t + 1) + " is mapped twice");
        const int  canvas = entry.at("canvas_id").get<int>(), tray = entry.at("tray_id").get<int>();
        const auto it     = std::find_if(trays.begin(), trays.end(), [&](const Tray& x) { return x.canvas_id == canvas && x.tray_id == tray; });
        if (it == trays.end() || !it->usable)
            throw ToolError("INVALID_ARGUMENT", "slot_map: CANVAS " + std::to_string(canvas) + " tray " + std::to_string(tray) + " is not loaded");
        if (!used_trays.insert({canvas, tray}).second)
            throw ToolError("INVALID_ARGUMENT", "slot_map: a tray serves one filament only");
        by_t[t] = {{"t", t}, {"canvas_id", canvas}, {"tray_id", tray}};
    }
    for (const FilamentUse& u : uses)
        if (!by_t.count(u.t))
            throw ToolError("INVALID_ARGUMENT", "slot_map: filament " + std::to_string(u.t + 1) + " has no tray");
    json out = json::array();
    for (auto& [t, e] : by_t)
        out.push_back(e);
    return out;
}

json start_params(const std::string& filename, const std::string& storage, bool smooth_plate, const json& slot_map)
{
    json config = {{"delay_video", false}, {"printer_check", true}, {"print_layout", smooth_plate ? "B" : "A"}};
    if (!slot_map.is_null()) {
        config["bedlevel_force"] = false;
        config["slot_map"]       = slot_map;
    }
    return {{"filename", filename}, {"storage_media", storage}, {"config", config}};
}

std::string error_text(int code)
{
    switch (code) {
    case 109: return "filament runout";
    case 1000: return "the access code was refused";
    case 1003: return "invalid parameter";
    case 1009: return "the printer is busy";
    case 1021: return "the file is not on the printer";
    case 1026: return "bed mesh data is missing";
    case 1036: return "a component needs a firmware upgrade";
    default: return code >= 9000 && code <= 9010 ? "upload error" : "printer error";
    }
}

namespace {

using Clock = std::chrono::steady_clock;
using Start = std::function<void(std::function<void(const boost::system::error_code&)>)>;

// Runs one asynchronous operation on `sock` until it completes or `deadline` passes.
template<class Socket> void run_until(boost::asio::io_context& io, Socket& sock, const Start& start, Clock::time_point deadline)
{
    boost::system::error_code ec   = boost::asio::error::would_block;
    bool                      done = false;
    start([&](const boost::system::error_code& e) {
        ec   = e;
        done = true;
    });
    io.restart();
    io.run_until(deadline);
    if (!done) {
        boost::system::error_code ignored;
        sock.close(ignored);
        io.restart();
        io.run();
        throw ToolError("TIMEOUT", "The printer did not answer in time");
    }
    if (ec)
        throw ToolError("PRECONDITION_FAILED", "Connection to the printer failed: " + ec.message());
}

// lan_status and token_status arrive as a number or a bool.
bool flag(const json& result, const char* key)
{
    const auto it = result.find(key);
    if (it == result.end())
        return false;
    return it->is_boolean() ? it->get<bool>() : it->is_number_integer() && it->get<int>() == 1;
}

} // namespace

std::optional<Discovery> parse_discovery(const std::string& reply)
{
    const json j = json::parse(reply, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("result") || !j["result"].is_object())
        return std::nullopt;
    const json& result = j["result"];
    const auto  sn     = result.find("sn");
    if (sn == result.end() || !sn->is_string())
        return std::nullopt;
    Discovery d;
    d.serial = sn->get<std::string>();
    // The serial goes into MQTT topics, so nothing but letters and digits.
    if (d.serial.empty() || d.serial.size() > 64 ||
        !std::all_of(d.serial.begin(), d.serial.end(), [](unsigned char c) { return std::isalnum(c) != 0; }))
        return std::nullopt;
    if (const auto model = result.find("machine_model"); model != result.end() && model->is_string())
        d.model = model->get<std::string>().substr(0, 128);
    d.lan_only          = flag(result, "lan_status");
    d.needs_access_code = flag(result, "token_status");
    return d;
}

Discovery discover(const std::string& host, std::chrono::milliseconds timeout, std::uint16_t port)
{
    boost::asio::io_context        io;
    boost::asio::ip::udp::socket   sock(io);
    boost::asio::ip::udp::resolver resolver(io);
    boost::system::error_code      ec;
    const auto                     endpoints = resolver.resolve(boost::asio::ip::udp::v4(), host, std::to_string(port), ec);
    if (ec || endpoints.empty())
        throw ToolError("PRECONDITION_FAILED", "Cannot resolve the printer's address: " + ec.message());
    // A connected socket only receives datagrams from the printer.
    sock.connect(*endpoints.begin(), ec);
    if (ec)
        throw ToolError("PRECONDITION_FAILED", "Connection to the printer failed: " + ec.message());
    const Clock::time_point deadline = Clock::now() + timeout;
    const std::string       request  = R"({"id":0,"method":7000})";
    run_until(io, sock, [&](auto done) { sock.async_send(boost::asio::buffer(request), [done](const boost::system::error_code& e, std::size_t) { done(e); }); },
              deadline);
    // Replies are a few hundred bytes; a longer datagram is cut off and fails to parse.
    char        reply[4096];
    std::size_t n = 0;
    run_until(io, sock, [&](auto done) {
        sock.async_receive(boost::asio::buffer(reply), [done, &n](const boost::system::error_code& e, std::size_t len) {
            n = len;
            done(e);
        });
    }, deadline);
    auto d = parse_discovery(std::string(reply, n));
    if (!d)
        throw ToolError("PRECONDITION_FAILED", "The printer's discovery reply holds no serial number");
    return *d;
}

struct Session::Impl
{
    boost::asio::io_context      io;
    boost::asio::ip::tcp::socket sock{io};
    std::chrono::milliseconds    timeout;
    std::string                  buffer, client_id, prefix;
    int                          next_id  = 1;
    std::uint16_t                next_pid = 1;

    void run(const Start& start, Clock::time_point deadline) { run_until(io, sock, start, deadline); }

    void send(const std::string& bytes)
    {
        run([&](auto done) { boost::asio::async_write(sock, boost::asio::buffer(bytes), [done](const boost::system::error_code& e, std::size_t) { done(e); }); },
            Clock::now() + timeout);
    }

    std::uint16_t pid() { return next_pid == 0 ? (next_pid = 2, 1) : next_pid++; }

    mqtt::Packet read(Clock::time_point deadline)
    {
        for (;;) {
            if (auto p = mqtt::take_packet(buffer))
                return *p;
            char        chunk[4096];
            std::size_t n = 0;
            run([&](auto done) {
                sock.async_read_some(boost::asio::buffer(chunk), [done, &n](const boost::system::error_code& e, std::size_t len) {
                    n = len;
                    done(e);
                });
            }, deadline);
            buffer.append(chunk, n);
        }
    }

    // The JSON of the next message on `topic` that `match` accepts.
    json wait(const std::string& topic, const std::function<bool(const json&)>& match)
    {
        const Clock::time_point deadline = Clock::now() + timeout;
        for (;;) {
            const mqtt::Packet p = read(deadline);
            if (p.type != 3)
                continue;
            const mqtt::Publish msg = mqtt::parse_publish(p);
            if (msg.packet_id != 0)
                send(mqtt::puback_packet(msg.packet_id));
            if (msg.topic != topic)
                continue;
            const json j = json::parse(msg.payload, nullptr, false);
            if (!j.is_discarded() && match(j))
                return j;
        }
    }
};

Session::Session(const std::string& host, const std::string& serial, const std::string& access_code, std::chrono::milliseconds timeout,
                 std::uint16_t port)
    : m(std::make_unique<Impl>())
{
    if (serial.empty())
        throw ToolError("PRECONDITION_FAILED", "The printer's serial number is unknown; run printer.test first");
    m->timeout   = timeout;
    m->client_id = make_client_id();
    m->prefix    = "elegoo/" + serial + "/";
    boost::asio::ip::tcp::resolver resolver(m->io);
    boost::system::error_code      ec;
    const auto                     endpoints = resolver.resolve(host, std::to_string(port), ec);
    if (ec)
        throw ToolError("PRECONDITION_FAILED", "Cannot resolve the printer's address: " + ec.message());
    m->run([&](auto done) {
        boost::asio::async_connect(m->sock, endpoints, [done](const boost::system::error_code& e, const auto&) { done(e); });
    }, Clock::now() + timeout);

    m->send(mqtt::connect_packet(m->client_id, "elegoo", access_code, 60));
    const mqtt::Packet ack = m->read(Clock::now() + timeout);
    if (ack.type != 2 || ack.body.size() < 2)
        throw ToolError("PRECONDITION_FAILED", "The printer did not accept the MQTT connection");
    if (const int rc = static_cast<unsigned char>(ack.body[1]); rc == 4 || rc == 5)
        throw ToolError("PRECONDITION_FAILED", "The printer refused the access code");
    else if (rc != 0)
        throw ToolError("PRECONDITION_FAILED", "The printer refused the MQTT connection (code " + std::to_string(rc) + ")");

    const std::string request_id = m->client_id + "_req";
    m->send(mqtt::subscribe_packet(m->pid(), {m->prefix + m->client_id + "/api_response", m->prefix + request_id + "/register_response"}));
    for (const Clock::time_point deadline = Clock::now() + timeout;;) {
        const mqtt::Packet p = m->read(deadline);
        if (p.type == 9) {
            if (p.body.find('\x80', 2) != std::string::npos)
                throw ToolError("PRECONDITION_FAILED", "The printer refused the subscription");
            break;
        }
    }
    m->send(mqtt::publish_packet(m->prefix + "api_register", register_message(m->client_id).dump(), m->pid()));
    const json reply = m->wait(m->prefix + request_id + "/register_response", [](const json&) { return true; });
    const std::string error = reply.contains("error") && reply["error"].is_string() ? reply["error"].get<std::string>() : std::string();
    if (error == "too many clients")
        throw ToolError("BUSY", "The printer serves too many clients; close the printer's panel or app and retry");
    if (error != "ok" && error != "already registered")
        throw ToolError("PRECONDITION_FAILED", "The printer refused the registration: " + error);
}

Session::~Session()
{
    boost::system::error_code ec;
    if (m->sock.is_open()) {
        boost::asio::write(m->sock, boost::asio::buffer(mqtt::disconnect_packet()), ec);
        m->sock.close(ec);
    }
}

json Session::call(int method, const json& params)
{
    const int id = m->next_id++;
    m->send(mqtt::publish_packet(m->prefix + m->client_id + "/api_request", json{{"id", id}, {"method", method}, {"params", params}}.dump(), m->pid()));
    const json reply = m->wait(m->prefix + m->client_id + "/api_response", [id](const json& j) { return j.value("id", -1) == id; });
    return reply.value("result", json::object());
}

} // namespace cc2

} // namespace Slic3r::AISlicer
