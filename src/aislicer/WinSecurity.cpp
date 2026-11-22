// SPDX-License-Identifier: AGPL-3.0-only
#include "WinSecurity.hpp"

#ifdef _WIN32

#include <aclapi.h>
#include <sddl.h>

#include <stdexcept>
#include <vector>

namespace Slic3r::AISlicer::win {

namespace {

// The user SID of `process`, empty when its token cannot be read.
std::vector<unsigned char> process_user_sid(HANDLE process)
{
    HANDLE token = nullptr;
    if (!::OpenProcessToken(process, TOKEN_QUERY, &token))
        return {};
    std::vector<unsigned char> sid;
    DWORD                      size = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buf(size);
    if (size != 0 && ::GetTokenInformation(token, TokenUser, buf.data(), size, &size)) {
        PSID user = reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid;
        sid.resize(::GetLengthSid(user));
        if (!::CopySid(static_cast<DWORD>(sid.size()), sid.data(), user))
            sid.clear();
    }
    ::CloseHandle(token);
    return sid;
}

const std::vector<unsigned char>& own_sid()
{
    static const std::vector<unsigned char> sid = [] {
        auto s = process_user_sid(::GetCurrentProcess());
        if (s.empty())
            throw std::runtime_error("Cannot read the user of this process");
        return s;
    }();
    return sid;
}

bool is_own_sid(PSID sid)
{
    return sid != nullptr && ::IsValidSid(sid) && ::EqualSid(sid, const_cast<unsigned char*>(own_sid().data()));
}

} // namespace

std::wstring current_user_sid()
{
    LPWSTR text = nullptr;
    if (!::ConvertSidToStringSidW(const_cast<unsigned char*>(own_sid().data()), &text))
        throw std::runtime_error("Cannot format the user SID of this process");
    std::wstring out(text);
    ::LocalFree(text);
    return out;
}

bool process_is_current_user(DWORD pid)
{
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr)
        return false;
    std::vector<unsigned char> sid = process_user_sid(process);
    ::CloseHandle(process);
    return !sid.empty() && is_own_sid(sid.data());
}

OwnerOnly::OwnerOnly(bool container)
{
    // P: protected, nothing inherited from the parent. GA: generic all, for this user only.
    const std::wstring sid  = current_user_sid();
    const std::wstring sddl = L"O:" + sid + L"D:P(A;" + (container ? L"OICI" : L"") + L";GA;;;" + sid + L")";
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr))
        throw std::runtime_error("Cannot build an owner-only security descriptor");
    m_sd.reset(sd);
    m_sa.nLength              = sizeof m_sa;
    m_sa.lpSecurityDescriptor = sd;
    m_sa.bInheritHandle       = FALSE;
}

std::string owner_only_problem(HANDLE handle, SE_OBJECT_TYPE type)
{
    PSID                 owner = nullptr;
    PACL                 dacl  = nullptr;
    PSECURITY_DESCRIPTOR sd    = nullptr;
    if (::GetSecurityInfo(handle, type, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr, &dacl, nullptr, &sd) !=
        ERROR_SUCCESS)
        return "its security descriptor cannot be read";
    std::unique_ptr<void, decltype(&::LocalFree)> guard(sd, &::LocalFree);
    if (!is_own_sid(owner))
        return "it belongs to another user";
    if (dacl == nullptr)
        return "it has no access list, so every account can open it";
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void* ace = nullptr;
        if (!::GetAce(dacl, i, &ace))
            return "its access list cannot be read";
        const BYTE kind = static_cast<ACE_HEADER*>(ace)->AceType;
        if (kind == ACCESS_DENIED_ACE_TYPE || kind == ACCESS_DENIED_OBJECT_ACE_TYPE)
            continue; // a denial only takes access away
        if (kind != ACCESS_ALLOWED_ACE_TYPE || !is_own_sid(&static_cast<ACCESS_ALLOWED_ACE*>(ace)->SidStart))
            return "its access list grants access to another account";
    }
    return {};
}

} // namespace Slic3r::AISlicer::win

#endif
