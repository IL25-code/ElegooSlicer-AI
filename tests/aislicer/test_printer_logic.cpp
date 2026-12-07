// SPDX-License-Identifier: AGPL-3.0-only
#include <catch2/catch_test_macros.hpp>

#include "PrinterLogic.hpp"
#include "Registry.hpp"

#include <libslic3r/Utils.hpp>

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <string>
#include <thread>

using namespace Slic3r;
using namespace Slic3r::AISlicer;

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

} // namespace

TEST_CASE("redact_url removes credentials and query values", "[AISlicer][PrinterLogic]")
{
    CHECK(redact_url("http://user:pa55word@10.0.0.5:7125/api?apikey=abcd1234&x") == "http://***@10.0.0.5:7125/api?apikey=***&x");
    CHECK(redact_url("192.168.1.2") == "192.168.1.2");
    CHECK(redact_url("https://printer.local/") == "https://printer.local/");
    CHECK(redact_url("host/system/info?X-Token=s3cr3t#top") == "host/system/info?X-Token=***#top");
    // An @ in the path is not user info.
    CHECK(redact_url("http://host/files/a@b.gcode") == "http://host/files/a@b.gcode");
}

TEST_CASE("url_host takes the host out of a print_host value", "[AISlicer][PrinterLogic]")
{
    CHECK(url_host("192.168.1.2") == "192.168.1.2");
    CHECK(url_host("http://user:pw@printer.local:80/path?x=1") == "printer.local");
    CHECK(url_host("http://[fe80::1]:7125") == "fe80::1");
}

TEST_CASE("scrub replaces every known secret in text and JSON", "[AISlicer][PrinterLogic]")
{
    add_secret("K3y-unit-test-0001");
    add_url_secrets("http://unituser:Unit-Pass-77@host:80/?token=Unit-Query-55");
    add_secret("abc"); // too short to scrub
    CHECK(scrub(std::string("key K3y-unit-test-0001 twice K3y-unit-test-0001")) == "key *** twice ***");
    CHECK(scrub(std::string("unituser Unit-Pass-77 Unit-Query-55")) == "*** *** ***");
    CHECK(scrub(std::string("abc stays")) == "abc stays");
    const json scrubbed = scrub(json{{"a", {"x K3y-unit-test-0001", 3}}, {"b", {{"c", "Unit-Pass-77"}}}});
    CHECK(scrubbed == json{{"a", {"x ***", 3}}, {"b", {{"c", "***"}}}});
}

