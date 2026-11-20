// SPDX-License-Identifier: AGPL-3.0-only
#include "PathPolicy.hpp"

#include "Registry.hpp"

#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>

#include <boost/filesystem/path.hpp>
#include <cstdlib>
#include <string>

namespace fs = boost::filesystem;

namespace Slic3r::AISlicer {

namespace {

fs::path expand(const PathPolicy& policy, const std::string& path)
{
    if (path.rfind("~/", 0) == 0)
        return policy.home / path.substr(2);
    fs::path p(path);
    if (!p.is_absolute())
        throw ToolError("INVALID_ARGUMENT", "The path \"" + path + "\" is not absolute; use an absolute path or one starting with ~/");
    return p;
}

// `resolved` has no symlinks or dot segments left.
void require_allowed(const PathPolicy& policy, const fs::path& resolved, const std::string& original)
{
    boost::system::error_code ec;
    fs::path home = fs::canonical(policy.home, ec);
    if (ec)
        home = policy.home.lexically_normal();
    const fs::path rel = resolved.lexically_relative(home);
    bool allowed = !rel.empty() && rel != "." && *rel.begin() != "..";
    for (const fs::path& part : rel)
        if (allowed && part.string().front() == '.')
            allowed = false;
    if (!allowed)
        throw ToolError("PERMISSION_DENIED", "The path \"" + original + "\" is outside the folders AISlicer lets an agent use: " +
                                                 home.string() + " without its hidden (dot) folders");
    if (!policy.data_dir.empty()) {
        const fs::path data   = fs::weakly_canonical(policy.data_dir);
        const fs::path inside = resolved.lexically_relative(data);
        if (!inside.empty() && *inside.begin() != "..")
            throw ToolError("PERMISSION_DENIED", "The path \"" + original + "\" is inside AISlicer's data folder " +
                                                     data.string() + ", which an agent may not use");
    }
}

} // namespace

PathPolicy default_path_policy(const std::string& data_dir)
{
    const char* home = std::getenv("HOME");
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
    return resolved;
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
    return resolved;
}

} // namespace Slic3r::AISlicer
