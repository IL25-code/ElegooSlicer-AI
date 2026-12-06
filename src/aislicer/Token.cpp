// SPDX-License-Identifier: AGPL-3.0-only
#include "Token.hpp"

#include <openssl/rand.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#include "WinSecurity.hpp"

#include <boost/nowide/convert.hpp>

#include <windows.h>
#elif defined(__linux__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Slic3r::AISlicer {

bool tokens_equal(const std::string& a, const std::string& b)
{
    // Length is not secret (always 64), but compare in full regardless.
    unsigned char diff = a.size() == b.size() ? 0 : 1;
    const std::size_t n = a.size() < b.size() ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

namespace {

[[maybe_unused]] std::string random_hex()
{
    unsigned char raw[32];
    if (RAND_bytes(raw, sizeof raw) != 1)
        throw std::runtime_error("No randomness available for the MCP token");
    static const char digits[] = "0123456789abcdef";
    std::string       hex;
    for (unsigned char b : raw) {
        hex += digits[b >> 4];
        hex += digits[b & 0xf];
    }
    return hex;
}

} // namespace

#if defined(_WIN32)

namespace {

[[noreturn]] void fail(const std::string& what, const std::string& path)
{
    throw std::runtime_error(what + " " + path + ": Windows error " + std::to_string(::GetLastError()));
}

// Empty when `h` is a real file (or folder, as `folder` says), no reparse point, that only this
// user can access; otherwise why not.
std::string private_object_problem(HANDLE h, bool folder)
{
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(h, &info))
        return "its attributes cannot be read";
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return "it is a link or junction";
    if (((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != folder)
        return folder ? "it is not a folder" : "it is not a file";
    return win::owner_only_problem(h, SE_FILE_OBJECT);
}

void make_private_dir(const std::wstring& dir, const std::string& shown)
{
    win::OwnerOnly security(true);
    if (!::CreateDirectoryW(dir.c_str(), security.get()) && ::GetLastError() != ERROR_ALREADY_EXISTS)
        fail("Cannot create", shown);
    // Another user who can write the folder could swap the token file between our checks.
    const HANDLE h = ::CreateFileW(dir.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        fail("Cannot open", shown);
    const std::string problem = private_object_problem(h, true);
    ::CloseHandle(h);
    if (!problem.empty())
        throw std::runtime_error("Refusing to use " + shown + ": " + problem + "; it must be a folder that only this user can access");
}

} // namespace

std::string load_or_create_token(const std::string& file)
{
    const std::wstring wfile = boost::nowide::widen(file);
    const auto         slash = wfile.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 0 && wfile[slash - 1] != L':')
        make_private_dir(wfile.substr(0, slash), boost::nowide::narrow(wfile.substr(0, slash)));

    // CREATE_NEW never opens an existing file or follows a link left in its place.
    win::OwnerOnly security;
    HANDLE         h = ::CreateFileW(wfile.c_str(), GENERIC_WRITE, 0, security.get(), CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        const std::string token = random_hex();
        DWORD             written = 0;
        const bool        ok = ::WriteFile(h, token.data(), static_cast<DWORD>(token.size()), &written, nullptr) && written == token.size();
        ::CloseHandle(h);
        if (!ok) {
            ::DeleteFileW(wfile.c_str());
            fail("Cannot write", file);
        }
        return token;
    }
    if (::GetLastError() != ERROR_FILE_EXISTS)
        fail("Cannot create", file);

    std::string token = read_private_file(file).value_or(std::string());
    while (!token.empty() && (token.back() == '\n' || token.back() == '\r' || token.back() == ' '))
        token.pop_back();
    if (token.size() < 32)
        throw std::runtime_error("The MCP token in " + file + " is too short; delete the file to generate a new one");
    return token;
}

std::optional<std::string> read_private_file(const std::string& file)
{
    const std::wstring wfile = boost::nowide::widen(file);
    const HANDLE       h     = ::CreateFileW(wfile.c_str(), GENERIC_READ | READ_CONTROL, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (::GetLastError() == ERROR_FILE_NOT_FOUND || ::GetLastError() == ERROR_PATH_NOT_FOUND)
            return std::nullopt;
        fail("Cannot open", file);
    }
    if (const std::string problem = private_object_problem(h, false); !problem.empty()) {
        ::CloseHandle(h);
        throw std::runtime_error("Refusing to use " + file + ": " + problem + "; it must be a file that only this user can access");
    }
    std::string text(max_private_file + 1, '\0');
    DWORD       n  = 0;
    const BOOL  ok = ::ReadFile(h, text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
    ::CloseHandle(h);
    if (!ok)
        fail("Cannot read", file);
    if (n > max_private_file)
        throw std::runtime_error(file + " is larger than " + std::to_string(max_private_file) + " bytes");
    text.resize(n);
    return text;
}

void write_private_file(const std::string& file, const std::string& content)
{
    const std::wstring wfile = boost::nowide::widen(file);
    const auto         slash = wfile.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 0 && wfile[slash - 1] != L':')
        make_private_dir(wfile.substr(0, slash), boost::nowide::narrow(wfile.substr(0, slash)));
    remove_private_file(file);
    win::OwnerOnly security;
    const HANDLE   h = ::CreateFileW(wfile.c_str(), GENERIC_WRITE, 0, security.get(), CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        fail("Cannot create", file);
    DWORD      written = 0;
    const bool ok      = ::WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr) && written == content.size();
    ::CloseHandle(h);
    if (!ok) {
        ::DeleteFileW(wfile.c_str());
        fail("Cannot write", file);
    }
}

void remove_private_file(const std::string& file)
{
    if (!::DeleteFileW(boost::nowide::widen(file).c_str()) && ::GetLastError() != ERROR_FILE_NOT_FOUND && ::GetLastError() != ERROR_PATH_NOT_FOUND)
        fail("Cannot delete", file);
}

#elif defined(__linux__) || defined(__APPLE__)

namespace {

[[noreturn]] void fail(const std::string& what, const std::string& path)
{
    throw std::runtime_error(what + " " + path + ": " + std::strerror(errno));
}

void make_private_dir(const std::string& dir)
{
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        fail("Cannot create", dir);
    // Another user who can write the folder could swap the token file between our checks.
    struct stat st{};
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 022) != 0)
        throw std::runtime_error("Refusing to use " + dir + ": it must be a folder owned by this user that others cannot write");
}

} // namespace

