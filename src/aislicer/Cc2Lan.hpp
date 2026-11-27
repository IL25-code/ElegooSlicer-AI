// SPDX-License-Identifier: AGPL-3.0-only
// Starting a print on an Elegoo Centauri Carbon 2 over the local network (DECISIONS.md #22).
//
// The CC2 takes commands over MQTT 3.1.1 on TCP port 1883: user "elegoo", the printer's access code
// as password. A client registers on elegoo/<sn>/api_register, then publishes JSON requests
// {id, method, params} on elegoo/<sn>/<client id>/api_request and reads replies with the same id on
// .../api_response. Method 2005 reads the CANVAS trays, 1046 a file's details (its color_map), 1020
// starts a print with a slot_map from G-code tool to tray. The protocol was read from the panel
// upstream bundles (resources/web/elegoolink/lan_service_web/) and Elegoo's elegoo-link SDK
// (Apache-2.0, src/lan/adapters/elegoo_fdm_cc2/); no code is copied from either.
#pragma once

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::AISlicer {

using json = nlohmann::json;

namespace mqtt {

// Packets a client sends. A publish with packet_id 0 is QoS 0, otherwise QoS 1.
std::string connect_packet(const std::string& client_id, const std::string& user, const std::string& password, std::uint16_t keepalive_s);
std::string subscribe_packet(std::uint16_t packet_id, const std::vector<std::string>& topics); // QoS 1 each
std::string publish_packet(const std::string& topic, const std::string& payload, std::uint16_t packet_id);
std::string puback_packet(std::uint16_t packet_id);
std::string disconnect_packet();

struct Packet
{
    std::uint8_t type  = 0; // high nibble of the first byte: 2 CONNACK, 3 PUBLISH, 4 PUBACK, 9 SUBACK, 13 PINGRESP
    std::uint8_t flags = 0;
    std::string  body;
};
// The largest packet a client accepts; printer replies are a few kilobytes.
constexpr std::size_t max_packet = 1 << 20;
// Takes one whole packet off the front of `buffer`; nullopt while it is still incomplete. Throws
// std::runtime_error for a malformed length or one above max_packet.
std::optional<Packet> take_packet(std::string& buffer);

struct Publish
{
    std::string   topic, payload;
    std::uint16_t packet_id = 0; // 0 for QoS 0
};
Publish parse_publish(const Packet& packet);

} // namespace mqtt

namespace cc2 {

// Printer JSON, read defensively: a missing or mistyped field, or a value that is not an object,
// gives the fallback. Strings are cut to printer_text's bound.
int         json_int(const json& object, const char* key, int fallback);
std::string json_text(const json& object, const char* key);
// Text that came from the printer, cut to at most 200 bytes at a UTF-8 boundary ("..." added).
std::string printer_text(std::string text);
// A serial number fit for MQTT topics: 1 to 64 letters and digits (no '+', '#' or '/').
bool valid_serial(const std::string& serial);
// The printer's address as an IP address. Host names are refused rather than resolved, since a
// lookup cannot be bounded by the step's timeout. Throws ToolError PRECONDITION_FAILED.
std::string ip_literal(const std::string& host);
// True for "localhost" and loopback addresses (127.0.0.0/8, ::1, ::ffff:127.x.x.x). A CC2 at such an
// address is the Elegoo CC2 Cloud plugin's bridge, which starts every file it is sent.
bool is_loopback(const std::string& host);

// "1_PC_" and four random digits, as the SDK names its clients.
std::string make_client_id();
json        register_message(const std::string& client_id);

struct Tray
{
    int         canvas_id = 0, tray_id = 0, status = 0; // status 0 empty, 1 preloaded, 2 loaded
    std::string type, name, color;                     // color as "#RRGGBB"
    bool        usable = false;                         // connected unit, loaded or preloaded, type, name and colour known
};
// The trays of a 2005 (canvas status) result; empty when no CANVAS is connected.
std::vector<Tray> parse_trays(const json& result);
json              trays_to_json(const std::vector<Tray>& trays);

// A filament the print uses: G-code tool `t` (0-based project filament), its colour and type.
struct FilamentUse
{
    int         t = 0;
    std::string color, type;
};
// The uses in a 1046 (file detail) result's color_map, whose `name` is the filament type.
std::vector<FilamentUse> parse_color_map(const json& result);

// "#RRGGBB" in upper case from "#rrggbb", "0xRRGGBB" or "#RRGGBBAA"; empty when it is none of these.
std::string normalize_color(const std::string& color);

// [{t, canvas_id, tray_id}] giving every use a usable tray of its type, each tray at most once:
// the same colour first, then the nearest colour within a distance of 100 (RGB, 0..441). Throws
// ToolError PRECONDITION_FAILED naming the uses no tray matches.
json auto_slot_map(const std::vector<FilamentUse>& uses, const std::vector<Tray>& trays);
// Checks a slot map the agent gave ([{filament (1-based), canvas_id, tray_id}]) and returns it as
// [{t, canvas_id, tray_id}]: every use mapped once, to a usable tray, no tray twice. Throws
// INVALID_ARGUMENT.
json check_slot_map(const json& given, const std::vector<FilamentUse>& uses, const std::vector<Tray>& trays);

// The 1020 params. `slot_map` null leaves the mapping out (no CANVAS connected), as the panel does.
json start_params(const std::string& filename, const std::string& storage, bool smooth_plate, const json& slot_map);

// The meaning of a CC2 error_code, for messages.
std::string error_text(int code);

// What a CC2 answers to discovery: {"id":0,"method":7000} on UDP port 52700, as the SDK scans. It
// answers in cloud mode too, when its HTTP service (port 80) is off.
struct Discovery
{
    std::string serial, model;
    bool        lan_only          = false; // lan_status 1; 0 is the default cloud mode
    bool        needs_access_code = false; // token_status 1
};
// A discovery reply; nullopt unless it is JSON with a serial number of 1 to 64 letters and digits.
std::optional<Discovery> parse_discovery(const std::string& reply);
// Asks `host` over UDP. Throws ToolError: PRECONDITION_FAILED (unreachable, no valid reply), TIMEOUT.
Discovery discover(const std::string& host, std::chrono::milliseconds timeout = std::chrono::seconds(3), std::uint16_t port = 52700);

// One short connection to a printer: connect, register, then calls. Not thread safe. Throws
// ToolError: PRECONDITION_FAILED (unreachable, refused access code), BUSY (the printer serves too
// many clients), TIMEOUT.
class Session
{
public:
    Session(const std::string& host, const std::string& serial, const std::string& access_code,
            std::chrono::milliseconds timeout = std::chrono::seconds(10), std::uint16_t port = 1883);
    ~Session();
    Session(const Session&)            = delete;
    Session& operator=(const Session&) = delete;

    // The reply's `result` to {id, method, params}. A nonzero error_code is left to the caller.
    json call(int method, const json& params = json::object());

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace cc2

} // namespace Slic3r::AISlicer
