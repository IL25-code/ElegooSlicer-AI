// SPDX-License-Identifier: AGPL-3.0-only
#include <catch2/catch_test_macros.hpp>

#include "Cc2Lan.hpp"
#include "Registry.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace Slic3r::AISlicer;
using namespace Slic3r::AISlicer::cc2;

namespace {

std::string error_code(const std::function<void()>& fn)
{
    try {
        fn();
    } catch (const ToolError& e) {
        return e.code();
    }
    return "none";
}

json canvas(json trays) { return {{"error_code", 0}, {"canvas_info", {{"canvas_list", {{{"canvas_id", 0}, {"connected", 1}, {"tray_list", trays}}}}}}}; }

json tray(int id, int status, const std::string& type, const std::string& color)
{
    return {{"tray_id", id}, {"status", status}, {"filament_type", type}, {"filament_name", type + " Basic"}, {"filament_color", color}};
}

} // namespace

TEST_CASE("MQTT packets are encoded as MQTT 3.1.1 frames", "[AISlicer][Cc2Lan]")
{
    const std::string connect = mqtt::connect_packet("1_PC_0001", "elegoo", "123456", 60);
    CHECK(connect == std::string("\x10\x25\x00\x04MQTT\x04\xc2\x00\x3c\x00\x09"
                                 "1_PC_0001\x00\x06"
                                 "elegoo\x00\x06"
                                 "123456",
                                 39));
    CHECK(mqtt::subscribe_packet(1, {"a/b"}) == std::string("\x82\x08\x00\x01\x00\x03"
                                                            "a/b\x01",
                                                            10));
    CHECK(mqtt::publish_packet("t", "{}", 0) == std::string("\x30\x05\x00\x01t{}", 7));
    CHECK(mqtt::publish_packet("t", "{}", 7) == std::string("\x32\x07\x00\x01t\x00\x07{}", 9));
    CHECK(mqtt::puback_packet(258) == std::string("\x40\x02\x01\x02", 4));
    CHECK(mqtt::disconnect_packet() == std::string("\xe0\x00", 2));
}

TEST_CASE("take_packet splits a stream into packets and waits for incomplete ones", "[AISlicer][Cc2Lan]")
{
    const std::string big = mqtt::publish_packet("topic", std::string(300, 'x'), 5); // two length bytes
    std::string       stream = mqtt::puback_packet(9) + big;
    stream += big.substr(0, 10);
    const auto first = mqtt::take_packet(stream);
    REQUIRE(first);
    CHECK(first->type == 4);
    const auto second = mqtt::take_packet(stream);
    REQUIRE(second);
    CHECK(second->type == 3);
    const mqtt::Publish pub = mqtt::parse_publish(*second);
    CHECK(pub.topic == "topic");
    CHECK(pub.packet_id == 5);
    CHECK(pub.payload == std::string(300, 'x'));
    CHECK_FALSE(mqtt::take_packet(stream));
    CHECK(stream.size() == 10);
    std::string bad("\x30\xff\xff\xff\xff\x01", 6);
    CHECK_THROWS(mqtt::take_packet(bad));
    // A declared length above max_packet is refused before any of it arrives.
    std::string huge("\x30\xff\xff\xff\x7f", 5);
    CHECK_THROWS(mqtt::take_packet(huge));
}

