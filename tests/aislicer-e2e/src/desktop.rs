// SPDX-License-Identifier: AGPL-3.0-only
//! The Windows GUI helpers: the same functions as the X11 ones in lib.rs, on the real desktop.
//! `display` is AISlicer's process id; window lookups only see that process's windows, so other
//! programs on the desktop cannot match a title. Clicks and keys are real input (SendInput).

use std::ffi::c_void;
use std::sync::Once;
use std::time::{Duration, Instant};

use windows_sys::Win32::Foundation::{HWND, LPARAM, POINT, RECT};
use windows_sys::Win32::Graphics::Gdi::{
    BI_RGB, BITMAPINFO, BITMAPINFOHEADER, BitBlt, CAPTUREBLT, ClientToScreen, CreateCompatibleBitmap, CreateCompatibleDC,
    DIB_RGB_COLORS, DeleteDC, DeleteObject, GetDC, GetDIBits, ReleaseDC, SRCCOPY, SelectObject,
};
use windows_sys::Win32::UI::HiDpi::{DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2, SetProcessDpiAwarenessContext};
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    INPUT, INPUT_KEYBOARD, INPUT_MOUSE, KEYEVENTF_KEYUP, KEYEVENTF_UNICODE, MOUSEEVENTF_ABSOLUTE, MOUSEEVENTF_LEFTDOWN,
    MOUSEEVENTF_LEFTUP, MOUSEEVENTF_MOVE, MOUSEEVENTF_VIRTUALDESK, SendInput, VK_BACK, VK_CONTROL, VK_DELETE, VK_ESCAPE,
    VK_MENU, VK_RETURN, VK_SHIFT, VK_SPACE, VK_TAB, VkKeyScanW,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GA_ROOT, GetAncestor, GetClientRect, GetForegroundWindow, GetSystemMetrics, GetWindowRect, GetWindowTextW,
    GetWindowThreadProcessId, IsWindowVisible, SM_CXVIRTUALSCREEN, SM_CYVIRTUALSCREEN, SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN,
    SetForegroundWindow, WindowFromPoint,
};

/// Window and screen coordinates in physical pixels, the same ones SendInput and BitBlt use.
fn dpi_aware() {
    static ONCE: Once = Once::new();
    // SAFETY: no preconditions; it fails harmlessly if the awareness was set already.
    ONCE.call_once(|| unsafe {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    });
}

/// The visible top-level windows of process `pid`, with their titles.
fn windows_of(pid: u32) -> Vec<(HWND, String)> {
    unsafe extern "system" fn collect(hwnd: HWND, lparam: LPARAM) -> i32 {
        // SAFETY: `lparam` is the &mut below for the duration of EnumWindows; `buf` outlives the call.
        unsafe {
            let (pid, out) = &mut *(lparam as *mut (u32, Vec<(HWND, String)>));
            let mut owner = 0u32;
            GetWindowThreadProcessId(hwnd, &mut owner);
            if owner == *pid && IsWindowVisible(hwnd) != 0 {
                let mut buf = [0u16; 512];
                let n = GetWindowTextW(hwnd, buf.as_mut_ptr(), buf.len() as i32);
                out.push((hwnd, String::from_utf16_lossy(&buf[..n.max(0) as usize])));
            }
        }
        1
    }
    dpi_aware();
    let mut state: (u32, Vec<(HWND, String)>) = (pid, Vec::new());
    // SAFETY: the callback only touches `state`, which lives across the call.
    unsafe { EnumWindows(Some(collect), &mut state as *mut _ as LPARAM) };
    state.1
}

fn pid_of(display: &str) -> u32 {
    display.parse().unwrap_or_else(|_| panic!("on Windows the display is AISlicer's process id, not {display:?}"))
}

fn window_rect(hwnd: HWND) -> RECT {
    let mut r = RECT { left: 0, top: 0, right: 0, bottom: 0 };
    // SAFETY: `r` is a valid out-pointer.
    unsafe { GetWindowRect(hwnd, &mut r) };
    r
}

