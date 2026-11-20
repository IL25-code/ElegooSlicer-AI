// SPDX-License-Identifier: AGPL-3.0-only
#include "Token.hpp"

#include <openssl/rand.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <string>

#if defined(__linux__) || defined(__APPLE__)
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

#if defined(__linux__) || defined(__APPLE__)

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

std::string random_hex()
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

    fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        fail("Cannot open", file);
    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_uid != ::getuid() || (st.st_mode & 077) != 0) {
        ::close(fd);
        throw std::runtime_error("Refusing to use " + file + ": it must be owned by this user with mode 0600");
    }
    char          buf[128];
    const ssize_t n = ::read(fd, buf, sizeof buf);
    ::close(fd);
    std::string token(buf, n > 0 ? static_cast<std::size_t>(n) : 0);
    while (!token.empty() && (token.back() == '\n' || token.back() == '\r' || token.back() == ' '))
        token.pop_back();
    if (token.size() < 32)
        throw std::runtime_error("The MCP token in " + file + " is too short; delete the file to generate a new one");
    return token;
}

#else

std::string load_or_create_token(const std::string&)
{
    throw std::runtime_error("The AISlicer MCP core is available on Linux and macOS only");
}

#endif

} // namespace Slic3r::AISlicer