TEST_CASE("Printer JSON is read defensively and printer text is bounded", "[AISlicer][Cc2Lan]")
{
    CHECK(json_int(json{{"id", 4}}, "id", -1) == 4);
    CHECK(json_int(json{{"id", "4"}}, "id", -1) == -1);
    CHECK(json_int(json{{"id", 1e12}}, "id", -1) == -1);
    CHECK(json_int(json{{"id", 99999999999LL}}, "id", -1) == -1);
    CHECK(json_int(json(3), "id", -1) == -1);
    CHECK(json_int(json::array(), "id", -1) == -1);
    CHECK(json_text(json{{"e", 5}}, "e").empty());
    const std::string long_text = std::string(199, 'a') + "\xC3\xA9" + std::string(50, 'b'); // a 2-byte character across byte 200
    CHECK(printer_text(long_text) == std::string(199, 'a') + "...");
    CHECK(printer_text("short") == "short");
    CHECK(parse_trays(json(3)).empty());
    CHECK(parse_trays(json{{"canvas_info", {{"canvas_list", {{{"connected", 1}, {"tray_list", {{{"tray_id", "x"}, {"status", "2"}}, 7}}}}}}}}).size() == 1);
    CHECK(parse_color_map(json{{"color_map", {5, {{"t", "1"}}}}}).size() == 1);
    CHECK(valid_serial("F01ABC123U8L0"));
    CHECK_FALSE(valid_serial("SN+1"));
    CHECK_FALSE(valid_serial("SN#"));
    CHECK(ip_literal("192.168.1.2") == "192.168.1.2");
    CHECK(ip_literal("fe80::1") == "fe80::1");
    CHECK(error_code([] { ip_literal("printer.local"); }) == "PRECONDITION_FAILED");
    CHECK(is_loopback("127.0.0.1"));
    CHECK(is_loopback("127.8.9.10"));
    CHECK(is_loopback("::1"));
    CHECK(is_loopback("::ffff:127.0.0.1"));
    CHECK(is_loopback("LocalHost"));
    CHECK_FALSE(is_loopback("192.168.1.2"));
    CHECK_FALSE(is_loopback("::ffff:192.168.1.2"));
    CHECK_FALSE(is_loopback("printer.local"));
    CHECK_FALSE(is_loopback(""));
}

TEST_CASE("CC2 messages carry the fields the printer expects", "[AISlicer][Cc2Lan]")
{
    const std::string cid = make_client_id();
    CHECK(cid.size() == 9);
    CHECK(cid.rfind("1_PC_", 0) == 0);
    CHECK(register_message(cid) == json{{"client_id", cid}, {"request_id", cid + "_req"}});
    const json single = start_params("cube.gcode", "local", false, json());
    CHECK(single == json{{"filename", "cube.gcode"}, {"storage_media", "local"},
                         {"config", {{"delay_video", false}, {"printer_check", true}, {"print_layout", "A"}}}});
    const json map    = json::array({{{"t", 0}, {"canvas_id", 0}, {"tray_id", 2}}});
    const json mapped = start_params("cube.gcode", "local", true, map);
    CHECK(mapped["config"]["print_layout"] == "B");
    CHECK(mapped["config"]["slot_map"] == map);
    CHECK(mapped["config"]["bedlevel_force"] == false);
    CHECK(error_text(1021) == "the file is not on the printer");
}

TEST_CASE("normalize_color accepts the colour forms printers and projects use", "[AISlicer][Cc2Lan]")
{
    CHECK(normalize_color("#ff0000") == "#FF0000");
    CHECK(normalize_color("0x00Ff00") == "#00FF00");
    CHECK(normalize_color("#112233FF") == "#112233");
    CHECK(normalize_color("red").empty());
    CHECK(normalize_color("#12345").empty());
}

TEST_CASE("parse_trays reads connected CANVAS trays and which are usable", "[AISlicer][Cc2Lan]")
{
    json result = canvas({tray(0, 2, "PLA", "#FF0000"), tray(1, 0, "", ""), tray(2, 1, "PETG", "0x0000ff")});
    result["canvas_info"]["canvas_list"].push_back({{"canvas_id", 1}, {"connected", false}, {"tray_list", {tray(0, 2, "PLA", "#FFFFFF")}}});
    const auto trays = parse_trays(result);
    REQUIRE(trays.size() == 3);
    CHECK(trays[0].usable);
    CHECK_FALSE(trays[1].usable);
    CHECK(trays[2].usable);
    CHECK(trays[2].color == "#0000FF");
    CHECK(trays_to_json(trays)[1]["status"] == "empty");
    CHECK(parse_trays(json{{"error_code", 0}}).empty());
}

TEST_CASE("auto_slot_map picks a tray of the same type and the nearest colour, once each", "[AISlicer][Cc2Lan]")
{
    const auto trays = parse_trays(canvas({tray(0, 2, "PLA", "#FF0000"), tray(1, 2, "PLA", "#EE1111"), tray(2, 2, "PETG", "#00FF00"),
                                           tray(3, 2, "PLA", "#FFFFFF")}));
    const json map   = auto_slot_map({{0, "#EE1111", "PLA"}, {1, "#00EE00", "PETG"}, {2, "#FF0505", "pla"}}, trays);
    CHECK(map == json::array({{{"t", 0}, {"canvas_id", 0}, {"tray_id", 1}},
                              {{"t", 1}, {"canvas_id", 0}, {"tray_id", 2}},
                              {{"t", 2}, {"canvas_id", 0}, {"tray_id", 0}}}));
    // Black PLA is too far from every PLA tray; ABS has no tray.
    CHECK(error_code([&] { auto_slot_map({{0, "#000000", "PLA"}}, trays); }) == "PRECONDITION_FAILED");
    CHECK(error_code([&] { auto_slot_map({{0, "#FF0000", "ABS"}}, trays); }) == "PRECONDITION_FAILED");
}

