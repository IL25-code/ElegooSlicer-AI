// SPDX-License-Identifier: AGPL-3.0-only
//! End-to-end tests of AISlicer through `aislicer-mcp`; the scenarios are in `tests/`.
//!
//! What every scenario shares: a seeded data dir, Xvfb, the real AISlicer with its MCP core on a
//! Unix socket, and a minimal MCP client over the adapter's stdio. Each scenario keys its folders on
//! its own name, so scenarios in different test files can run at once.
//!
//! On Windows there is no Xvfb: AISlicer runs on the real desktop with its core on a named pipe,
//! and the GUI helpers (window lookup, clicks, keys, screen capture) use Win32 instead of X11. The
//! `display` they take is then AISlicer's process id, which scopes window lookups to its windows.
//! The desktop must be left alone while a suite runs, since the clicks and keys are real input.

use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStdin, ChildStdout, Command, Stdio};
use std::time::{Duration, Instant};

use base64::Engine;
use serde_json::{Value, json};

#[cfg(windows)]
mod desktop;
#[cfg(windows)]
pub use desktop::{click_at, grab_screen, keys_for, type_at, window_centre, window_rect_containing};

pub fn repo() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..").canonicalize().unwrap()
}

pub fn artifacts() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join(".artifacts")
}

pub fn env_path(var: &str, default: &str) -> PathBuf {
    std::env::var_os(var).map(PathBuf::from).unwrap_or_else(|| repo().join(default))
}

