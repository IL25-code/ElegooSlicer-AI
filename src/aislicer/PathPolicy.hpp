// SPDX-License-Identifier: AGPL-3.0-only
// Which files a tool may read or write (docs/plan/02-architecture.md §6, "Filesystem").
#pragma once

#include <boost/filesystem/path.hpp>

#include <string>

namespace Slic3r::AISlicer {

// Tools may touch files under `home`, except below a dot-directory of it (~/.config, ~/.ssh) and
// inside `data_dir`, which holds the MCP token, the app config and the user's presets wherever it
// lives (--datadir, macOS Application Support). Paths are resolved through symlinks before the check.
struct PathPolicy
{
    boost::filesystem::path home;
    boost::filesystem::path data_dir; // empty: no data-dir exclusion
};

// The policy for the running user: $HOME, excluding AISlicer's `data_dir`.
PathPolicy default_path_policy(const std::string& data_dir);

// An absolute path or one starting with "~/" that names an existing regular file the policy allows.
// Throws ToolError: INVALID_ARGUMENT (not absolute), NOT_FOUND, PERMISSION_DENIED.
boost::filesystem::path check_read_path(const PathPolicy& policy, const std::string& path);

// The same for a file to be written. The parent directories are created when missing. An existing
// file needs `overwrite`, else PRECONDITION_FAILED.
boost::filesystem::path check_write_path(const PathPolicy& policy, const std::string& path, bool overwrite);

} // namespace Slic3r::AISlicer
