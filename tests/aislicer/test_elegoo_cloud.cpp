// SPDX-License-Identifier: AGPL-3.0-only
// The Elegoo account session and cloud print steps (src/aislicer/elegoo/CloudAccount.*), against a
// fake of the elegoo-link SDK.
#include <catch2/catch_test_macros.hpp>

#include "Cc2Lan.hpp"
#include "PrinterLogic.hpp"
#include "Registry.hpp"
#include "Token.hpp"
#include "elegoo/CloudAccount.hpp"
#include "elegoo/CloudService.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>

#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace Slic3r::AISlicer;
using namespace Slic3r::AISlicer::elegoo;

namespace {

// Distinct values that would show if they leaked.
const std::string ACCESS = "acc-9f3e1c7a5b", REFRESH = "ref-2d8b6a4f1e", USER = "user-71830552", SERIAL = "F01PLU8L0X";

struct FakeCloud : CloudService
{
    std::vector<std::string>  calls;
    Credential                session;
    std::vector<CloudPrinter> printer_list{{"p-1", SERIAL, "Centauri", "Centauri Carbon 2", true}};
    std::optional<CloudError> fail_refresh, fail_upload, fail_start;
    StartOptions              started;

    void sign_in(const Credential& c) override
    {
        calls.push_back("sign_in");
        session = c;
    }
    Credential refresh(const Credential& c) override
    {
        calls.push_back("refresh");
        if (fail_refresh)
            throw *fail_refresh;
        Credential fresh   = c;
        fresh.access_token = c.access_token + "-new";
        return fresh;
    }
    void                          sign_out() override { calls.push_back("sign_out"); }
    std::vector<CloudPrinter>     printers() override { return printer_list; }
    std::vector<cc2::Tray>        trays(const std::string&) override { return {}; }
    std::vector<cc2::FilamentUse> file_uses(const std::string&, const std::string&) override { return {}; }
    json                          status(const std::string&) override { return {{"state", "idle"}}; }
    void upload(const std::string& id, const std::string&, const std::string& name, const std::function<bool(int)>& progress) override
    {
        calls.push_back("upload " + id + " " + name);
        if (fail_upload)
            throw *fail_upload;
        progress(100);
    }
    void start(const std::string& id, const StartOptions& o) override
    {
        calls.push_back("start " + id);
        if (fail_start)
            throw *fail_start;
        started = o;
    }
    bool called(const std::string& what) const
    {
        for (const std::string& c : calls)
            if (c.rfind(what, 0) == 0)
                return true;
        return false;
    }
};

Credential page_credential()
{
    return credential_from_page({{"userId", USER},
                                 {"accessToken", ACCESS},
                                 {"refreshToken", REFRESH},
                                 {"accessTokenExpireTime", now_ms() + 7200 * 1000},
                                 {"refreshTokenExpireTime", now_ms() + 30LL * 86400 * 1000}});
}

// A folder that does not exist yet, so the session file gets an owner-only folder of its own.
struct TempFolder
{
    boost::filesystem::path dir = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("aislicer-elegoo-%%%%-%%%%");
    std::string             file() const { return (dir / "elegoo_account.json").string(); }
    ~TempFolder()
    {
        boost::system::error_code ec;
        boost::filesystem::remove_all(dir, ec);
    }
};

std::string error_code(const std::function<void()>& fn)
{
    try {
        fn();
    } catch (const ToolError& e) {
        return e.code();
    } catch (const CloudError& e) {
        return "cloud " + std::to_string(e.code());
    }
    return "none";
}

std::string error_message(const std::function<void()>& fn)
{
    try {
        fn();
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

auto keep_going = [](int) { return true; };

} // namespace

TEST_CASE("The sign-in page's account data becomes a credential with millisecond times", "[AISlicer][ElegooCloud]")
{
    const Credential c = credential_from_page({{"userId", USER},
                                               {"accessToken", ACCESS},
                                               {"refreshToken", REFRESH},
                                               {"accessTokenExpireTime", 1800000000},
                                               {"refreshTokenExpireTime", "1800000000000"}});
    CHECK(c.user_id == USER);
    CHECK(c.access_expires_ms == 1800000000000LL);  // seconds became milliseconds
    CHECK(c.refresh_expires_ms == 1800000000000LL); // text and milliseconds kept
    CHECK(error_code([] { credential_from_page({{"userId", USER}}); }) == "cloud 2050");
    CHECK(error_code([] { credential_from_page(json::array()); }) == "cloud 2050");
}

TEST_CASE("Account data is taken only from Elegoo's sign-in sites over https", "[AISlicer][ElegooCloud]")
{
    CHECK(is_sign_in_site("https://www.nexprint.com/account/slicer-login?region=US"));
    CHECK(is_sign_in_site("https://nexprint.com/"));
    CHECK(is_sign_in_site("https://account.nexprint.cn/callback#done"));
    CHECK(is_sign_in_site("HTTPS://WWW.NEXPRINT.COM:443/x"));
    CHECK(is_sign_in_site("https://account.elegoo.com/slicer"));
    CHECK(is_sign_in_site("https://elegoo.cn/"));
    CHECK_FALSE(is_sign_in_site("https://evilelegoo.com/"));
    CHECK_FALSE(is_sign_in_site("https://elegoo.com.evil.com/"));
    CHECK_FALSE(is_sign_in_site("http://account.elegoo.com/"));
    CHECK_FALSE(is_sign_in_site("http://www.nexprint.com/"));
    CHECK_FALSE(is_sign_in_site("https://evilnexprint.com/"));
    CHECK_FALSE(is_sign_in_site("https://nexprint.com.evil.io/"));
    CHECK_FALSE(is_sign_in_site("https://nexprint.com@evil.io/"));
    CHECK_FALSE(is_sign_in_site("https://example.com/?u=https://www.nexprint.com/"));
    CHECK_FALSE(is_sign_in_site("about:blank"));
    CHECK(url_origin("https://user:pw@www.nexprint.com:443/a?token=x") == "https://www.nexprint.com");
}

TEST_CASE("Page messages are read as objects, also when encoded twice", "[AISlicer][ElegooCloud]")
{
    const json direct = page_message(R"({"id":1,"method":"report.ready"})");
    CHECK(direct.value("method", "") == "report.ready");
    const json twice = page_message(R"("{\"id\":\"a1\",\"method\":\"report.userInfo\"}")");
    CHECK(twice.value("method", "") == "report.userInfo");
    CHECK(page_message("[1,2]").is_null());
    CHECK(page_message(R"("plain text")").is_null());
    CHECK(page_message("not json").is_null());
}

TEST_CASE("Tokens are refreshed once half their lifetime has passed", "[AISlicer][ElegooCloud]")
{
    Credential c;
    c.access_expires_ms = 2000;
    CHECK_FALSE(refresh_due(c, 0, 999));
    CHECK(refresh_due(c, 0, 1000));
    CHECK(refresh_due(c, 0, 5000));
    c.access_expires_ms = 0; // unknown: hourly
    CHECK_FALSE(refresh_due(c, 0, 3599 * 1000));
    CHECK(refresh_due(c, 0, 3600 * 1000));
}

TEST_CASE("The region picks Elegoo's China or global cloud", "[AISlicer][ElegooCloud]")
{
    CHECK(cloud_region("China") == "CN");
    CHECK(cloud_region("Europe") == "US");
    CHECK(api_url("CN") == "https://matrix.elegoo.com.cn");
    CHECK(sign_in_url("US") == "https://www.nexprint.com/account/slicer-login");
}

TEST_CASE("A session is kept in an owner-only file and resumed after a restart", "[AISlicer][ElegooCloud]")
{
    TempFolder tmp;
    {
        CloudAccount account(tmp.file(), "US", std::make_shared<FakeCloud>());
        CHECK_FALSE(account.signed_in());
        CHECK(error_code([&] { account.session(); }) == "cloud 2050");
        account.sign_in(page_credential());
        CHECK(account.signed_in());
    }
    const std::optional<std::string> stored = read_private_file(tmp.file()); // throws when others can access it
    REQUIRE(stored);
    CHECK(stored->find(ACCESS) != std::string::npos);

    auto         cloud = std::make_shared<FakeCloud>();
    CloudAccount again(tmp.file(), "US", cloud);
    CHECK(again.signed_in());
    again.session();
    CHECK(cloud->session.access_token == ACCESS);
    CHECK(cloud->session.user_id == USER);

    // A session of the other region is not used.
    CloudAccount china(tmp.file(), "CN", std::make_shared<FakeCloud>());
    CHECK_FALSE(china.signed_in());

    again.sign_out();
    CHECK(cloud->called("sign_out"));
    CHECK_FALSE(read_private_file(tmp.file()));
    CHECK_FALSE(again.signed_in());
}

TEST_CASE("Tokens and the user id never reach scrubbed text or log lines", "[AISlicer][ElegooCloud]")
{
    TempFolder   tmp;
    auto         cloud = std::make_shared<FakeCloud>();
    CloudAccount account(tmp.file(), "US", cloud);
    account.sign_in(page_credential());
    const std::string line = "token " + ACCESS + " refresh " + REFRESH + " user " + USER;
    for (const std::string& out : {scrub(line), scrub_log_line(line)}) {
        CHECK(out.find(ACCESS) == std::string::npos);
        CHECK(out.find(REFRESH) == std::string::npos);
        CHECK(out.find(USER) == std::string::npos);
    }
    // An SDK error that quotes a token comes out scrubbed.
    cloud->fail_upload = CloudError(300, "upload refused for " + ACCESS);
    const CloudJob    job{SERIAL, "/tmp/a.gcode", "a.gcode", false, {}};
    const std::string message = error_message([&] { run_job(*cloud, job, keep_going); });
    CHECK(message.find("upload refused") != std::string::npos);
    CHECK(message.find(ACCESS) == std::string::npos);
}

TEST_CASE("A cloud job starts the print only when the person agreed", "[AISlicer][ElegooCloud]")
{
    FakeCloud cloud;
    CloudJob  job{SERIAL, "/tmp/a.gcode", "a.gcode", false, {}};
    SECTION("declined or not asked: uploaded, not started")
    {
        run_job(cloud, job, keep_going);
        CHECK(cloud.called("upload p-1 a.gcode"));
        CHECK_FALSE(cloud.called("start"));
    }
    SECTION("agreed: uploaded, then started with the mapping that was shown")
    {
        job.start            = true;
        job.options.slot_map = json::array({{{"t", 0}, {"canvas_id", 0}, {"tray_id", 2}}});
        run_job(cloud, job, keep_going);
        REQUIRE(cloud.calls.size() == 2);
        CHECK(cloud.calls[0] == "upload p-1 a.gcode");
        CHECK(cloud.calls[1] == "start p-1");
        CHECK(cloud.started.file == "a.gcode");
        CHECK(cloud.started.slot_map == job.options.slot_map);
    }
    SECTION("a failed start says that the file is on the printer")
    {
        job.start        = true;
        cloud.fail_start = CloudError(1004, "busy");
        CHECK(error_message([&] { run_job(cloud, job, keep_going); }).find("uploaded") != std::string::npos);
    }
    SECTION("a cancel during the upload ends as CANCELLED, without a start")
    {
        job.start         = true;
        cloud.fail_upload = CloudError(CloudError::cancelled, "cancelled");
        CHECK(error_code([&] { run_job(cloud, job, [](int) { return false; }); }) == "CANCELLED");
        CHECK_FALSE(cloud.called("start"));
    }
}

TEST_CASE("An unknown or offline printer is refused before anything is uploaded", "[AISlicer][ElegooCloud]")
{
    FakeCloud cloud;
    CloudJob  job{"OTHER", "/tmp/a.gcode", "a.gcode", true, {}};
    CHECK(error_code([&] { run_job(cloud, job, keep_going); }) == "NOT_FOUND");
    job.serial                   = "f01plu8l0x"; // serial numbers match case-insensitively
    cloud.printer_list[0].online = false;
    CHECK(error_code([&] { run_job(cloud, job, keep_going); }) == "PRECONDITION_FAILED");
    CHECK_FALSE(cloud.called("upload"));
}

TEST_CASE("Signing in on another client drops the stored session", "[AISlicer][ElegooCloud]")
{
    TempFolder   tmp;
    CloudAccount account(tmp.file(), "US", std::make_shared<FakeCloud>());
    account.sign_in(page_credential());
    account.signed_out_elsewhere(); // on an SDK thread in the app: no lock, no file access
    CHECK(account.lost_to_other_client());
    CHECK_FALSE(account.signed_in());
    CHECK(error_message([&] { account.session(); }).find("another client") != std::string::npos);
    CHECK_FALSE(read_private_file(tmp.file()));
}

TEST_CASE("A refused token refresh ends the session; a network error keeps it", "[AISlicer][ElegooCloud]")
{
    TempFolder   tmp;
    auto         cloud = std::make_shared<FakeCloud>();
    CloudAccount account(tmp.file(), "US", cloud);
    Credential   c      = page_credential();
    c.access_expires_ms = now_ms() - 1; // due at once
    account.sign_in(c);

    cloud->fail_refresh = CloudError(8, "network down");
    account.session();
    CHECK(account.signed_in());

    cloud->fail_refresh = CloudError(CloudError::invalid_token, "invalid");
    CHECK(error_code([&] { account.session(); }) == "cloud 2050");
    CHECK_FALSE(account.signed_in());
}

TEST_CASE("The CANVAS mapping of a cloud print follows the LAN rules", "[AISlicer][ElegooCloud]")
{
    const std::vector<cc2::FilamentUse> uses{{0, "#FF0000", "PLA"}};
    CHECK(slot_map({}, uses, json()).is_null()); // no CANVAS
    CHECK(error_code([&] { slot_map({}, uses, json::array({{{"filament", 1}, {"canvas_id", 0}, {"tray_id", 0}}})); }) == "INVALID_ARGUMENT");
    cc2::Tray tray;
    tray.tray_id = 1;
    tray.status  = 2;
    tray.type    = "PLA";
    tray.name    = "PLA";
    tray.color   = "#FF0000";
    tray.usable  = true;
    const json map = slot_map({tray}, uses, json());
    REQUIRE(map.size() == 1);
    CHECK(map[0]["tray_id"] == 1);
}