/// Stops the child when dropped, so a failed assertion does not leave AISlicer or Xvfb running.
pub struct Guard(pub Child, pub &'static str);

impl Drop for Guard {
    // No SIGTERM on Windows: the pipe goes away with the process, and AISlicer's log flushes every
    // record, so stopping it outright loses nothing a test reads.
    #[cfg(windows)]
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }

    #[cfg(unix)]
    fn drop(&mut self) {
        // SIGTERM first, so AISlicer stops its MCP service and removes the socket.
        let _ = Command::new("kill").arg(self.0.id().to_string()).status();
        let deadline = Instant::now() + Duration::from_secs(30);
        while Instant::now() < deadline {
            if let Ok(Some(_)) = self.0.try_wait() {
                return;
            }
            std::thread::sleep(Duration::from_millis(200));
        }
        eprintln!("{} did not exit on SIGTERM", self.1);
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

/// Removes a folder when dropped.
struct TempDir(PathBuf);

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

pub fn write_json(path: &Path, value: &Value) {
    fs::create_dir_all(path.parent().unwrap()).unwrap();
    fs::write(path, serde_json::to_string_pretty(value).unwrap()).unwrap();
}

pub fn copy_dir(from: &Path, to: &Path) {
    fs::create_dir_all(to).unwrap();
    for entry in fs::read_dir(from).unwrap() {
        let entry = entry.unwrap();
        let target = to.join(entry.file_name());
        if entry.file_type().unwrap().is_dir() {
            copy_dir(&entry.path(), &target);
        } else {
            fs::copy(entry.path(), target).unwrap();
        }
    }
}

/// Cubes of `size` mm as ASCII STL, one shell at each x offset.
pub fn cubes_stl(size: u32, offsets: &[u32]) -> String {
    let mut s = String::from("solid cubes\n");
    for &dx in offsets {
        let v: Vec<[u32; 3]> = (0..8u32).map(|i| [dx + size * (i & 1), size * ((i >> 1) & 1), size * (i >> 2)]).collect();
        for [a, b, c, d] in [[0, 2, 3, 1], [4, 5, 7, 6], [0, 1, 5, 4], [2, 6, 7, 3], [0, 4, 6, 2], [1, 3, 7, 5]] {
            for tri in [[a, b, c], [a, c, d]] {
                s += "facet normal 0 0 0\nouter loop\n";
                for p in tri {
                    s += &format!("vertex {} {} {}\n", v[p][0], v[p][1], v[p][2]);
                }
                s += "endloop\nendfacet\n";
            }
        }
    }
    s + "endsolid cubes\n"
}

/// A 20 mm cube as ASCII STL.
pub fn cube_stl() -> String {
    cubes_stl(20, &[0])
}

/// A user preset that inherits nothing, so the GUI and the CLI oracle slice with exactly its values
/// and the defaults.
pub fn user_preset(extra: Value) -> Value {
    let mut v = json!({"from": "User", "inherits": "", "version": "2.6.0.0"});
    v.as_object_mut().unwrap().extend(extra.as_object().unwrap().clone());
    v
}

/// The presets every scenario selects. Relative extrusion needs `G92 E0` at layer change.
pub fn presets() -> [(&'static str, Value); 3] {
    [
        ("machine", user_preset(json!({"type": "machine", "name": "E2E Printer", "printer_technology": "FFF",
            "printable_area": ["0x0", "220x0", "220x220", "0x220"], "printable_height": "250",
            "nozzle_diameter": ["0.4"], "gcode_flavor": "marlin2", "layer_change_gcode": "G92 E0"}))),
        ("process", user_preset(json!({"type": "process", "name": "E2E Process", "layer_height": "0.2",
            "initial_layer_print_height": "0.2", "sparse_infill_density": "20%", "compatible_printers": []}))),
        ("filament", user_preset(json!({"type": "filament", "name": "E2E Filament", "filament_type": ["PLA"],
            "compatible_printers": []}))),
    ]
}

#[derive(Clone)]
pub struct Run {
    pub dir: PathBuf,
    pub home: PathBuf,
    pub data: PathBuf,
}

/// A fresh home with the cube and a data dir with the presets selected, plus `extra` user presets
/// as (kind, preset). An existing AISlicer.conf and a non-default printer keep the configuration
/// wizard away (GUI_App::config_wizard_startup).
pub fn seed(dir: &Path, extra: &[(&str, Value)]) -> Run {
    let _ = fs::remove_dir_all(dir);
    let run = Run { dir: dir.into(), home: dir.join("home"), data: dir.join("data") };
    fs::create_dir_all(run.home.join("models")).unwrap();
    fs::write(run.home.join("models/cube.stl"), cube_stl()).unwrap();
    let base = presets();
    for (kind, preset) in base.iter().map(|(k, p)| (*k, p)).chain(extra.iter().map(|(k, p)| (*k, p))) {
        let name = preset["name"].as_str().unwrap().to_owned();
        write_json(&run.data.join(format!("user/default/{kind}/{name}.json")), preset);
    }
    write_json(&run.data.join("AISlicer.conf"), &json!({
        "app": {"language": "en_US", "show_splash_screen": false, "show_daily_tips": false,
                "preset_bundle_auto_update": false, "sync_user_preset": false, "privacy_version": "00.00.00.00",
                // The undo stack logs the name of each snapshot at debug level.
                "log_severity_level": "debug"},
        "presets": {"machine": "E2E Printer", "process": "E2E Process", "filament": "E2E Filament",
                    "filaments": ["E2E Filament"]},
        "orca_presets": [{"machine": "E2E Printer", "process": "E2E Process", "filament": "E2E Filament"}]
    }));
    // AISlicer copies its vendor profiles on a first start, which takes minutes; reuse an earlier copy.
    let cache = artifacts().join("system_cache");
    if cache.is_dir() {
        copy_dir(&cache, &run.data.join("system"));
    }
    run
}

/// A minimal MCP client over the adapter's stdio. Notifications that arrive while it waits for a
/// response are kept in `notifications`.
pub struct Mcp {
    stdin: ChildStdin,
    stdout: BufReader<ChildStdout>,
    next_id: u64,
    pub notifications: Vec<Value>,
    _child: Guard,
}

pub struct CallResult {
    pub body: Value,
    pub is_error: bool,
    pub images: Vec<Vec<u8>>,
}

impl Mcp {
    pub fn start(adapter: &Path, socket: &Path, token: &Path) -> Mcp {
        let mut child = Command::new(adapter)
            .env("AISLICER_SOCKET", socket)
            .env("AISLICER_TOKEN_FILE", token)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .expect("start aislicer-mcp");
        let stdin = child.stdin.take().unwrap();
        let stdout = BufReader::new(child.stdout.take().unwrap());
        let mut mcp = Mcp { stdin, stdout, next_id: 0, notifications: Vec::new(), _child: Guard(child, "aislicer-mcp") };
        mcp.request("initialize", json!({"protocolVersion": "2025-06-18", "capabilities": {},
                                          "clientInfo": {"name": "aislicer-e2e", "version": "0"}}));
        mcp.send(json!({"jsonrpc": "2.0", "method": "notifications/initialized"}));
        mcp
    }

    pub fn send(&mut self, msg: Value) {
        writeln!(self.stdin, "{msg}").unwrap();
        self.stdin.flush().unwrap();
    }

    pub fn request(&mut self, method: &str, params: Value) -> Value {
        self.next_id += 1;
        let id = self.next_id;
        self.send(json!({"jsonrpc": "2.0", "id": id, "method": method, "params": params}));
        let mut line = String::new();
        loop {
            line.clear();
            assert!(self.stdout.read_line(&mut line).unwrap() > 0, "aislicer-mcp closed stdout");
            let msg: Value = serde_json::from_str(&line).unwrap();
            if msg["id"] == id {
                assert!(msg.get("error").is_none(), "{method}: protocol error {}", msg["error"]);
                return msg["result"].clone();
            }
            if msg.get("id").is_none() {
                self.notifications.push(msg);
            }
        }
    }

    pub fn call(&mut self, tool: &str, args: Value) -> CallResult {
        let started = Instant::now();
        let res = self.request("tools/call", json!({"name": tool, "arguments": args}));
        let mut body = res["structuredContent"].clone();
        let mut images = Vec::new();
        for c in res["content"].as_array().unwrap() {
            match c["type"].as_str() {
                Some("text") if body.is_null() => {
                    let text = c["text"].as_str().unwrap();
                    body = serde_json::from_str(text).unwrap_or_else(|_| json!(text));
                }
                Some("image") => {
                    assert_eq!(c["mimeType"], "image/png", "{tool}: image type");
                    images.push(base64::engine::general_purpose::STANDARD.decode(c["data"].as_str().unwrap()).unwrap());
                }
                _ => {}
            }
        }
        let is_error = res["isError"].as_bool().unwrap_or(false);
        let text: String = body.to_string().chars().take(300).collect();
        println!("{tool} {:.1}s error={is_error} {text}", started.elapsed().as_secs_f64());
        CallResult { body, is_error, images }
    }

    pub fn ok(&mut self, tool: &str, args: Value) -> CallResult {
        let r = self.call(tool, args);
        assert!(!r.is_error, "{tool} failed: {}", r.body);
        r
    }

    /// The `aislicer_code` of a call that must fail.
    pub fn err(&mut self, tool: &str, args: Value) -> Value {
        let r = self.call(tool, args);
        assert!(r.is_error, "{tool} should have failed: {}", r.body);
        r.body["aislicer_code"].clone()
    }
}

/// Starts Xvfb on a display it picks itself and returns it once Xvfb accepts clients. Choosing a
/// free display here instead races with other Xvfb instances started on this machine meanwhile.
#[cfg(unix)]
pub fn start_xvfb() -> (Guard, String) {
    let mut child = Command::new("Xvfb").args(["-displayfd", "1", "-screen", "0", "1920x1080x24"])
        .stdout(Stdio::piped()).stderr(Stdio::null()).spawn().expect("start Xvfb");
    let mut line = String::new();
    BufReader::new(child.stdout.take().unwrap()).read_line(&mut line).unwrap();
    let guard = Guard(child, "Xvfb");
    let n: u32 = line.trim().parse().unwrap_or_else(|_| panic!("Xvfb did not report a display: {line:?}"));
    (guard, format!(":{n}"))
}

/// The socket file appears at bind(), before listen(), so only a successful connect shows the core
/// is accepting.
#[cfg(unix)]
pub fn wait_for_socket(path: &Path, app: &mut Child) {
    let deadline = Instant::now() + Duration::from_secs(400);
    while std::os::unix::net::UnixStream::connect(path).is_err() {
        assert!(Instant::now() < deadline, "the MCP socket did not start accepting");
        assert!(app.try_wait().unwrap().is_none(), "AISlicer exited during startup");
        std::thread::sleep(Duration::from_millis(500));
    }
}

/// Opening the pipe succeeds once the core has an instance waiting. The probe is closed at once;
/// the core drops it after its hello timeout.
#[cfg(windows)]
pub fn wait_for_socket(path: &Path, app: &mut Child) {
    let deadline = Instant::now() + Duration::from_secs(400);
    while fs::OpenOptions::new().read(true).write(true).open(path).is_err() {
        assert!(Instant::now() < deadline, "the MCP pipe did not start accepting");
        assert!(app.try_wait().unwrap().is_none(), "AISlicer exited during startup");
        std::thread::sleep(Duration::from_millis(500));
    }
}

/// A file only this user can read: mode 0600, or on Windows an access list that names this user
/// only, as AISlicer's token file has.
pub fn write_private(path: &Path, content: &str) {
    fs::write(path, content).unwrap();
    #[cfg(unix)]
    fs::set_permissions(path, std::os::unix::fs::PermissionsExt::from_mode(0o600)).unwrap();
    #[cfg(windows)]
    {
        let out = Command::new("whoami").args(["/user", "/fo", "csv", "/nh"]).output().unwrap();
        let text = String::from_utf8_lossy(&out.stdout);
        let sid = text.trim().rsplit(',').next().unwrap().trim_matches('"').to_owned();
        let status = Command::new("icacls").arg(path).args(["/inheritance:r", "/grant:r", &format!("*{sid}:F")]).output().unwrap().status;
        assert!(status.success(), "icacls failed on {}", path.display());
    }
}

/// The TCP sockets process `pid` listens on, one line each (empty when it has none).
#[cfg(unix)]
pub fn tcp_listeners(pid: u32) -> Vec<String> {
    let out = Command::new("ss").arg("-ltnpH").output().expect("run ss");
    let owned = format!("pid={pid},");
    String::from_utf8_lossy(&out.stdout).lines().filter(|l| l.contains(&owned)).map(str::to_owned).collect()
}

/// The TCP sockets process `pid` listens on (IPv4 and IPv6), one line each.
#[cfg(windows)]
pub fn tcp_listeners(pid: u32) -> Vec<String> {
    // Lines end in the owning process id: "TCP 127.0.0.1:80 0.0.0.0:0 LISTENING 1234".
    let out = Command::new("netstat").arg("-ano").output().expect("run netstat");
    let pid = pid.to_string();
    String::from_utf8_lossy(&out.stdout)
        .lines()
        .filter(|l| l.contains("LISTENING") && l.split_whitespace().last() == Some(pid.as_str()))
        .map(str::to_owned)
        .collect()
}

/// A running AISlicer with an MCP client connected. Dropping it stops the client, then AISlicer,
/// then Xvfb, then removes the socket folder (fields drop in this order).
pub struct App {
    pub mcp: Mcp,
    pub app: Guard,
    _xvfb: Option<Guard>,
    _rt: TempDir,
    pub display: String,
    pub run: Run,
    pub bin: PathBuf,
    pub adapter: PathBuf,
    pub socket: PathBuf,
    pub token: PathBuf,
}

impl App {
    /// Seeds `.artifacts/<name>/` (see `seed`) and starts AISlicer on it.
    pub fn start(name: &str, extra: &[(&str, Value)]) -> App {
        App::start_with_conf(name, extra, &json!({}))
    }

    /// `start` with the top-level sections of `conf` replacing those `seed` wrote to AISlicer.conf
    /// (for example other selected presets). The vendors of the installed printer models in
    /// `conf["models"]` get their system profiles from `resources/profiles`.
    pub fn start_with_conf(name: &str, extra: &[(&str, Value)], conf: &Value) -> App {
        let exe = std::env::consts::EXE_SUFFIX;
        let bin = env_path("AISLICER_BIN", &format!("build/src/Release/orca-slicer{exe}"));
        let adapter = env_path("AISLICER_ADAPTER", &format!("tools/aislicer-mcp/target/release/aislicer-mcp{exe}"));
        assert!(bin.exists(), "AISlicer not found at {}", bin.display());
        assert!(adapter.exists(), "aislicer-mcp not found at {}; build it with cargo build --release", adapter.display());

        let run = seed(&artifacts().join(name), extra);
        if !conf.as_object().unwrap().is_empty() {
            let path = run.data.join("AISlicer.conf");
            let mut merged: Value = serde_json::from_slice(&fs::read(&path).unwrap()).unwrap();
            merged.as_object_mut().unwrap().extend(conf.as_object().unwrap().clone());
            write_json(&path, &merged);
            // The cached system profiles hold only the default vendors; add the ones `conf` installs.
            let models = conf.get("models").and_then(Value::as_array).cloned().unwrap_or_default();
            let mut vendors: Vec<&str> = models.iter().filter_map(|m| m["vendor"].as_str()).collect();
            vendors.dedup();
            for vendor in vendors {
                let profiles = repo().join("resources/profiles");
                copy_dir(&profiles.join(vendor), &run.data.join(format!("system/{vendor}")));
                fs::copy(profiles.join(format!("{vendor}.json")), run.data.join(format!("system/{vendor}.json"))).unwrap();
            }
        }
        // A socket path must stay under 108 bytes, so not under the artifacts folder.
        let rt = std::env::temp_dir().join(format!("aisl-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&rt);
        fs::create_dir_all(&rt).unwrap();
        // AISlicer refuses a socket folder that others can reach.
        #[cfg(unix)]
        fs::set_permissions(&rt, std::os::unix::fs::PermissionsExt::from_mode(0o700)).unwrap();
        let rt = TempDir(rt);
        #[cfg(unix)]
        let socket = rt.0.join("rpc.sock");
        #[cfg(windows)]
        let socket = PathBuf::from(format!(r"\\.\pipe\aisl-{name}-{}", std::process::id()));
        let token = run.data.join("aislicer/mcp_token");

        let log = fs::File::create(run.dir.join("app.log")).unwrap();
        let mut cmd = Command::new(&bin);
        cmd.arg("--datadir").arg(&run.data)
            .env("HOME", &run.home)
            .env("AISLICER_MCP", "1")
            .env("AISLICER_SOCKET", &socket)
            .env("AISLICER_TOKEN_FILE", &token)
            .stdout(log.try_clone().unwrap())
            .stderr(log);
        #[cfg(unix)]
        let xvfb = {
            let (xvfb, display) = start_xvfb();
            cmd.env("DISPLAY", &display).env("SSL_CERT_FILE", "/etc/ssl/certs/ca-certificates.crt");
            Some((xvfb, display))
        };
        #[cfg(windows)]
        let xvfb: Option<(Guard, String)> = None;
        let child = cmd.spawn().expect("start AISlicer");
        let (xvfb, display) = match xvfb {
            Some((guard, display)) => (Some(guard), display),
            None => (None, child.id().to_string()),
        };
        let mut app = Guard(child, "AISlicer");
        wait_for_socket(&socket, &mut app.0);
        let cache = artifacts().join("system_cache");
        if !cache.exists() {
            // Copied under another name first: a cache cut short by a failed run would break every later run.
            let partial = artifacts().join(format!("system_cache.{}", std::process::id()));
            let _ = fs::remove_dir_all(&partial);
            copy_dir(&run.data.join("system"), &partial);
            fs::rename(&partial, &cache).unwrap();
        }
        let mcp = Mcp::start(&adapter, &socket, &token);
        App { mcp, app, _xvfb: xvfb, _rt: rt, display, run, bin, adapter, socket, token }
    }
}

/// The centre of the window titled `title` on `display`, once it is mapped; None after `wait`.
#[cfg(unix)]
pub fn window_centre(display: &str, title: &str, wait: Duration) -> Option<(i32, i32)> {
    let deadline = Instant::now() + wait;
    while Instant::now() < deadline {
        let out = Command::new("xwininfo").args(["-name", title, "-display", display]).output().expect("run xwininfo");
        let text = String::from_utf8_lossy(&out.stdout);
        let field = |name: &str| {
            text.lines().find_map(|l| l.trim().strip_prefix(name)).and_then(|v| v.trim().parse::<i32>().ok())
        };
        if let (Some(x), Some(y), Some(w), Some(h), Some(true)) = (
            field("Absolute upper-left X:"),
            field("Absolute upper-left Y:"),
            field("Width:"),
            field("Height:"),
            text.lines().find_map(|l| l.trim().strip_prefix("Map State:")).map(|s| s.trim() == "IsViewable"),
        ) {
            return Some((x + w / 2, y + h / 2));
        }
        std::thread::sleep(Duration::from_millis(200));
    }
    None
}

/// Keyboard input through the XTest extension, as a person at the screen gives it. Without a window
/// manager the keyboard goes to the window under the pointer, so the pointer moves to (x, y) first.
/// `keys` are X keysym names such as "space" or "Return", or chords such as "Shift_L+Tab".
#[cfg(unix)]
pub fn type_at(display: &str, x: i32, y: i32, keys: &[&str]) {
    use std::ffi::{CString, c_char, c_int, c_uint, c_ulong, c_void};
    #[link(name = "X11")]
    unsafe extern "C" {
        fn XOpenDisplay(name: *const c_char) -> *mut c_void;
        fn XCloseDisplay(dpy: *mut c_void) -> c_int;
        fn XStringToKeysym(s: *const c_char) -> c_ulong;
        fn XKeysymToKeycode(dpy: *mut c_void, sym: c_ulong) -> u8;
        fn XFlush(dpy: *mut c_void) -> c_int;
    }
    #[link(name = "Xtst")]
    unsafe extern "C" {
        fn XTestFakeMotionEvent(dpy: *mut c_void, screen: c_int, x: c_int, y: c_int, delay: c_ulong) -> c_int;
        fn XTestFakeKeyEvent(dpy: *mut c_void, keycode: c_uint, is_press: c_int, delay: c_ulong) -> c_int;
    }
    let name = CString::new(display).unwrap();
    // SAFETY: the display pointer is checked and only used until XCloseDisplay; the strings outlive the calls.
    unsafe {
        let dpy = XOpenDisplay(name.as_ptr());
        assert!(!dpy.is_null(), "cannot open display {display}");
        XTestFakeMotionEvent(dpy, -1, x, y, 0);
        XFlush(dpy);
        std::thread::sleep(Duration::from_millis(500));
        for chord in keys {
            let codes: Vec<c_uint> = chord.split('+').map(|key| {
                let sym_name = CString::new(key).unwrap();
                let code = XKeysymToKeycode(dpy, XStringToKeysym(sym_name.as_ptr()));
                assert_ne!(code, 0, "no keycode for {key}");
                c_uint::from(code)
            }).collect();
            for &code in &codes {
                XTestFakeKeyEvent(dpy, code, 1, 0);
            }
            for &code in codes.iter().rev() {
                XTestFakeKeyEvent(dpy, code, 0, 0);
            }
            XFlush(dpy);
            std::thread::sleep(Duration::from_millis(300));
        }
        XCloseDisplay(dpy);
    }
}

/// A left click at (x, y) through the XTest extension, as a person with a mouse gives it.
#[cfg(unix)]
pub fn click_at(display: &str, x: i32, y: i32) {
    use std::ffi::{CString, c_char, c_int, c_uint, c_ulong, c_void};
    #[link(name = "X11")]
    unsafe extern "C" {
        fn XOpenDisplay(name: *const c_char) -> *mut c_void;
        fn XCloseDisplay(dpy: *mut c_void) -> c_int;
        fn XFlush(dpy: *mut c_void) -> c_int;
    }
    #[link(name = "Xtst")]
    unsafe extern "C" {
        fn XTestFakeMotionEvent(dpy: *mut c_void, screen: c_int, x: c_int, y: c_int, delay: c_ulong) -> c_int;
        fn XTestFakeButtonEvent(dpy: *mut c_void, button: c_uint, is_press: c_int, delay: c_ulong) -> c_int;
    }
    let name = CString::new(display).unwrap();
    // SAFETY: the display pointer is checked and only used until XCloseDisplay.
    unsafe {
        let dpy = XOpenDisplay(name.as_ptr());
        assert!(!dpy.is_null(), "cannot open display {display}");
        XTestFakeMotionEvent(dpy, -1, x, y, 0);
        XFlush(dpy);
        std::thread::sleep(Duration::from_millis(300));
        XTestFakeButtonEvent(dpy, 1, 1, 0);
        XTestFakeButtonEvent(dpy, 1, 0, 50);
        XFlush(dpy);
        XCloseDisplay(dpy);
    }
    std::thread::sleep(Duration::from_millis(500));
}

/// The (x, y, width, height) of the largest mapped window whose title contains `part`, from
/// `xwininfo -root -tree` lines such as `0x200109 "*Untitled - OrcaSlicer": ("orca-slicer" "AISlicer")  1200x800+360+140  +360+140`.
#[cfg(unix)]
pub fn window_rect_containing(display: &str, part: &str) -> Option<(i32, i32, i32, i32)> {
    let out = Command::new("xwininfo").args(["-root", "-tree", "-display", display]).output().expect("run xwininfo");
    let mut best: Option<(i32, i32, i32, i32)> = None;
    for line in String::from_utf8_lossy(&out.stdout).lines() {
        let Some(title) = line.split('"').nth(1) else { continue };
        if !title.contains(part) {
            continue;
        }
        let fields: Vec<&str> = line.split_whitespace().collect();
        let (Some(size), Some(abs)) = (fields.iter().rev().nth(1), fields.last()) else { continue };
        let num = |s: &str| s.parse::<i32>().ok();
        let wh: Vec<i32> = size.split(['x', '+', '-']).filter_map(num).collect();
        let xy: Vec<i32> = abs.split('+').filter_map(num).collect();
        if let ([w, h, ..], [x, y]) = (wh.as_slice(), xy.as_slice())
            && best.is_none_or(|b| w * h > b.2 * b.3)
        {
            best = Some((*x, *y, *w, *h));
        }
    }
    best
}

/// The X keysym names that type `text` on a US layout.
#[cfg(unix)]
pub fn keys_for(text: &str) -> Vec<String> {
    text.chars().map(|c| match c {
        '/' => "slash".into(),
        '.' => "period".into(),
        '-' => "minus".into(),
        '_' => "Shift_L+underscore".into(),
        ' ' => "space".into(),
        c if c.is_ascii_uppercase() => format!("Shift_L+{c}"),
        c if c.is_ascii_alphanumeric() => c.to_string(),
        c => panic!("no key for {c:?}"),
    }).collect()
}

/// The whole display as (width, height, RGB bytes), for looking at a failed GUI step.
#[cfg(unix)]
pub fn grab_screen(display: &str) -> (u32, u32, Vec<u8>) {
    use std::ffi::{CString, c_char, c_int, c_uint, c_ulong, c_void};
    #[repr(C)]
    struct XImage {
        width: c_int,
        height: c_int,
        // The rest of the struct is not read here; XGetPixel goes through its function table.
    }
    #[link(name = "X11")]
    unsafe extern "C" {
        fn XOpenDisplay(name: *const c_char) -> *mut c_void;
        fn XCloseDisplay(dpy: *mut c_void) -> c_int;
        fn XDefaultRootWindow(dpy: *mut c_void) -> c_ulong;
        fn XDisplayWidth(dpy: *mut c_void, screen: c_int) -> c_int;
        fn XDisplayHeight(dpy: *mut c_void, screen: c_int) -> c_int;
        fn XGetImage(dpy: *mut c_void, d: c_ulong, x: c_int, y: c_int, w: c_uint, h: c_uint, mask: c_ulong, format: c_int) -> *mut XImage;
        fn XGetPixel(image: *mut XImage, x: c_int, y: c_int) -> c_ulong;
        fn XDestroyImage(image: *mut XImage) -> c_int;
    }
    let name = CString::new(display).unwrap();
    // SAFETY: the display and image pointers are checked and freed before returning.
    unsafe {
        let dpy = XOpenDisplay(name.as_ptr());
        assert!(!dpy.is_null(), "cannot open display {display}");
        let (w, h) = (XDisplayWidth(dpy, 0), XDisplayHeight(dpy, 0));
        let image = XGetImage(dpy, XDefaultRootWindow(dpy), 0, 0, w as c_uint, h as c_uint, !0, 2 /* ZPixmap */);
        assert!(!image.is_null(), "XGetImage failed");
        let mut rgb = Vec::with_capacity((w * h * 3) as usize);
        for y in 0..h {
            for x in 0..w {
                let p = XGetPixel(image, x, y);
                rgb.extend_from_slice(&[(p >> 16) as u8, (p >> 8) as u8, p as u8]);
            }
        }
        XDestroyImage(image);
        XCloseDisplay(dpy);
        (w as u32, h as u32, rgb)
    }
}

/// AISlicer's log files, joined.
pub fn app_log(run: &Run) -> String {
    fs::read_dir(run.data.join("log")).unwrap()
        .map(|e| String::from_utf8_lossy(&fs::read(e.unwrap().path()).unwrap()).into_owned()).collect()
}