TEST_CASE("check_slot_map accepts a complete map of loaded trays only", "[AISlicer][Cc2Lan]")
{
    const auto                     trays = parse_trays(canvas({tray(0, 2, "PLA", "#FF0000"), tray(1, 0, "", ""), tray(2, 2, "PLA", "#FFFFFF")}));
    const std::vector<FilamentUse> uses  = {{0, "#FF0000", "PLA"}, {2, "#FFFFFF", "PLA"}};
    const json ok = check_slot_map(json::array({{{"filament", 3}, {"canvas_id", 0}, {"tray_id", 0}}, {{"filament", 1}, {"canvas_id", 0}, {"tray_id", 2}}}), uses, trays);
    CHECK(ok == json::array({{{"t", 0}, {"canvas_id", 0}, {"tray_id", 2}}, {{"t", 2}, {"canvas_id", 0}, {"tray_id", 0}}}));
    CHECK(error_code([&] { check_slot_map(json::array({{{"filament", 1}, {"canvas_id", 0}, {"tray_id", 0}}}), uses, trays); }) == "INVALID_ARGUMENT");
    CHECK(error_code([&] {
        check_slot_map(json::array({{{"filament", 1}, {"canvas_id", 0}, {"tray_id", 1}}, {{"filament", 3}, {"canvas_id", 0}, {"tray_id", 0}}}), uses, trays);
    }) == "INVALID_ARGUMENT");
    CHECK(error_code([&] {
        check_slot_map(json::array({{{"filament", 1}, {"canvas_id", 0}, {"tray_id", 0}}, {{"filament", 3}, {"canvas_id", 0}, {"tray_id", 0}}}), uses, trays);
    }) == "INVALID_ARGUMENT");
    CHECK(error_code([&] { check_slot_map(json::array({{{"filament", 2}, {"canvas_id", 0}, {"tray_id", 0}}}), uses, trays); }) == "INVALID_ARGUMENT");
}

TEST_CASE("parse_color_map reads the filaments a file on the printer uses", "[AISlicer][Cc2Lan]")
{
    const auto uses = parse_color_map({{"color_map", {{{"t", 1}, {"color", "#00ff00"}, {"name", "PETG"}}}}});
    REQUIRE(uses.size() == 1);
    CHECK(uses[0].t == 1);
    CHECK(uses[0].color == "#00FF00");
    CHECK(uses[0].type == "PETG");
}

namespace {

// A broker that plays the printer for one client: CONNACK with `connack_rc`, SUBACK, a registration
// reply, and to each request a reply with the request's id. Records what it received.
struct FakePrinter
{
    boost::asio::io_context        io;
    boost::asio::ip::tcp::acceptor acceptor{io, {boost::asio::ip::make_address("127.0.0.1"), 0}};
    std::vector<std::string>       received; // "CONNECT", "SUBSCRIBE", and publish topics + payloads
    std::string                    user, password;
    int                            connack_rc = 0;
    std::string                    register_error = "ok";
    // When set, the bytes sent for a request instead of the normal reply (client id, request).
    std::function<std::string(const std::string&, const json&)> reply;
    std::thread                                                 thread;

    std::uint16_t port() const { return acceptor.local_endpoint().port(); }

