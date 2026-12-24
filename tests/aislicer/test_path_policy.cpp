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

#ifdef _WIN32
#include <catch2/generators/catch_generators.hpp>

#include <windows.h>

#include <cctype>
#include <cstdlib>
#endif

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

#ifdef _WIN32

namespace {

// A junction (a reparse point any user may create, unlike a symlink) from `link` to `target`.
bool make_junction(const fs::path& link, const fs::path& target)
{
    return std::system(("mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >nul").c_str()) == 0;
}

std::string upper(std::string s)
{
    for (char& c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

TEST_CASE("A junction is checked where it points", "[AISlicer][PathPolicy]")
{
    TempHome       h;
    const fs::path outside = fs::temp_directory_path() / fs::unique_path("aislicer-out-%%%%%%");
    fs::create_directories(outside);
    TempHome::touch(outside / "x.stl");
    REQUIRE(make_junction(h.dir / "models" / "cfg", h.dir / ".config"));
    REQUIRE(make_junction(h.dir / "models" / "out", outside));
    CHECK(code_of([&] { check_read_path(h.policy, "~/models/cfg/secret"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(h.policy, "~/models/cfg/new.gcode", false); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_read_path(h.policy, "~/models/out/x.stl"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(h.policy, "~/models/out/new.gcode", false); }) == "PERMISSION_DENIED");
    fs::remove_all(outside);
}

TEST_CASE("Drive letters and names compare case-insensitively", "[AISlicer][PathPolicy]")
{
    TempHome       h;
    const fs::path cube = fs::canonical(h.dir / "models/cube.stl");
    // The result keeps the caller's spelling; it names the same file.
    CHECK(fs::equivalent(check_read_path(h.policy, upper((h.dir / "models/cube.stl").string())), cube));
    std::string lower_drive = (h.dir / "models/cube.stl").string();
    lower_drive[0]          = static_cast<char>(std::tolower(static_cast<unsigned char>(lower_drive[0])));
    CHECK(fs::equivalent(check_read_path(h.policy, lower_drive), cube));
    CHECK(check_read_path(h.policy, R"(~\models\cube.stl)") == cube);
    CHECK(code_of([&] { check_read_path(h.policy, "~/.CONFIG/secret"); }) == "PERMISSION_DENIED");
}

TEST_CASE("Extended-length paths are checked like plain ones", "[AISlicer][PathPolicy]")
{
    TempHome       h;
    const fs::path cube = fs::canonical(h.dir / "models/cube.stl");
    CHECK(check_read_path(h.policy, R"(\\?\)" + (h.dir / "models/cube.stl").string()) == cube);
    CHECK(code_of([&] { check_read_path(h.policy, R"(\\?\)" + (h.dir / ".config/secret").string()); }) == "PERMISSION_DENIED");
    CHECK(check_write_path(h.policy, R"(\\?\)" + (h.dir / "out/a.gcode").string(), false) == fs::canonical(h.dir) / "out" / "a.gcode");
}

TEST_CASE("Network, device and stream paths are refused", "[AISlicer][PathPolicy]")
{
    TempHome          h;
    const std::string share = R"(\\localhost\C$\)" + (h.dir / "models/cube.stl").string().substr(3);
    CHECK(code_of([&] { check_read_path(h.policy, share); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(h.policy, R"(\\server\share\x.gcode)", false); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_read_path(h.policy, R"(\\?\UNC\localhost\C$\x.stl)"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_read_path(h.policy, R"(//server/share/x.stl)"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_read_path(h.policy, R"(\\.\C:\x.stl)"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(h.policy, "~/models/cube.stl:hidden", true); }) == "INVALID_ARGUMENT");
}

TEST_CASE("Drive-relative and root-relative paths are not absolute", "[AISlicer][PathPolicy]")
{
    TempHome h;
    CHECK(code_of([&] { check_read_path(h.policy, R"(C:models\cube.stl)"); }) == "INVALID_ARGUMENT");
    CHECK(code_of([&] { check_read_path(h.policy, R"(\models\cube.stl)"); }) == "INVALID_ARGUMENT");
}

TEST_CASE("AppData under home is closed like a dot-directory", "[AISlicer][PathPolicy]")
{
    TempHome h;
    fs::create_directories(h.dir / "AppData" / "Roaming");
    TempHome::touch(h.dir / "AppData" / "Roaming" / "x.stl");
    CHECK(code_of([&] { check_read_path(h.policy, "~/AppData/Roaming/x.stl"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_read_path(h.policy, "~/appdata/roaming/x.stl"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(h.policy, "~/AppData/Local/new.gcode", false); }) == "PERMISSION_DENIED");
    CHECK_FALSE(fs::exists(h.dir / "AppData" / "Local"));
}

TEST_CASE("Short 8.3 names of closed folders are refused", "[AISlicer][PathPolicy]")
{
    TempHome h;
    fs::create_directories(h.dir / "AppData" / "Roaming");
    TempHome::touch(h.dir / "AppData" / "Roaming" / "x.stl");
    fs::create_directories(h.dir / ".hidden");
    TempHome::touch(h.dir / ".hidden" / "x.stl");
    // AppData fits the 8.3 format and normally has no alias of its own; a dot-folder always needs one.
    int aliased = 0;
    for (const char* closed : {"AppData", ".hidden"}) {
        const fs::path dir = h.dir / closed;
        wchar_t        buf[MAX_PATH];
        const DWORD    n     = ::GetShortPathNameW(dir.wstring().c_str(), buf, MAX_PATH);
        const fs::path alias = fs::path(std::wstring(buf, n)).filename();
        if (n == 0 || n >= MAX_PATH || alias == dir.filename())
            continue;
        ++aliased;
        INFO(closed << " as " << alias.string());
        const std::string read  = "~/" + alias.string() + (std::string(closed) == "AppData" ? "/Roaming/x.stl" : "/x.stl");
        const std::string write = "~/" + alias.string() + "/new.gcode";
        CHECK(code_of([&] { check_read_path(h.policy, read); }) == "PERMISSION_DENIED");
        CHECK(code_of([&] { check_write_path(h.policy, write, false); }) == "PERMISSION_DENIED");
        CHECK_FALSE(fs::exists(dir / "new.gcode"));
    }
    if (aliased == 0)
        SKIP("The volume of " << h.dir.string() << " has no 8.3 names");
}

TEST_CASE("Windows device names are refused as file names", "[AISlicer][PathPolicy]")
{
    TempHome h;
    const std::string name = GENERATE("NUL", "CON", "COM1", "LPT1", "COM1.gcode", "nul.gcode", "AUX.3mf", "PRN");
    CHECK(code_of([&] { check_write_path(h.policy, "~/out/" + name, true); }) == "INVALID_ARGUMENT");
    CHECK(code_of([&] { check_read_path(h.policy, "~/models/" + name); }) != "OK");
    CHECK(code_of([&] { check_write_path(h.policy, "~/" + name + "/x.gcode", false); }) == "INVALID_ARGUMENT");
}

#else

TEST_CASE("A symlink is checked where it points", "[AISlicer][PathPolicy]")
{
    TempHome h;
    fs::create_symlink(h.dir / ".config" / "secret", h.dir / "models" / "link.stl");
    fs::create_directory_symlink(h.dir / ".config", h.dir / "models" / "cfg");
    CHECK(code_of([&] { check_read_path(h.policy, "~/models/link.stl"); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(h.policy, "~/models/cfg/new.gcode", false); }) == "PERMISSION_DENIED");
    CHECK(code_of([&] { check_write_path(h.policy, "~/models/link.stl", true); }) == "PERMISSION_DENIED");
}

#endif

#ifdef __APPLE__
TEST_CASE("On macOS ~/Library and the data folder are closed in any letter case", "[AISlicer][PathPolicy]")
{
    TempHome         h;
    const PathPolicy policy{h.dir, h.dir / "Slicer Data"};
    for (const char* dir : {"Library", "Slicer Data"}) {
        fs::create_directories(h.dir / dir);
        TempHome::touch(h.dir / dir / "a.stl");
    }
    for (const char* path : {"~/Library/a.stl", "~/library/a.stl", "~/LIBRARY/a.stl", "~/Slicer Data/a.stl", "~/slicer DATA/a.stl"}) {
        INFO(path);
        CHECK(code_of([&] { check_read_path(policy, path); }) == "PERMISSION_DENIED");
        CHECK(code_of([&] { check_write_path(policy, path, true); }) == "PERMISSION_DENIED");
    }
    CHECK(code_of([&] { check_read_path(policy, "~/models/cube.stl"); }) == "OK");
}
#endif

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
    CHECK(code_of([&] { check_write_path(h.policy, (fs::temp_directory_path() / "x.gcode").string(), false); }) == "PERMISSION_DENIED");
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