TEST_CASE("The log scrubber writes log lines without secrets", "[AISlicer][PrinterLogic]")
{
    const boost::filesystem::path dir = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("aislicer-log-%%%%-%%%%");
    boost::filesystem::create_directories(dir);
    const std::string old_data_dir = Slic3r::data_dir();
    Slic3r::set_data_dir(dir.string());
    Slic3r::set_log_path_and_level("scrub_test", 3);
    add_secret("Log-Secret-9137");
    install_log_scrubber();
    BOOST_LOG_TRIVIAL(info) << "upload to http://host/?X-Token=Log-Secret-9137 done";
    Slic3r::flush_logs();

    std::string text;
    for (const auto& entry : boost::filesystem::directory_iterator(dir / "log")) {
        std::ifstream in(entry.path().string(), std::ios::binary);
        text.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    CHECK(text.find("upload to http://host/?X-Token=*** done") != std::string::npos);
    CHECK(text.find("Log-Secret-9137") == std::string::npos);
    CHECK(text.find("[info]") != std::string::npos);
    Slic3r::set_data_dir(old_data_dir);
}

TEST_CASE("remote_filename accepts plain names and adds the extension", "[AISlicer][PrinterLogic]")
{
    CHECK(remote_filename("cube", ".gcode") == "cube.gcode");
    CHECK(remote_filename("Cube.GCODE", ".gcode") == "Cube.GCODE");
    CHECK(remote_filename("plate_1", ".gcode.3mf") == "plate_1.gcode.3mf");
    CHECK(error_code([] { remote_filename("../etc/passwd", ".gcode"); }) == "INVALID_ARGUMENT");
    CHECK(error_code([] { remote_filename("a\\b", ".gcode"); }) == "INVALID_ARGUMENT");
    CHECK(error_code([] { remote_filename("a\nb", ".gcode"); }) == "INVALID_ARGUMENT");
    CHECK(error_code([] { remote_filename("..", ".gcode"); }) == "INVALID_ARGUMENT");
    CHECK(error_code([] { remote_filename(std::string(250, 'a'), ".gcode"); }) == "INVALID_ARGUMENT");
    // Names Windows cannot hold: the file is written to a temporary folder before the upload.
    for (const char* bad : {"a:b", "a*b", "a?b", "a|b", "a<b", "a>b", "a\"b", "cube.", "cube ", "CON", "nul.gcode", "Com1.gcode", "lpt9"})
        CHECK(error_code([bad] { remote_filename(bad, ".gcode"); }) == "INVALID_ARGUMENT");
    CHECK(remote_filename("console", ".gcode") == "console.gcode");
    CHECK(remote_filename("COM10", ".gcode") == "COM10.gcode");
}

TEST_CASE("shorten_middle keeps both ends of a long name", "[AISlicer][PrinterLogic]")
{
    CHECK(shorten_middle("short.gcode", 80) == "short.gcode");
    const std::string cut = shorten_middle(std::string(100, 'a') + ".gcode", 20);
    CHECK(cut == std::string(10, 'a') + "\xE2\x80\xA6" + "aaa.gcode");
    // Characters, not bytes: a UTF-8 character is never split.
    const std::string accents = shorten_middle(std::string(30, 'x') + "\xC3\xA9\xC3\xA9\xC3\xA9" + std::string(30, 'y'), 9);
    CHECK(accents == "xxxx\xE2\x80\xA6yyyy");
}

TEST_CASE("A password in a URL is scrubbed as written and decoded", "[AISlicer][PrinterLogic]")
{
    add_url_secrets("http://user:p%40ss-W0rd-81@host/?token=a%2Bb+c-Tok-55");
    CHECK(scrub(std::string("p@ss-W0rd-81 and p%40ss-W0rd-81")) == "*** and ***");
    CHECK(scrub(std::string("a+b c-Tok-55")) == "***");
}

TEST_CASE("An upload job moves from queued to finished and ignores later changes", "[AISlicer][PrinterLogic]")
{
    UploadJobs          jobs;
    const std::uint64_t id = jobs.add("P", "cube.gcode", true);
    CHECK(jobs.status(id)["state"] == "queued");
    jobs.set_state(id, "uploading");
    CHECK(jobs.progress(id, 140));
    CHECK(jobs.status(id)["progress_pct"] == 100);
    CHECK(jobs.progress(id, 40));
    CHECK(jobs.status(id)["progress_pct"] == 40);
    jobs.set_started(id);
    jobs.finish(id, "finished");
    jobs.finish(id, "error", "late");
    jobs.set_state(id, "uploading");
    const json s = jobs.status(id);
    CHECK(s["state"] == "finished");
    CHECK(s["progress_pct"] == 100);
    CHECK(s["started"] == true);
    CHECK_FALSE(s.contains("error"));
    CHECK(error_code([&] { jobs.cancel(id); }) == "CONFLICT");
    CHECK(error_code([&] { jobs.status(id + 1); }) == "NOT_FOUND");
}

TEST_CASE("Cancelling an upload job stops it", "[AISlicer][PrinterLogic]")
{
    UploadJobs          jobs;
    const std::uint64_t queued = jobs.add("P", "a.gcode", false);
    CHECK(jobs.cancel(queued)["state"] == "cancelled");
    const std::uint64_t running = jobs.add("P", "b.gcode", false);
    jobs.set_state(running, "uploading");
    CHECK(jobs.cancel(running)["state"] == "uploading");
    CHECK(jobs.cancel_requested(running));
    CHECK_FALSE(jobs.progress(running, 10));
    jobs.finish(running, "cancelled", "Cancelled");
    CHECK(jobs.status(running)["state"] == "cancelled");
    const std::uint64_t starting = jobs.add("P", "c.gcode", true);
    jobs.set_state(starting, "starting");
    CHECK(error_code([&] { jobs.cancel(starting); }) == "CONFLICT");
}

TEST_CASE("At most max_active upload jobs run at once", "[AISlicer][PrinterLogic]")
{
    UploadJobs jobs;
    for (int i = 0; i < UploadJobs::max_active; ++i)
        jobs.add("P", "f.gcode", false);
    CHECK(error_code([&] { jobs.add("P", "f.gcode", false); }) == "BUSY");
    jobs.finish(1, "error", "x");
    CHECK(jobs.add("P", "f.gcode", false) == UploadJobs::max_active + 1);
}

TEST_CASE("Upload job threads run and shutdown cancels and joins them", "[AISlicer][PrinterLogic]")
{
    UploadJobs          jobs;
    const std::uint64_t id = jobs.add("P", "f.gcode", false);
    std::atomic<bool>   saw_cancel{false};
    jobs.run([&] {
        while (jobs.progress(id, 1))
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        saw_cancel = true;
        jobs.finish(id, "cancelled");
    });
    jobs.shutdown();
    CHECK(saw_cancel.load());
    CHECK(jobs.status(id)["state"] == "cancelled");
}

TEST_CASE("scrub_log_line masks what follows a printer credential key", "[AISlicer][PrinterLogic]")
{
    // Upstream's debug line while presets load, before any secret is known.
    CHECK(scrub_log_line("update_diff_values_to_child_config change key printhost_apikey from base_value  to child's value Zq81k") ==
          "update_diff_values_to_child_config change key printhost_apikey ***");
    CHECK(scrub_log_line("key print_host_webui value http://u:p@h") == "key print_host_webui ***");
    CHECK(scrub_log_line("change key layer_height from 0.2 to 0.3") == "change key layer_height from 0.2 to 0.3");
    add_secret("Known-Secret-5521");
    CHECK(scrub_log_line("token Known-Secret-5521") == "token ***");
}

namespace {

PrinterNetworkInfo elegoo_printer()
{
    PrinterNetworkInfo p;
    p.printerId     = "id-1";
    p.printerName   = "CC2 desk";
    p.printerModel  = "Elegoo Centauri Carbon 2";
    p.vendor        = "Elegoo";
    p.networkType   = NETWORK_TYPE_WAN;
    p.connectStatus = PRINTER_CONNECT_STATUS_CONNECTED;
    p.printerStatus = PRINTER_STATUS_PRINTING;
    p.password      = "hunter2-password";
    p.token         = "secret-token-123";
    p.accessCode    = "access-9876";
    p.serialNumber  = "SN-0001";
    p.systemCapabilities.supportsMultiFilament = true;
    p.printTask.fileName      = "cube.gcode";
    p.printTask.progress      = 42;
    p.printTask.currentTime   = 600;
    p.printTask.estimatedTime = 900;
    return p;
}

PrinterMmsTray tray(const std::string& label, const std::string& mms, const std::string& id, TrayStatus status, const std::string& type)
{
    PrinterMmsTray t{};
    t.trayName      = label;
    t.mmsId         = mms;
    t.trayId        = id;
    t.status        = status;
    t.filamentType  = type;
    t.filamentName  = type.empty() ? "" : "Elegoo " + type;
    t.filamentColor = type.empty() ? "" : "#FF0000";
    return t;
}

PrinterMmsGroup mms_group()
{
    PrinterMmsGroup g{};
    g.connected = true;
    PrinterMms m{};
    m.mmsId     = "0";
    m.connected = true;
    m.trayList  = {tray("A1", "0", "0", TRAY_STATUS_LOADED, "PLA"), tray("A2", "0", "1", TRAY_STATUS_DISCONNECTED, ""),
                   tray("A3", "0", "2", TRAY_STATUS_PRELOADED, "PETG")};
    g.mmsList   = {m};
    return g;
}

} // namespace

TEST_CASE("Elegoo printers map to tool JSON without credentials", "[AISlicer][PrinterLogic]")
{
    const PrinterNetworkInfo p = elegoo_printer();
    const json               j = elegoo_printer_json(p);
    CHECK(j["id"] == "id-1");
    CHECK(j["network"] == "cloud");
    CHECK(j["connected"] == true);
    CHECK(j["state"] == "printing");
    CHECK(j["capabilities"]["material_slots"] == true);
    const std::string text = j.dump();
    for (const char* secret : {"hunter2-password", "secret-token-123", "access-9876", "SN-0001"})
        CHECK(text.find(secret) == std::string::npos);

    PrinterNetworkInfo off = p;
    off.connectStatus      = PRINTER_CONNECT_STATUS_DISCONNECTED;
    CHECK(elegoo_printer_json(off)["state"] == "offline");
    CHECK(printer_state_name(PRINTER_STATUS_PRINT_COMPLETED) == "completed");
    CHECK(printer_state_name(12345) == "unknown");

    add_elegoo_printer_secrets(p);
    CHECK(scrub(std::string("token secret-token-123 code access-9876")) == "token *** code ***");
}

TEST_CASE("printer.status reads the job and the CC2 raw status", "[AISlicer][PrinterLogic]")
{
    PrinterNetworkInfo p = elegoo_printer();
    p.exceptions.push_back({"x", "r", "E0012", 2, 1700000000});
    const json raw = json::parse(R"({"extruder":{"temperature":210.5,"target":215},"heater_bed":{"temperature":60,"target":60},
                                     "ztemperature_sensor":{"temperature":31},"print_status":{"current_layer":12,"total_layer":80}})");
    const json s   = elegoo_status_json(p, raw);
    CHECK(s["job"]["file"] == "cube.gcode");
    CHECK(s["job"]["progress_pct"] == 42);
    CHECK(s["job"]["remaining_s"] == 900);
    CHECK(s["temperatures"]["nozzle"]["current"] == 210.5);
    CHECK(s["temperatures"]["nozzle"]["target"] == 215);
    CHECK(s["temperatures"]["bed"]["target"] == 60);
    CHECK(s["temperatures"]["chamber"]["current"] == 31);
    CHECK_FALSE(s["temperatures"]["chamber"].contains("target"));
    CHECK(s["layer"]["current"] == 12);
    CHECK(s["errors"][0]["code"] == "E0012");

    // No raw status (LAN printers, or not connected): temperatures and layer are null, not zero.
    PrinterNetworkInfo idle = elegoo_printer();
    idle.printerStatus      = PRINTER_STATUS_IDLE;
    idle.printTask          = PrinterPrintTask();
    const json s2           = elegoo_status_json(idle, json());
    CHECK(s2["state"] == "idle");
    CHECK(s2["job"].is_null());
    CHECK(s2["temperatures"].is_null());
    CHECK(s2["layer"].is_null());
    CHECK(elegoo_status_json(idle, json::parse(R"({"extruder":"bad","heater_bed":{"target":5}})"))["temperatures"].is_null());
}