std::string load_or_create_token(const std::string& file)
{
    const auto slash = file.rfind('/');
    if (slash != std::string::npos && slash > 0)
        make_private_dir(file.substr(0, slash));

    int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd >= 0) {
        const std::string token = random_hex();
        const bool        ok    = ::write(fd, token.data(), token.size()) == static_cast<ssize_t>(token.size());
        ::close(fd);
        if (!ok) {
            ::unlink(file.c_str());
            fail("Cannot write", file);
        }
        return token;
    }
    if (errno != EEXIST)
        fail("Cannot create", file);

    std::string token = read_private_file(file).value_or(std::string());
    while (!token.empty() && (token.back() == '\n' || token.back() == '\r' || token.back() == ' '))
        token.pop_back();
    if (token.size() < 32)
        throw std::runtime_error("The MCP token in " + file + " is too short; delete the file to generate a new one");
    return token;
}

std::optional<std::string> read_private_file(const std::string& file)
{
    const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT)
            return std::nullopt;
        fail("Cannot open", file);
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 077) != 0) {
        ::close(fd);
        throw std::runtime_error("Refusing to use " + file + ": it must be owned by this user with mode 0600");
    }
    std::string   text(max_private_file + 1, '\0');
    const ssize_t n = ::read(fd, text.data(), text.size());
    ::close(fd);
    if (n < 0)
        fail("Cannot read", file);
    if (static_cast<std::size_t>(n) > max_private_file)
        throw std::runtime_error(file + " is larger than " + std::to_string(max_private_file) + " bytes");
    text.resize(static_cast<std::size_t>(n));
    return text;
}

void write_private_file(const std::string& file, const std::string& content)
{
    const auto slash = file.rfind('/');
    if (slash != std::string::npos && slash > 0)
        make_private_dir(file.substr(0, slash));
    remove_private_file(file);
    const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        fail("Cannot create", file);
    const bool ok = ::write(fd, content.data(), content.size()) == static_cast<ssize_t>(content.size());
    ::close(fd);
    if (!ok) {
        ::unlink(file.c_str());
        fail("Cannot write", file);
    }
}

void remove_private_file(const std::string& file)
{
    if (::unlink(file.c_str()) != 0 && errno != ENOENT)
        fail("Cannot delete", file);
}

#else

std::string load_or_create_token(const std::string&)
{
    throw std::runtime_error("The AISlicer MCP core is available on Linux, macOS and Windows only");
}

std::optional<std::string> read_private_file(const std::string&) { throw std::runtime_error("Not available on this platform"); }
void write_private_file(const std::string&, const std::string&) { throw std::runtime_error("Not available on this platform"); }
void remove_private_file(const std::string&) {}

#endif

} // namespace Slic3r::AISlicer