    void start()
    {
        thread = std::thread([this] {
            boost::system::error_code    ec;
            boost::asio::ip::tcp::socket s(io);
            acceptor.accept(s, ec);
            std::string buffer, cid;
            char        chunk[4096];
            auto        send = [&](const std::string& bytes) { boost::asio::write(s, boost::asio::buffer(bytes), ec); };
            while (!ec) {
                std::optional<mqtt::Packet> p;
                while (!(p = mqtt::take_packet(buffer))) {
                    const std::size_t n = s.read_some(boost::asio::buffer(chunk), ec);
                    if (ec)
                        return;
                    buffer.append(chunk, n);
                }
                if (p->type == 1) {
                    received.push_back("CONNECT");
                    // client id, user, password follow the 10-byte variable header
                    std::size_t at   = 10;
                    auto        read = [&] {
                        const std::size_t len = (static_cast<unsigned char>(p->body[at]) << 8) | static_cast<unsigned char>(p->body[at + 1]);
                        std::string       v   = p->body.substr(at + 2, len);
                        at += 2 + len;
                        return v;
                    };
                    cid      = read();
                    user     = read();
                    password = read();
                    send(std::string("\x20\x02\x00", 3) + char(connack_rc));
                } else if (p->type == 8) {
                    received.push_back("SUBSCRIBE");
                    send(std::string("\x90\x04", 2) + p->body.substr(0, 2) + std::string("\x01\x01", 2));
                } else if (p->type == 3) {
                    const mqtt::Publish pub = mqtt::parse_publish(*p);
                    received.push_back(pub.topic + " " + pub.payload);
                    const json j = json::parse(pub.payload);
                    if (pub.topic.find("api_register") != std::string::npos)
                        send(mqtt::publish_packet("elegoo/SN1/" + j["request_id"].get<std::string>() + "/register_response",
                                                  json{{"client_id", cid}, {"error", register_error}}.dump(), 1));
                    else if (reply)
                        send(reply(cid, j));
                    else {
                        // An unrelated reply first, then the one the client waits for.
                        send(mqtt::publish_packet("elegoo/SN1/" + cid + "/api_response", json{{"id", 999}, {"result", {{"error_code", 0}}}}.dump(), 0));
                        send(mqtt::publish_packet("elegoo/SN1/" + cid + "/api_response",
                                                  json{{"id", j["id"]}, {"method", j["method"]}, {"result", {{"error_code", 0}, {"echo", j["params"]}}}}.dump(), 2));
                    }
                } else if (p->type == 14) {
                    received.push_back("DISCONNECT");
                    return;
                }
            }
        });
    }
    ~FakePrinter()
    {
        if (thread.joinable())
            thread.join();
    }
};

} // namespace

TEST_CASE("A CC2 session connects, registers and matches replies by id", "[AISlicer][Cc2Lan]")
{
    FakePrinter printer;
    printer.start();
    json result;
    {
        Session session("127.0.0.1", "SN1", "AC-1234", std::chrono::seconds(5), printer.port());
        result = session.call(1020, {{"filename", "cube.gcode"}});
    }
    printer.thread.join();
    CHECK(result["echo"]["filename"] == "cube.gcode");
    CHECK(printer.user == "elegoo");
    CHECK(printer.password == "AC-1234");
    REQUIRE(printer.received.size() == 5);
    CHECK(printer.received[0] == "CONNECT");
    CHECK(printer.received[1] == "SUBSCRIBE");
    CHECK(printer.received[2].rfind("elegoo/SN1/api_register ", 0) == 0);
    CHECK(printer.received[3].find("/api_request {\"id\":1,\"method\":1020") != std::string::npos);
    CHECK(printer.received[4] == "DISCONNECT");
}

TEST_CASE("A CC2 session reports a refused access code and a full printer", "[AISlicer][Cc2Lan]")
{
    {
        FakePrinter printer;
        printer.connack_rc = 5;
        printer.start();
        CHECK(error_code([&] { Session("127.0.0.1", "SN1", "bad", std::chrono::seconds(5), printer.port()); }) ==
              "PRECONDITION_FAILED");
    }
    {
        FakePrinter printer;
        printer.register_error = "too many clients";
        printer.start();
        CHECK(error_code([&] { Session("127.0.0.1", "SN1", "AC", std::chrono::seconds(5), printer.port()); }) == "BUSY");
    }
}

