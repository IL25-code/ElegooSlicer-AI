// SPDX-License-Identifier: AGPL-3.0-only
#include "PathPolicy.hpp"

#include "Registry.hpp"

#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>

#include <boost/filesystem/path.hpp>
#ifdef __APPLE__
#include <boost/algorithm/string/case_conv.hpp>
#endif
#include <cstdlib>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = boost::filesystem;

namespace Slic3r::AISlicer {

namespace {

#ifdef _WIN32
// `p` without a \\?\ prefix, and with \\?\UNC\ turned back into \\, so every check sees one
// spelling. Windows file systems compare names case-insensitively, so the checks use `fold`.
fs::path plain(fs::path p)
{
    p.make_preferred();
    const std::wstring s = p.wstring();
    if (s.rfind(LR"(\\?\UNC\)", 0) == 0)
        return fs::path(L"\\\\" + s.substr(8));
    if (s.rfind(LR"(\\?\)", 0) == 0 && s.size() >= 6 && s[5] == L':')
        return fs::path(s.substr(4));
    return p;
}

fs::path fold(const fs::path& p)
{
    std::wstring s = p.wstring();
    ::CharUpperBuffW(s.data(), static_cast<DWORD>(s.size()));
    return fs::path(s);
}

// `p` with 8.3 short names (APPDA~1) spelled out as far as it exists, so a closed folder cannot be
// reached through its alias. Drive paths only: a lookup must never reach out to a network host.
fs::path long_names(const fs::path& p)
{
    const std::wstring s = p.wstring();
    if (s.size() < 3 || s[1] != L':')
        return p;
    fs::path head = p;
    fs::path tail;
    while (head.has_relative_path()) {
        std::wstring buf(MAX_PATH, L'\0');
        DWORD        n = ::GetLongPathNameW(head.wstring().c_str(), buf.data(), static_cast<DWORD>(buf.size()));
        if (n >= buf.size()) {
            buf.resize(n);
            n = ::GetLongPathNameW(head.wstring().c_str(), buf.data(), n);
        }
        if (n != 0 && n < buf.size()) {
            buf.resize(n);
            return tail.empty() ? fs::path(buf) : fs::path(buf) / tail;
        }
        tail = tail.empty() ? head.filename() : head.filename() / tail;
        head = head.parent_path();
    }
    return p;
}

// CON, NUL, COM1 and the rest name devices in every folder and with any extension.
bool is_device_name(const fs::path& part)
{
    std::wstring stem = part.wstring().substr(0, part.wstring().find(L'.'));
    while (!stem.empty() && stem.back() == L' ')
        stem.pop_back();
    ::CharUpperBuffW(stem.data(), static_cast<DWORD>(stem.size()));
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" || stem == L"CONIN$" || stem == L"CONOUT$")
        return true;
    const std::wstring digits = L"0123456789¹²³";
    return stem.size() == 4 && (stem.rfind(L"COM", 0) == 0 || stem.rfind(L"LPT", 0) == 0) && digits.find(stem[3]) != std::wstring::npos;
}
#else
fs::path plain(const fs::path& p) { return p; }
#ifdef __APPLE__
// Mac disks ignore letter case by default.
// shortcut: ASCII letters only, enough for ~/Library and the default data folder in it; a --datadir elsewhere
// with other letters in its name needs CFStringFold.
fs::path fold(const fs::path& p) { return fs::path(boost::algorithm::to_lower_copy(p.string())); }
#else
const fs::path& fold(const fs::path& p) { return p; }
#endif
const fs::path& long_names(const fs::path& p) { return p; }
#endif

fs::path expand(const PathPolicy& policy, const std::string& path)
{
#ifdef _WIN32
    const bool         tilde = path.rfind("~/", 0) == 0 || path.rfind("~\\", 0) == 0;
    const fs::path     p     = plain(tilde ? policy.home / path.substr(2) : fs::path(path));
    const std::wstring s     = p.wstring();
    // \\server\share, \\.\device: nothing on another machine or behind a device name.
    if (s.rfind(L"\\\\", 0) == 0)
        throw ToolError("PERMISSION_DENIED", "The path \"" + path + "\" is a network or device path; use a path on a local drive");
    // A colon past the drive letter names an alternate data stream.
    if (s.find(L':', 2) != std::wstring::npos)
        throw ToolError("INVALID_ARGUMENT", "The path \"" + path + "\" contains a colon after the drive letter");
    for (const fs::path& part : p.relative_path())
        if (is_device_name(part))
            throw ToolError("INVALID_ARGUMENT", "The path \"" + path + "\" uses the Windows device name \"" + part.string() + "\"");
#else
    if (path.rfind("~/", 0) == 0)
        return policy.home / path.substr(2);
    const fs::path p(path);
#endif
    if (!p.is_absolute())
        throw ToolError("INVALID_ARGUMENT", "The path \"" + path + "\" is not absolute; use an absolute path or one starting with ~/");
    return p;
}

// `resolved` has no symlinks or dot segments left.
void require_allowed(const PathPolicy& policy, const fs::path& resolved_path, const std::string& original)
{
    const fs::path            resolved = long_names(plain(resolved_path));
    boost::system::error_code ec;
    fs::path home = long_names(plain(fs::canonical(policy.home, ec)));
    if (ec)
        home = long_names(plain(policy.home.lexically_normal()));
    const fs::path rel = fold(resolved).lexically_relative(fold(home));
    bool allowed = !rel.empty() && rel != "." && *rel.begin() != "..";
    for (const fs::path& part : rel)
        if (allowed && part.string().front() == '.')
            allowed = false;
#ifdef _WIN32
    // AppData is where Windows programs keep what Unix programs keep in dot-directories.
    if (allowed && *rel.begin() == "APPDATA")
        allowed = false;
    const std::string hidden = " without its hidden (dot) folders and AppData";
#elif defined(__APPLE__)
    // The same for Mac programs: ~/Library.
    if (allowed && *rel.begin() == "library")
        allowed = false;
    const std::string hidden = " without its hidden (dot) folders and Library";
#else
    const std::string hidden = " without its hidden (dot) folders";
#endif
    if (!allowed)
        throw ToolError("PERMISSION_DENIED", "The path \"" + original + "\" is outside the folders AISlicer lets an agent use: " +
                                                 home.string() + hidden);
    if (!policy.data_dir.empty()) {
        const fs::path data   = long_names(plain(fs::weakly_canonical(policy.data_dir)));
        const fs::path inside = fold(resolved).lexically_relative(fold(data));
        if (!inside.empty() && *inside.begin() != "..")
            throw ToolError("PERMISSION_DENIED", "The path \"" + original + "\" is inside AISlicer's data folder " +
                                                     data.string() + ", which an agent may not use");
    }
}

} // namespace

PathPolicy default_path_policy(const std::string& data_dir)
{
    const char* home = std::getenv("HOME");
#ifdef _WIN32
    if (home == nullptr)
        home = std::getenv("USERPROFILE");
#endif
    return PathPolicy{fs::path(home == nullptr ? "" : home), fs::path(data_dir)};
}

fs::path check_read_path(const PathPolicy& policy, const std::string& path)
{
    const fs::path p = expand(policy, path);
    // Refuse before looking, so a refused path does not tell whether it exists.
    require_allowed(policy, fs::weakly_canonical(p), path);
    boost::system::error_code ec;
    const fs::path resolved = fs::canonical(p, ec);
    if (ec)
        throw ToolError("NOT_FOUND", "The file \"" + path + "\" does not exist");
    require_allowed(policy, resolved, path);
    if (!fs::is_regular_file(resolved))
        throw ToolError("INVALID_ARGUMENT", "\"" + path + "\" is not a file");
    return plain(resolved);
}

fs::path check_write_path(const PathPolicy& policy, const std::string& path, bool overwrite)
{
    const fs::path p = expand(policy, path);
    if (!p.has_filename() || p.filename() == "." || p.filename() == "..")
        throw ToolError("INVALID_ARGUMENT", "The path \"" + path + "\" does not name a file");
    // Resolves the existing part, so a symlinked directory on the way is checked where it points.
    fs::path resolved = fs::weakly_canonical(p);
    require_allowed(policy, resolved, path);
    // Before creating folders, so a refused export leaves nothing behind.
    if (!overwrite && fs::exists(fs::symlink_status(resolved)))
        throw ToolError("PRECONDITION_FAILED", "\"" + path + "\" already exists; pass overwrite: true to replace it");

    boost::system::error_code ec;
    fs::create_directories(resolved.parent_path(), ec);
    if (ec)
        throw ToolError("PERMISSION_DENIED", "Cannot create the folder for \"" + path + "\": " + ec.message());
    // Check again now that every directory exists and is resolved.
    resolved = fs::canonical(resolved.parent_path()) / resolved.filename();
    require_allowed(policy, resolved, path);

    if (fs::exists(fs::symlink_status(resolved))) {
        if (!fs::is_regular_file(fs::symlink_status(resolved)))
            throw ToolError("INVALID_ARGUMENT", "\"" + path + "\" exists and is not a regular file");
        if (!overwrite)
            throw ToolError("PRECONDITION_FAILED", "\"" + path + "\" already exists; pass overwrite: true to replace it");
    }
    return plain(resolved);
}

} // namespace Slic3r::AISlicer
