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

/// Why the AI-app configs of this process's user should not be touched, if they should not: this
/// process runs as another account than the one signed in to this session (an installer elevated
/// over the shoulder with an administrator's account would otherwise edit the administrator's apps).
pub fn other_user_than_signed_in() -> Option<String> {
    use windows_sys::Win32::System::RemoteDesktop::{
        WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSFreeMemory, WTSQuerySessionInformationW, WTSUserName,
    };
    use windows_sys::Win32::System::WindowsProgramming::GetUserNameW;
    // SAFETY: out-pointers are valid; the WTS buffer is NUL-terminated and freed with WTSFreeMemory,
    // the name buffer is 257 wide chars (UNLEN + 1).
    let (signed_in, me) = unsafe {
        let mut buf: windows_sys::core::PWSTR = null_mut();
        let mut bytes = 0u32;
        let signed_in = if WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSUserName, &mut buf, &mut bytes) != 0 {
            let len = (0..).take_while(|&i| *buf.add(i) != 0).count();
            let name = String::from_utf16_lossy(std::slice::from_raw_parts(buf, len));
            WTSFreeMemory(buf.cast());
            name
        } else {
            String::new()
        };
        let mut name = [0u16; 257];
        let mut len = name.len() as u32;
        let me = if GetUserNameW(name.as_mut_ptr(), &mut len) != 0 {
            String::from_utf16_lossy(&name[..(len as usize).saturating_sub(1)])
        } else {
            String::new()
        };
        (signed_in, me)
    };
    if signed_in.is_empty() || me.is_empty() {
        return Some("cannot tell which user is signed in".into());
    }
    (!signed_in.eq_ignore_ascii_case(&me))
        .then(|| format!("this runs as {me}, but {signed_in} is signed in; add the apps from {signed_in}'s account"))
}

/// True when some app (Claude Desktop) opens .mcpb files.
pub fn mcpb_registered() -> bool {
    use windows_sys::Win32::System::Registry::{HKEY, HKEY_CLASSES_ROOT, KEY_READ, RegCloseKey, RegOpenKeyExW};
    let name: Vec<u16> = ".mcpb\0".encode_utf16().collect();
    let mut key: HKEY = null_mut();
    // SAFETY: `name` is NUL-terminated; the key is closed when opened.
    unsafe {
        let found = RegOpenKeyExW(HKEY_CLASSES_ROOT, name.as_ptr(), 0, KEY_READ, &mut key) == 0;
        if found {
            RegCloseKey(key);
        }
        found
    }
}

/// Opens the .mcpb with its app through Explorer, so the app starts as the signed-in user and not
/// elevated like the installer.
pub fn open_mcpb(file: &std::path::Path) -> Result<String, String> {
    if !file.is_file() {
        return Err(format!("{} not found", file.display()));
    }
    if !mcpb_registered() {
        return Err("no app opens .mcpb files (Claude Desktop with extensions)".into());
    }
    let windir = std::env::var_os("WINDIR").unwrap_or_else(|| r"C:\Windows".into());
    std::process::Command::new(std::path::Path::new(&windir).join("explorer.exe"))
        .arg(file)
        .spawn()
        .map_err(|e| format!("cannot open {}: {e}", file.display()))?;
    Ok(format!("Claude Desktop: opened {}; click Install there", file.display()))
}