TEST_CASE("printer.slots lists units and slots", "[AISlicer][PrinterLogic]")
{
    const json j = mms_slots_json(mms_group());
    REQUIRE(j["units"].size() == 1);
    const json& slots = j["units"][0]["slots"];
    REQUIRE(slots.size() == 3);
    CHECK(slots[0]["slot"] == "A1");
    CHECK(slots[0]["ready"] == true);
    CHECK(slots[0]["status"] == "loaded");
    CHECK(slots[1]["status"] == "empty");
    CHECK(slots[1]["ready"] == false);
    CHECK(slots[2]["ready"] == true);
    CHECK(mms_slots_json(PrinterMmsGroup{})["units"].empty());
}

TEST_CASE("build_slot_map maps every used filament to a ready slot", "[AISlicer][PrinterLogic]")
{
    const PrinterMmsGroup g = mms_group();
    const auto m = build_slot_map(json::parse(R"([{"filament":1,"slot":"a1"},{"filament":3,"slot":"A3"}])"), {1, 3}, g);
    REQUIRE(m.size() == 2);
    CHECK(m[0].index == 0);
    CHECK(m[0].mappedMmsFilament.trayId == "0");
    CHECK(m[1].index == 2);
    CHECK(m[1].mappedMmsFilament.trayId == "2");

    CHECK(error_code([&] { build_slot_map(json::parse(R"([{"filament":1,"slot":"A1"}])"), {1, 3}, g); }) == "INVALID_ARGUMENT");
    CHECK(error_code([&] { build_slot_map(json::parse(R"([{"filament":2,"slot":"A1"}])"), {1}, g); }) == "INVALID_ARGUMENT");
    CHECK(error_code([&] { build_slot_map(json::parse(R"([{"filament":1,"slot":"A1"},{"filament":1,"slot":"A3"}])"), {1}, g); }) ==
          "INVALID_ARGUMENT");
    CHECK(error_code([&] { build_slot_map(json::parse(R"([{"filament":1,"slot":"Z9"}])"), {1}, g); }) == "INVALID_ARGUMENT");
    CHECK(error_code([&] { build_slot_map(json::parse(R"([{"filament":1,"slot":"A2"}])"), {1}, g); }) == "PRECONDITION_FAILED");
    CHECK(build_slot_map(json::array(), {}, g).empty());
}
