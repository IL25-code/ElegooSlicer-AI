// SPDX-License-Identifier: AGPL-3.0-only
// The shared secret the adapter presents in rpc.hello (docs/plan/02-architecture.md §6).
#pragma once

#include <cstddef>
#include <optional>
#include <string>

namespace Slic3r::AISlicer {

// Returns the token stored in `file`, creating it (256 random bits as 64 hex characters, mode
// 0600, created with O_EXCL so it is never readable by others) when it does not exist. The parent
// directory is created with mode 0700. Throws std::runtime_error on any failure, including an
// existing file that group or others can access. On Windows the file and folder get an access list
// that names this user only, an existing one must be owned by this user with no entry for anyone
// else, and links and junctions are refused instead of followed.
std::string load_or_create_token(const std::string& file);

// Small files only this user can access, checked as the token file is. The largest one read:
constexpr std::size_t max_private_file = 64 * 1024;
// The content of `file`, or nullopt when it does not exist. Throws std::runtime_error when others can
// access it, it is a link, or it is larger than max_private_file.
std::optional<std::string> read_private_file(const std::string& file);
// Replaces `file` with `content`, created as the token file is (owner-only file and folder).
void write_private_file(const std::string& file, const std::string& content);
// Deletes `file`; nothing when it does not exist.
void remove_private_file(const std::string& file);

// Constant-time comparison: the time taken does not depend on where the strings differ.
bool tokens_equal(const std::string& a, const std::string& b);

} // namespace Slic3r::AISlicer