TEST_CASE("A CC2 session turns hostile replies into errors, never a crash", "[AISlicer][Cc2Lan]")
{
    // Each reply to the request, and the error the call ends with. Replies the session skips (not an
    // object, a wrong id) end at the timeout; replies it cannot use end at once.
    const auto publish = [](const std::string& payload) {
        return [payload](const std::string& cid, const json&) { return mqtt::publish_packet("elegoo/SN1/" + cid + "/api_response", payload, 0); };
    };
    const std::vector<std::pair<std::function<std::string(const std::string&, const json&)>, std::string>> cases = {
        {publish("3"), "TIMEOUT"},
        {publish("[]"), "TIMEOUT"},
        {publish(R"({"id":"1","result":{}})"), "TIMEOUT"},
        {publish(R"({"id":1,"result":"x"})"), "PRECONDITION_FAILED"},
        {publish(R"({"id":1})"), "PRECONDITION_FAILED"},
        {[](const std::string&, const json&) { return std::string("\x30\xff\xff\xff\xff\x01", 6); }, "PRECONDITION_FAILED"},
        {[](const std::string&, const json&) { return std::string("\x30\xff\xff\xff\x7f", 5); }, "PRECONDITION_FAILED"},
        {[](const std::string&, const json&) { return std::string("\x30\x01\x00", 3); }, "PRECONDITION_FAILED"}, // truncated PUBLISH
    };
    for (std::size_t i = 0; i < cases.size(); ++i) {
        DYNAMIC_SECTION("hostile reply " << i)
        {
            FakePrinter printer;
            printer.reply = cases[i].first;
            printer.start();
            const std::string code = error_code([&] {
                Session session("127.0.0.1", "SN1", "AC", std::chrono::milliseconds(800), printer.port());
                session.call(2005);
            });
            CHECK(code == cases[i].second);
        }
    }
}

TEST_CASE("A long registration refusal is cut to a bounded message", "[AISlicer][Cc2Lan]")
{
    FakePrinter printer;
    printer.register_error = std::string(5000, 'x');
    printer.start();
    std::string message;
    try {
        Session("127.0.0.1", "SN1", "AC", std::chrono::seconds(5), printer.port());
    } catch (const ToolError& e) {
        message = e.what();
    }
    CHECK(message.find("refused the registration") != std::string::npos);
    CHECK(message.size() < 300);
}

TEST_CASE("parse_discovery reads the serial number and network mode, and refuses anything else", "[AISlicer][Cc2Lan]")
{
    const auto d = parse_discovery(R"({"id":0,"result":{"host_name":"CC2","lan_status":0,"machine_model":"Centauri Carbon 2","sn":"F01ABC123U8L0","token_status":1}})");
    REQUIRE(d.has_value());
    CHECK(d->serial == "F01ABC123U8L0");
    CHECK(d->model == "Centauri Carbon 2");
    CHECK_FALSE(d->lan_only);
    CHECK(d->needs_access_code);
    // The flags arrive as numbers or bools.
    const auto lan = parse_discovery(R"({"result":{"sn":"A1","lan_status":true,"token_status":false}})");
    REQUIRE(lan.has_value());
    CHECK(lan->lan_only);
    CHECK_FALSE(lan->needs_access_code);
    // The serial goes into MQTT topics: letters and digits only, 1 to 64 of them.
    CHECK_FALSE(parse_discovery(R"({"result":{"sn":"A1/#"}})").has_value());
    CHECK_FALSE(parse_discovery(R"({"result":{"sn":""}})").has_value());
    CHECK_FALSE(parse_discovery(R"({"result":{"sn":")" + std::string(65, 'A') + R"("}})").has_value());
    CHECK_FALSE(parse_discovery(R"({"result":{"sn":5}})").has_value());
    CHECK_FALSE(parse_discovery(R"({"result":"x"})").has_value());
    CHECK_FALSE(parse_discovery(R"({"id":0,"method":7000})").has_value());
    CHECK_FALSE(parse_discovery("not json").has_value());
}

TEST_CASE("discover asks a printer over UDP and times out when it stays silent", "[AISlicer][Cc2Lan]")
{
    boost::asio::io_context      io;
    boost::asio::ip::udp::socket printer{io, {boost::asio::ip::make_address("127.0.0.1"), 0}};
    const std::uint16_t          port = printer.local_endpoint().port();
    std::string                  request;
    std::thread                  thread([&] {
        char                           buf[512];
        boost::asio::ip::udp::endpoint from;
        boost::system::error_code      ec;
        const std::size_t              n = printer.receive_from(boost::asio::buffer(buf), from, 0, ec);
        request.assign(buf, n);
        const std::string reply = R"({"id":0,"result":{"sn":"SN0042","lan_status":0,"token_status":1}})";
        printer.send_to(boost::asio::buffer(reply), from, 0, ec);
    });
    const Discovery d = discover("127.0.0.1", std::chrono::seconds(5), port);
    thread.join();
    CHECK(json::parse(request) == json{{"id", 0}, {"method", 7000}});
    CHECK(d.serial == "SN0042");
    CHECK_FALSE(d.lan_only);
    // The same socket, now never answering.
    CHECK(error_code([&] { discover("127.0.0.1", std::chrono::milliseconds(300), port); }) == "TIMEOUT");
}