/// The centre of AISlicer's window titled `title`, once it is visible; None after `wait`.
pub fn window_centre(display: &str, title: &str, wait: Duration) -> Option<(i32, i32)> {
    let deadline = Instant::now() + wait;
    while Instant::now() < deadline {
        if let Some((hwnd, _)) = windows_of(pid_of(display)).into_iter().find(|(_, t)| t == title) {
            let r = window_rect(hwnd);
            return Some(((r.left + r.right) / 2, (r.top + r.bottom) / 2));
        }
        std::thread::sleep(Duration::from_millis(200));
    }
    None
}

/// The client area (x, y, width, height) of AISlicer's largest window whose title contains `part`.
/// The client area matches what the X11 helper reports under Xvfb, where no window manager adds a
/// frame, so offsets inside the window mean the same on both.
pub fn window_rect_containing(display: &str, part: &str) -> Option<(i32, i32, i32, i32)> {
    windows_of(pid_of(display))
        .into_iter()
        .filter(|(_, t)| t.contains(part))
        .map(|(hwnd, _)| {
            let mut r = RECT { left: 0, top: 0, right: 0, bottom: 0 };
            let mut origin = POINT { x: 0, y: 0 };
            // SAFETY: valid out-pointers for a window handle that was just enumerated.
            unsafe {
                GetClientRect(hwnd, &mut r);
                ClientToScreen(hwnd, &mut origin);
            }
            (origin.x, origin.y, r.right, r.bottom)
        })
        .max_by_key(|&(_, _, w, h)| w * h)
}

fn send(inputs: &[INPUT]) {
    // SAFETY: the slice holds initialised INPUT values of the declared size.
    let sent = unsafe { SendInput(inputs.len() as u32, inputs.as_ptr(), size_of::<INPUT>() as i32) };
    assert_eq!(sent as usize, inputs.len(), "SendInput was blocked (is another desktop or a UAC prompt in front?)");
}

fn mouse(x: i32, y: i32, flags: u32) -> INPUT {
    // SAFETY: GetSystemMetrics has no preconditions; INPUT is plain data, valid when zeroed.
    unsafe {
        let (vx, vy) = (GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN));
        let (vw, vh) = (GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
        let mut input: INPUT = std::mem::zeroed();
        input.r#type = INPUT_MOUSE;
        // Absolute positions are 0..65535 across the whole virtual desktop.
        input.Anonymous.mi.dx = ((x - vx) * 65535) / (vw - 1).max(1);
        input.Anonymous.mi.dy = ((y - vy) * 65535) / (vh - 1).max(1);
        input.Anonymous.mi.dwFlags = flags | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        input
    }
}

fn key(vk: u16, scan: u16, flags: u32) -> INPUT {
    // SAFETY: INPUT is plain data, valid when zeroed.
    let mut input: INPUT = unsafe { std::mem::zeroed() };
    input.r#type = INPUT_KEYBOARD;
    input.Anonymous.ki.wVk = vk;
    input.Anonymous.ki.wScan = scan;
    input.Anonymous.ki.dwFlags = flags;
    input
}

/// A left click at (x, y), as a person with a mouse gives it.
pub fn click_at(_display: &str, x: i32, y: i32) {
    dpi_aware();
    send(&[mouse(x, y, MOUSEEVENTF_MOVE)]);
    std::thread::sleep(Duration::from_millis(300));
    send(&[mouse(x, y, MOUSEEVENTF_LEFTDOWN)]);
    std::thread::sleep(Duration::from_millis(50));
    send(&[mouse(x, y, MOUSEEVENTF_LEFTUP)]);
    std::thread::sleep(Duration::from_millis(500));
}

/// The virtual key of an X keysym name the scenarios use.
fn named_key(name: &str) -> Option<u16> {
    Some(match name {
        "Return" => VK_RETURN,
        "space" => VK_SPACE,
        "Tab" => VK_TAB,
        "Escape" => VK_ESCAPE,
        "BackSpace" => VK_BACK,
        "Delete" => VK_DELETE,
        "Shift_L" | "Shift_R" => VK_SHIFT,
        "Control_L" | "Control_R" => VK_CONTROL,
        "Alt_L" | "Alt_R" => VK_MENU,
        _ => return None,
    })
}

/// The virtual key of a named key, or of a single character pressed together with a modifier.
fn chord_key(name: &str) -> u16 {
    named_key(name).unwrap_or_else(|| {
        let mut units = name.encode_utf16();
        let (Some(c), None) = (units.next(), units.next()) else { panic!("no key for {name}") };
        // SAFETY: no preconditions. The low byte is the key; -1 means none on this layout.
        let scan = unsafe { VkKeyScanW(c) };
        assert_ne!(scan, -1, "no key for {name}");
        (scan & 0xff) as u16
    })
}

