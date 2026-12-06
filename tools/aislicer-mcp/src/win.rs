// SPDX-License-Identifier: AGPL-3.0-only
//! Windows stand-ins for the Unix uid and mode checks (docs/plan/02-architecture.md §6): whether a
//! process runs as this user, and whether a file is closed to every other account.

use std::ffi::c_void;
use std::ptr::null_mut;
use std::sync::OnceLock;

use windows_sys::Win32::Foundation::{CloseHandle, HANDLE, LocalFree};
use windows_sys::Win32::Security::Authorization::{GetSecurityInfo, SE_OBJECT_TYPE};
use windows_sys::Win32::Security::{
    ACCESS_ALLOWED_ACE, ACE_HEADER, ACL, DACL_SECURITY_INFORMATION, EqualSid, GetAce, GetTokenInformation, IsValidSid,
    OWNER_SECURITY_INFORMATION, PSECURITY_DESCRIPTOR, PSID, TOKEN_QUERY, TOKEN_USER, TokenUser,
};
use windows_sys::Win32::System::Threading::{GetCurrentProcess, OpenProcess, OpenProcessToken, PROCESS_QUERY_LIMITED_INFORMATION};

// ACE types from winnt.h.
const ACCESS_ALLOWED_ACE_TYPE: u8 = 0;
const ACCESS_DENIED_ACE_TYPE: u8 = 1;
const ACCESS_DENIED_OBJECT_ACE_TYPE: u8 = 6;

/// The user SID of `process` as raw bytes, None when its token cannot be read.
fn process_user_sid(process: HANDLE) -> Option<Vec<u8>> {
    let mut token: HANDLE = null_mut();
    // SAFETY: every out-pointer is valid for the call; the token handle is closed before returning,
    // and the buffer is u64-aligned for the TOKEN_USER it receives.
    unsafe {
        if OpenProcessToken(process, TOKEN_QUERY, &mut token) == 0 {
            return None;
        }
        let mut size = 0u32;
        GetTokenInformation(token, TokenUser, null_mut(), 0, &mut size);
        let mut buf = vec![0u64; (size as usize).div_ceil(8)];
        let ok = size != 0 && GetTokenInformation(token, TokenUser, buf.as_mut_ptr().cast(), size, &mut size) != 0;
        CloseHandle(token);
        if !ok {
            return None;
        }
        let sid = (*buf.as_ptr().cast::<TOKEN_USER>()).User.Sid;
        let len = windows_sys::Win32::Security::GetLengthSid(sid) as usize;
        Some(std::slice::from_raw_parts(sid.cast::<u8>(), len).to_vec())
    }
}

fn own_sid() -> Option<&'static [u8]> {
    static SID: OnceLock<Option<Vec<u8>>> = OnceLock::new();
    // SAFETY: GetCurrentProcess returns a pseudo handle that needs no closing.
    SID.get_or_init(|| process_user_sid(unsafe { GetCurrentProcess() })).as_deref()
}

fn is_own_sid(sid: PSID) -> bool {
    // SAFETY: `sid` is checked with IsValidSid before EqualSid reads it; `me` outlives the call.
    own_sid().is_some_and(|me| unsafe { !sid.is_null() && IsValidSid(sid) != 0 && EqualSid(sid, me.as_ptr() as PSID) != 0 })
}

/// This user's SID as text ("S-1-5-21-..."), which makes the default pipe name per user.
pub fn current_user_sid() -> Option<String> {
    use windows_sys::Win32::Security::Authorization::ConvertSidToStringSidW;
    let me = own_sid()?;
    let mut text: windows_sys::core::PWSTR = null_mut();
    // SAFETY: `me` is a valid SID; the returned string is NUL-terminated and freed with LocalFree.
    unsafe {
        if ConvertSidToStringSidW(me.as_ptr() as PSID, &mut text) == 0 {
            return None;
        }
        let len = (0..).take_while(|&i| *text.add(i) != 0).count();
        let sid = String::from_utf16_lossy(std::slice::from_raw_parts(text, len));
        LocalFree(text.cast());
        Some(sid)
    }
}

/// True when process `pid` runs as the user this process runs as. A process that cannot be opened
/// or whose token cannot be read counts as another user.
pub fn process_is_current_user(pid: u32) -> bool {
    // SAFETY: the handle is checked and closed.
    unsafe {
        let process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if process.is_null() {
            return false;
        }
        let sid = process_user_sid(process);
        CloseHandle(process);
        sid.is_some_and(|mut s| is_own_sid(s.as_mut_ptr().cast()))
    }
}

/// None when the object behind `handle` belongs to this user and no entry of its access list grants
/// anything to another account; otherwise why not.
pub fn owner_only_problem(handle: HANDLE, kind: SE_OBJECT_TYPE) -> Option<&'static str> {
    let mut owner: PSID = null_mut();
    let mut dacl: *mut ACL = null_mut();
    let mut sd: PSECURITY_DESCRIPTOR = null_mut();
    // SAFETY: the out-pointers are valid; `owner` and `dacl` point into `sd`, which is freed last.
    unsafe {
        let info = OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
        if GetSecurityInfo(handle, kind, info, &mut owner, null_mut(), &mut dacl, null_mut(), &mut sd) != 0 {
            return Some("its security descriptor cannot be read");
        }
        let problem = (|| {
            if !is_own_sid(owner) {
                return Some("it belongs to another user");
            }
            if dacl.is_null() {
                return Some("it has no access list, so every account can open it");
            }
            for i in 0..u32::from((*dacl).AceCount) {
                let mut ace: *mut c_void = null_mut();
                if GetAce(dacl, i, &mut ace) == 0 {
                    return Some("its access list cannot be read");
                }
                let kind = (*ace.cast::<ACE_HEADER>()).AceType;
                if kind == ACCESS_DENIED_ACE_TYPE || kind == ACCESS_DENIED_OBJECT_ACE_TYPE {
                    continue; // a denial only takes access away
                }
                let sid = std::ptr::addr_of_mut!((*ace.cast::<ACCESS_ALLOWED_ACE>()).SidStart).cast::<c_void>();
                if kind != ACCESS_ALLOWED_ACE_TYPE || !is_own_sid(sid) {
                    return Some("its access list grants access to another account");
                }
            }
            None
        })();
        LocalFree(sd);
        problem
    }
}
