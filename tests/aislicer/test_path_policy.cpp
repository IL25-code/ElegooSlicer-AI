// SPDX-License-Identifier: AGPL-3.0-only
#include <PathPolicy.hpp>
#include <Registry.hpp>

#include <boost/filesystem.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/nowide/fstream.hpp>
#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <string>

namespace fs = boost::filesystem;
using namespace Slic3r::AISlicer;

namespace {

struct TempHome
{
    fs::path   dir = fs::temp_directory_path() / fs::unique_path("aislicer-home-%%%%%%");
    PathPolicy policy{dir};
    TempHome()
    {
        fs::create_directories(dir / "models");
        fs::create_directories(dir / ".config");
        touch(dir / "models" / "cube.stl");
        touch(dir / ".config" / "secret");
    }
    ~TempHome() { fs::remove_all(dir); }
    static void touch(const fs::path& p) { boost::nowide::ofstream(p.string()) << "x"; }
};

std::string code_of(const std::function<void()>& f)
{
    try {
        f();
    } catch (const ToolError& e) {
        return e.code();
    }
    return "OK";
}

} // namespace

TEST_CASE("Read paths are allowed only under home outside dot-directories", "[AISlicer][PathPolicy]")
{
    TempHome h;
    CHECK(check_read_path(h.policy, (h.dir / "models/cube.stl").string()) == fs::canonical(h.dir / "models/cube.stl"));
    CHECK(check_read_path(h.policy, "~/models/cube.stl") == fs::canonical(h.dir / "models/cube.stl"));
    CHECK(code_of([&] { check_read_path(h.policy, "models/cube.stl"); }) == "INVALID_ARGUMENT");
    CHECK(code_of([&] { check_read_path(h.policy, "~/models/missing.stl"); }) == "NOT_FOUND");
    CHECK(code_of([&] { check_read_path(h.policy, "~/.config/secret"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_read_path(h.policy, "~/.config/missing"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_read_path(h.policy, "~/models/../.config/secret"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_read_path(h.policy, "/etc/hostname"); }) != "OK");
    CHECK(code_of([&] { check_read_path(h.policy, "~/models"); }) == "INVALID_ARGUMENT");
}

TEST_CASE("A symlink is checked where it points", "[AISlicer][PathPolicy]")
{
    TempHome h;
    fs::create_symlink(h.dir / ".config" / "secret", h.dir / "models" / "link.stl");
    fs::create_directory_symlink(h.dir / ".config", h.dir / "models" / "cfg");
    CHECK(code_of([&] { check_read_path(h.policy, "~/models/link.stl"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(h.policy, "~/models/cfg/new.gcode", false); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(h.policy, "~/models/link.stl", true); }) == "PERMISSION_DENIED");
}

TEST_CASE("Write paths create folders and need overwrite for existing files", "[AISlicer][PathPolicy]")
{
    TempHome h;
    const fs::path out = check_write_path(h.policy, "~/AISlicer/out/cube.gcode", false);
    CHECK(out == fs::canonical(h.dir) / "AISlicer/out/cube.gcode");
    CHECK(fs::is_directory(h.dir / "AISlicer/out"));
    CHECK(code_of([&] { check_write_path(h.policy, "~/models/cube.stl", false); }) == "PRECONDITION_FAILED");
    CHECK(code_of([&] { check_write_path(h.policy, "~/models/cube.stl", true); }) == "OK");
    CHECK(code_of([&] { check_write_path(h.policy, "~/.local/x.gcode", false); }) == "PERMISSION_DENIED");
    CHECK_FALSE(fs::exists(h.dir / ".local"));
    CHECK(code_of([&] { check_write_path(h.policy, "~/models", true); }) == "INVALID_ARGUMENT");
    CHECK(code_of([&] { check_write_path(h.policy, "/tmp/x.gcode", false); }) == "PERMISSION_DENIED");
}

TEST_CASE("AISlicer's data folder is closed to agents even inside home", "[AISlicer][PathPolicy]")
{
    TempHome         h;
    const PathPolicy policy{h.dir, h.dir / "Data"};
    fs::create_directories(h.dir / "Data" / "aislicer");
    TempHome::touch(h.dir / "Data" / "aislicer" / "mcp_token");
    CHECK(code_of([&] { check_read_path(policy, "~/Data/aislicer/mcp_token"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(policy, "~/Data/user/new.json", false); }) == "PERMISSION_DENIED");
    CHECK_FALSE(fs::exists(h.dir / "Data" / "user"));
    CHECK(code_of([&] { check_read_path(policy, "~/models/cube.stl"); }) == "OK");
}