/// Keyboard input as a person at the screen gives it, into the window at (x, y): that window is
/// brought to the front first, since Windows sends keys to the foreground window. `keys` are X
/// keysym names ("space", "Return"), chords ("Shift_L+Tab", "Control_L+a"), or text, which is
/// typed as Unicode so paths need no layout knowledge.
pub fn type_at(display: &str, x: i32, y: i32, keys: &[&str]) {
    dpi_aware();
    // SAFETY: plain window calls on handles Windows returned.
    unsafe {
        let root = GetAncestor(WindowFromPoint(POINT { x, y }), GA_ROOT);
        // Never type into another program, such as a window someone opened over AISlicer's.
        let mut owner = 0u32;
        GetWindowThreadProcessId(root, &mut owner);
        assert_eq!(owner, pid_of(display), "a window of another program covers ({x}, {y}); nobody may use the PC during a suite");
        if GetForegroundWindow() != root {
            // Windows lets the process that sent the last input choose the foreground window.
            send(&[key(VK_MENU, 0, 0), key(VK_MENU, 0, KEYEVENTF_KEYUP)]);
            SetForegroundWindow(root);
        }
        if GetForegroundWindow() != root {
            let r = window_rect(root);
            click_at("", (r.left + r.right) / 2, r.top + 10); // its title bar
        }
        assert_eq!(GetForegroundWindow(), root, "cannot bring the window at ({x}, {y}) to the front");
    }
    std::thread::sleep(Duration::from_millis(300));
    for chord in keys {
        if let Some(vk) = named_key(chord) {
            send(&[key(vk, 0, 0), key(vk, 0, KEYEVENTF_KEYUP)]);
        } else if chord.len() > 1 && chord.contains('+') {
            let codes: Vec<u16> = chord.split('+').map(chord_key).collect();
            let mut inputs: Vec<INPUT> = codes.iter().map(|&vk| key(vk, 0, 0)).collect();
            inputs.extend(codes.iter().rev().map(|&vk| key(vk, 0, KEYEVENTF_KEYUP)));
            send(&inputs);
        } else {
            for u in chord.encode_utf16() {
                send(&[key(0, u, KEYEVENTF_UNICODE), key(0, u, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP)]);
            }
        }
        std::thread::sleep(Duration::from_millis(if chord.chars().count() == 1 { 30 } else { 300 }));
    }
}

/// The keys that type `text`: each character on its own, typed as Unicode by `type_at`.
pub fn keys_for(text: &str) -> Vec<String> {
    text.chars().map(String::from).collect()
}

/// The whole virtual desktop as (width, height, RGB bytes), for looking at a failed GUI step.
pub fn grab_screen(_display: &str) -> (u32, u32, Vec<u8>) {
    dpi_aware();
    // SAFETY: every GDI object is freed before returning; `bgra` holds w * h pixels.
    unsafe {
        let (x, y) = (GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN));
        let (w, h) = (GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
        let screen = GetDC(std::ptr::null_mut());
        let mem = CreateCompatibleDC(screen);
        let bitmap = CreateCompatibleBitmap(screen, w, h);
        let old = SelectObject(mem, bitmap);
        let copied = BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT) != 0;
        SelectObject(mem, old);
        let mut info: BITMAPINFO = std::mem::zeroed();
        info.bmiHeader.biSize = size_of::<BITMAPINFOHEADER>() as u32;
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h; // top-down rows
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        let mut bgra = vec![0u8; (w * h * 4) as usize];
        let rows = GetDIBits(mem, bitmap, 0, h as u32, bgra.as_mut_ptr().cast::<c_void>(), &mut info, DIB_RGB_COLORS);
        DeleteObject(bitmap);
        DeleteDC(mem);
        ReleaseDC(std::ptr::null_mut(), screen);
        assert!(copied && rows == h, "screen capture failed");
        let rgb = bgra.as_chunks::<4>().0.iter().flat_map(|p| [p[2], p[1], p[0]]).collect();
        (w as u32, h as u32, rgb)
    }
}
