// SPDX-License-Identifier: AGPL-3.0-only
// Windows stand-ins for the Unix owner, mode and peer-UID checks of the MCP core
// (docs/plan/02-architecture.md §6): the current user's SID, owner-only security descriptors, and
// the check that a file, folder or pipe is closed to every other account. Empty on other systems.
#pragma once

#ifdef _WIN32

#include <windows.h>
#include <accctrl.h> // SE_OBJECT_TYPE

#include <memory>
#include <string>

namespace Slic3r::AISlicer::win {

// The SID of the user this process runs as, as text ("S-1-5-21-...").
std::wstring current_user_sid();

// True when process `pid` runs as the user this process runs as. False when the process cannot be
// opened or its token read, so an unknown peer counts as another user.
bool process_is_current_user(DWORD pid);

// Security attributes that make the current user the owner and give that user, and nobody else,
// full access, without inheriting anything from the parent. `container` adds inheritance to files
// and folders created inside a folder.
class OwnerOnly
{
public:
    explicit OwnerOnly(bool container = false);
    SECURITY_ATTRIBUTES* get() { return &m_sa; }

private:
    std::unique_ptr<void, decltype(&::LocalFree)> m_sd{nullptr, &::LocalFree};
    SECURITY_ATTRIBUTES                          m_sa{};
};

// Empty when the object behind `handle` belongs to the current user and no entry of its access list
// grants anything to another account; otherwise why not, for an error message.
std::string owner_only_problem(HANDLE handle, SE_OBJECT_TYPE type);

} // namespace Slic3r::AISlicer::win

#endif
