// SPDX-License-Identifier: AGPL-3.0-only
//! The M5 scenario (docs/plan/04-roadmap.md): the printer tools against a real Moonraker with a
//! simulated Klipper printer in Docker (docs/plan/06-build-ci.md, "Moonraker container").
//!
//! The configured printer talks to Moonraker through a proxy in this test that can slow the upload
//! down, so printer.cancel_upload meets an upload that is really running. Every tool result and every
//! log file is scanned for the printers' configured secrets at the end.
//!
//! ```text
//! cargo test --release --test m5_printers -- --ignored --nocapture
//! ```
//! The test starts the container itself (`docker run`); set `AISLICER_E2E_MOONRAKER=host:port` to
//! use a Moonraker that is already running instead.

use std::io::{Read, Write};
use std::net::{Shutdown, TcpListener, TcpStream, UdpSocket};
use std::process::Command;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::thread;
use std::time::{Duration, Instant};

use aislicer_e2e::{App, CallResult, app_log, presets, type_at, window_centre};
use serde_json::{Value, json};

const CONFIRM_TITLE: &str = "Confirm AI agent print";
/// Keys that move from the focused No to Yes and press it.
const ACCEPT: &[&str] = &["Shift_L+Tab", "space"];
/// Enter on the focused No.
const DECLINE: &[&str] = &["Return"];
const IMAGE: &str = "ghcr.io/mainsail-crew/virtual-klipper-printer:latest";
const CONTAINER: &str = "aislicer-e2e-moonraker";

/// Removes the Moonraker container this test started.
struct Container;
impl Drop for Container {
    fn drop(&mut self) {
        let _ = docker().args(["rm", "-f", CONTAINER]).output();
    }
}

/// A minimal HTTP/1.0 client for checking Moonraker's side; returns the JSON body.
fn http(addr: &str, method: &str, path: &str) -> Option<Value> {
    let mut s = TcpStream::connect(addr).ok()?;
    s.set_read_timeout(Some(Duration::from_secs(10))).ok()?;
    write!(s, "{method} {path} HTTP/1.0\r\nHost: {addr}\r\nContent-Length: 0\r\n\r\n").ok()?;
    let mut text = String::new();
    s.read_to_string(&mut text).ok()?;
    serde_json::from_str(text.split_once("\r\n\r\n")?.1).ok()
}

fn wait_until(what: &str, timeout: Duration, mut ready: impl FnMut() -> bool) {
    let started = Instant::now();
    while !ready() {
        assert!(started.elapsed() < timeout, "timed out waiting for {what}");
        thread::sleep(Duration::from_millis(250));
    }
}

/// A CC2 in cloud mode as discovery shows it: answers `{"id":0,"method":7000}` on UDP 127.0.0.1:52700
/// with lan_status 0 until `stop` is set; nothing else of the printer exists.
fn fake_cloud_cc2(stop: Arc<AtomicBool>) -> thread::JoinHandle<()> {
    let socket = UdpSocket::bind("127.0.0.1:52700").expect("UDP port 52700 is free for the fake CC2");
    socket.set_read_timeout(Some(Duration::from_millis(200))).unwrap();
    thread::spawn(move || {
        let mut buf = [0u8; 512];
        while !stop.load(Ordering::Relaxed) {
            if let Ok((_, from)) = socket.recv_from(&mut buf) {
                let reply = r#"{"id":0,"result":{"host_name":"Centauri Carbon 2","lan_status":0,"machine_model":"Centauri Carbon 2","sn":"E2EFAKE0001","token_status":1}}"#;
                let _ = socket.send_to(reply.as_bytes(), from);
            }
        }
    })
}

/// Docker; on Windows it runs inside the default WSL distribution (docs/plan/06-build-ci.md).
fn docker() -> Command {
    if cfg!(windows) {
        let mut cmd = Command::new("wsl");
        cmd.args(["--exec", "docker"]);
        cmd
    } else {
        Command::new("docker")
    }
}

/// Moonraker's address, starting the container when none is given.
fn moonraker() -> (String, Option<Container>) {
    if let Ok(addr) = std::env::var("AISLICER_E2E_MOONRAKER") {
        return (addr, None);
    }
    let _ = docker().args(["rm", "-f", CONTAINER]).output();
    let out = docker()
        .args(["run", "-d", "--name", CONTAINER, "-p", "127.0.0.1:7125:7125", IMAGE])
        .output()
        .expect("docker");
    assert!(out.status.success(), "docker run failed: {}", String::from_utf8_lossy(&out.stderr));
    let addr = "127.0.0.1:7125".to_owned();
    wait_until("Klipper ready", Duration::from_secs(180), || {
        http(&addr, "GET", "/server/info").is_some_and(|v| v["result"]["klippy_state"] == "ready")
    });
    (addr, Some(Container))
}

/// A TCP proxy to `upstream`; the client-to-server direction is held to `rate` bytes per second
/// while that is not 0.
fn proxy(upstream: String, rate: Arc<AtomicU64>) -> u16 {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let port = listener.local_addr().unwrap().port();
    thread::spawn(move || {
        for client in listener.incoming().flatten() {
            let Ok(server) = TcpStream::connect(&upstream) else { continue };
            let (mut c_in, mut s_out) = (client.try_clone().unwrap(), server.try_clone().unwrap());
            let (mut s_in, mut c_out) = (server, client);
            let rate = rate.clone();
            thread::spawn(move || {
                let mut buf = [0u8; 4096];
                while let Ok(n) = c_in.read(&mut buf) {
                    if n == 0 || s_out.write_all(&buf[..n]).is_err() {
                        break;
                    }
                    if let Some(ms) = (n as u64 * 1000).checked_div(rate.load(Ordering::Relaxed)) {
                        thread::sleep(Duration::from_millis(ms));
                    }
                }
                let _ = s_out.shutdown(Shutdown::Write);
            });
            thread::spawn(move || {
                let _ = std::io::copy(&mut s_in, &mut c_out);
                let _ = c_out.shutdown(Shutdown::Write);
            });
        }
    });
    port
}

/// Calls tools and keeps every result for the secret scan.
struct Session {
    app: App,
    results: Vec<String>,
}

impl Session {
    fn call(&mut self, tool: &str, args: Value) -> CallResult {
        let r = self.app.mcp.call(tool, args);
        self.results.push(r.body.to_string());
        r
    }

    fn ok(&mut self, tool: &str, args: Value) -> Value {
        let r = self.call(tool, args);
        assert!(!r.is_error, "{tool} failed: {}", r.body);
        r.body
    }

    fn err(&mut self, tool: &str, args: Value) -> Value {
        let r = self.call(tool, args);
        assert!(r.is_error, "{tool} should have failed: {}", r.body);
        r.body["aislicer_code"].clone()
    }

    /// Calls `tool` and, once the print confirmation is on screen, types `keys` into it as the
    /// person at the screen would; no keys leave it to time out. Asserts that the window showed.
    fn confirmation(&mut self, tool: &str, args: Value, keys: &'static [&'static str]) -> CallResult {
        let display = self.app.display.clone();
        let watcher = thread::spawn(move || {
            let centre = window_centre(&display, CONFIRM_TITLE, Duration::from_secs(60));
            if let Some((x, y)) = centre.filter(|_| !keys.is_empty()) {
                type_at(&display, x, y, keys);
            }
            centre.is_some()
        });
        let r = self.call(tool, args);
        assert!(watcher.join().unwrap(), "{tool}: no confirmation window was shown");
        r
    }

    fn status(&mut self, job: &Value) -> Value { self.ok("printer_upload_status", json!({"job_id": job})) }

    /// Polls printer.upload_status until the job ends; returns the final status and every progress seen.
    fn wait_upload(&mut self, job: &Value) -> (Value, Vec<i64>) {
        let mut seen = Vec::new();
        let started = Instant::now();
        loop {
            let s = self.status(job);
            seen.push(s["progress_pct"].as_i64().unwrap());
            if ["finished", "error", "cancelled"].contains(&s["state"].as_str().unwrap()) {
                return (s, seen);
            }
            assert!(started.elapsed() < Duration::from_secs(120), "upload {job} did not end: {s}");
            thread::sleep(Duration::from_millis(100));
        }
    }
}

fn files(addr: &str) -> Vec<String> {
    http(addr, "GET", "/server/files/list?root=gcodes").unwrap()["result"]
        .as_array()
        .unwrap()
        .iter()
        .map(|f| f["path"].as_str().unwrap().to_owned())
        .collect()
}

/// Waits until Klipper is ready, restarting its firmware first when the simulated MCU shut down
/// (simulavr stops with "Timer too close" when the machine is busy; a real printer has no such step).
/// When that does not help within a minute, the container restarts: the test's own, or one of the
/// same name started by hand for `AISLICER_E2E_MOONRAKER`.
fn klipper_ready(addr: &str, own_container: bool) {
    let state = || http(addr, "GET", "/server/info").map(|v| v["result"]["klippy_state"].clone()).unwrap_or_default();
    if state() == "ready" {
        return;
    }
    http(addr, "POST", "/printer/firmware_restart");
    let started = Instant::now();
    while started.elapsed() < Duration::from_secs(60) {
        if state() == "ready" {
            return;
        }
        thread::sleep(Duration::from_millis(500));
    }
    let named = || docker().args(["inspect", CONTAINER]).output().is_ok_and(|o| o.status.success());
    assert!(own_container || named(), "Klipper is not ready: {}", state());
    let out = docker().args(["restart", CONTAINER]).output().expect("docker");
    assert!(out.status.success(), "docker restart failed: {}", String::from_utf8_lossy(&out.stderr));
    wait_until("Klipper ready after a container restart", Duration::from_secs(180), || state() == "ready");
}

fn print_stats(addr: &str) -> Value {
    http(addr, "GET", "/printer/objects/query?print_stats").unwrap()["result"]["status"]["print_stats"].clone()
}

#[test]
#[ignore = "needs a built AISlicer, aislicer-mcp, Xvfb (the desktop on Windows) and Docker or AISLICER_E2E_MOONRAKER"]
fn m5_printers() {
    let (addr, _container) = moonraker();
    // A Moonraker given by address may still hold a shut-down Klipper from an earlier run.
    klipper_ready(&addr, _container.is_some());
    let rate = Arc::new(AtomicU64::new(0));
    let port = proxy(addr.clone(), rate.clone());

    // Secrets unique to this run, so a hit in a log can only come from this run.
    let tag = std::process::id();
    // Moonraker's own API key (a trusted client may read it): a wrong key is refused with 401.
    let api_key = http(&addr, "GET", "/access/api_key").expect("Moonraker API key")["result"].as_str().unwrap().to_owned();
    assert!(api_key.len() >= 16, "unexpected API key {api_key:?}");
    let password = format!("E2E-Pass-{tag}-77c1");
    let query_secret = format!("E2E-Query-{tag}-5d2e");

    let mut machine = presets()[0].1.clone();
    machine["gcode_flavor"] = json!("klipper");
    machine["host_type"] = json!("moonraker");
    machine["print_host"] = json!(format!("http://127.0.0.1:{port}"));
    machine["printhost_apikey"] = json!(api_key);
    let mut other = presets()[0].1.clone();
    other["name"] = json!("E2E Other");
    other["host_type"] = json!("octoprint");
    // Nothing listens on port 9: its test fails and logs the URL.
    other["print_host"] = json!(format!("http://e2euser:{password}@127.0.0.1:9/?token={query_secret}"));
    other["printhost_password"] = json!(password);
    // A CC2 as ElegooLink sees one (host type and model), at the fake discovery's address.
    let mut cc2 = presets()[0].1.clone();
    cc2["name"] = json!("E2E CC2");
    cc2["host_type"] = json!("elegoolink");
    cc2["printer_model"] = json!("Elegoo Centauri Carbon 2");
    cc2["print_host"] = json!("127.0.0.1");
    let app = App::start("m5_printers", &[("machine", machine), ("machine", other), ("machine", cc2)]);
    let mut s = Session { app, results: Vec::new() };

    // printer.list: both printers, URLs without credentials.
    let list = s.ok("printer_list", json!({}));
    let printers = list["printers"].as_array().unwrap();
    let mine = printers.iter().find(|p| p["name"] == "E2E Printer").expect("E2E Printer listed");
    assert_eq!(mine["host_type"], "moonraker");
    assert_eq!(mine["selected"], true);
    assert_eq!(mine["can_upload"], true);
    assert_eq!(mine["can_start"], true);
    assert_eq!(mine["can_start_print"], true);
    assert_eq!(mine["host_url_redacted"], format!("http://127.0.0.1:{port}"));
    let o = printers.iter().find(|p| p["name"] == "E2E Other").expect("E2E Other listed");
    assert_eq!(o["host_url_redacted"], "http://***@127.0.0.1:9/?token=***");
    assert_eq!(o["can_start_print"], false);

    // printer.test.
    assert_eq!(s.ok("printer_test", json!({"name": "E2E Printer"}))["ok"], true);
    assert_eq!(s.ok("printer_test", json!({"name": "E2E Other"}))["ok"], false);
    assert_eq!(s.err("printer_test", json!({"name": "Nope"})), "NOT_FOUND");

    // Something to upload.
    s.ok("model_import", json!({"paths": ["~/models/cube.stl"]}));
    assert_eq!(s.err("printer_upload", json!({"name": "E2E Printer"})), "PRECONDITION_FAILED");
    s.ok("slice_start", json!({}));
    s.ok("slice_wait", json!({}));
    assert_eq!(s.err("printer_upload", json!({"name": "E2E Other"})), "PRECONDITION_FAILED");
    assert_eq!(s.err("printer_upload", json!({"name": "E2E Printer", "filename": "../x"})), "INVALID_ARGUMENT");

    // A plain upload reaches the printer and reports progress up to 100.
    let job = s.ok("printer_upload", json!({"name": "E2E Printer", "filename": "e2e_plain"}))["job_id"].clone();
    let (st, _) = s.wait_upload(&job);
    assert_eq!(st["state"], "finished", "{st}");
    assert_eq!(st["progress_pct"], 100);
    assert_eq!(st["started"], false);
    assert!(files(&addr).contains(&"e2e_plain.gcode".to_owned()));

    // A slow upload, cancelled while it runs, after its progress moved.
    rate.store(32 * 1024, Ordering::Relaxed);
    let job = s.ok("printer_upload", json!({"name": "E2E Printer", "filename": "e2e_slow"}))["job_id"].clone();
    let started = Instant::now();
    loop {
        let st = s.status(&job);
        if st["state"] == "uploading" && st["progress_pct"].as_i64().unwrap() > 0 {
            break;
        }
        assert!(started.elapsed() < Duration::from_secs(60), "the slow upload made no progress: {st}");
        thread::sleep(Duration::from_millis(100));
    }
    assert_eq!(s.ok("printer_cancel_upload", json!({"job_id": job}))["state"], "uploading");
    let (st, _) = s.wait_upload(&job);
    rate.store(0, Ordering::Relaxed);
    assert_eq!(st["state"], "cancelled", "{st}");
    assert!(!files(&addr).contains(&"e2e_slow.gcode".to_owned()), "the cancelled upload is on the printer");
    assert_eq!(s.err("printer_cancel_upload", json!({"job_id": 999})), "NOT_FOUND");
    assert_eq!(s.err("printer_cancel_upload", json!({"job_id": 1})), "CONFLICT");

    // start: true left unanswered: declined at the call's timeout; uploaded, not started.
    let started = Instant::now();
    let r = s.confirmation("printer_upload", json!({"name": "E2E Printer", "filename": "e2e_unanswered", "start": true, "timeout_ms": 12000}), &[]);
    assert!(r.is_error, "{}", r.body);
    assert_eq!(r.body["aislicer_code"], "CONFIRMATION_DECLINED");
    assert!(started.elapsed() < Duration::from_secs(12), "the decline did not come within the call's timeout");
    let (st, _) = s.wait_upload(&r.body["details"]["job_id"]);
    assert_eq!(st["state"], "finished", "{st}");
    assert_eq!(st["started"], false);
    assert!(files(&addr).contains(&"e2e_unanswered.gcode".to_owned()));
    assert_eq!(print_stats(&addr)["state"], "standby");

    // start: true declined with Enter (No has the focus).
    let r = s.confirmation("printer_upload", json!({"name": "E2E Printer", "filename": "e2e_declined", "start": true}), DECLINE);
    assert_eq!(r.body["aislicer_code"], "CONFIRMATION_DECLINED");
    s.wait_upload(&r.body["details"]["job_id"]);
    assert_eq!(print_stats(&addr)["state"], "standby");

    // printer.start_print declined, then left unanswered.
    let r = s.confirmation("printer_start_print", json!({"name": "E2E Printer", "remote_filename": "e2e_plain.gcode"}), DECLINE);
    assert_eq!(r.body["aislicer_code"], "CONFIRMATION_DECLINED");
    let r = s.confirmation("printer_start_print", json!({"name": "E2E Printer", "remote_filename": "e2e_plain.gcode", "timeout_ms": 10000}), &[]);
    assert_eq!(r.body["aislicer_code"], "CONFIRMATION_DECLINED");
    assert_eq!(print_stats(&addr)["state"], "standby");
    assert_eq!(s.err("printer_start_print", json!({"name": "E2E Other", "remote_filename": "x.gcode"})), "PRECONDITION_FAILED");

    // printer.start_print accepted: Klipper starts the file.
    klipper_ready(&addr, _container.is_some());
    let r = s.confirmation("printer_start_print", json!({"name": "E2E Printer", "remote_filename": "e2e_plain.gcode"}), ACCEPT);
    assert!(!r.is_error, "{}", r.body);
    assert_eq!(r.body["started"], true);
    wait_until("the print to start", Duration::from_secs(30), || print_stats(&addr)["filename"] == "e2e_plain.gcode");
    http(&addr, "POST", "/printer/print/cancel");
    wait_until("the print to stop", Duration::from_secs(60), || print_stats(&addr)["state"] != "printing");

    // start: true accepted: uploaded and started.
    klipper_ready(&addr, _container.is_some());
    let r = s.confirmation("printer_upload", json!({"name": "E2E Printer", "filename": "e2e_started", "start": true}), ACCEPT);
    assert!(!r.is_error, "{}", r.body);
    let (st, _) = s.wait_upload(&r.body["job_id"]);
    assert_eq!(st["state"], "finished", "{st}");
    assert_eq!(st["started"], true);
    wait_until("the uploaded print to start", Duration::from_secs(30), || print_stats(&addr)["filename"] == "e2e_started.gcode");
    http(&addr, "POST", "/printer/print/cancel");

    // printer.upload switching the current plate is one undo step (02 §8).
    // Adding a plate drops the slice results, so plate 0 is sliced again before switching away.
    s.ok("plates_add", json!({}));
    s.ok("plates_select", json!({"index": 0}));
    s.ok("slice_start", json!({}));
    s.ok("slice_wait", json!({}));
    s.ok("plates_select", json!({"index": 1}));
    let history = |s: &mut Session| s.ok("project_history", json!({}))["undo"].as_array().unwrap().clone();
    let before = history(&mut s);
    let r = s.ok("printer_upload", json!({"name": "E2E Printer", "plate": 0, "filename": "e2e_plate0"}));
    assert_eq!(s.wait_upload(&r["job_id"]).0["state"], "finished");
    let after = history(&mut s);
    assert_eq!(after.first(), Some(&json!("AI: printer.upload")), "{after:?}");
    assert_eq!(after.len(), before.len() + 1, "{after:?}");

    // A CC2 in cloud mode: every printer tool says so at once, a plain upload included.
    let stop = Arc::new(AtomicBool::new(false));
    let fake = fake_cloud_cc2(stop.clone());
    let t = s.ok("printer_test", json!({"name": "E2E CC2"}));
    assert_eq!(t["ok"], false);
    assert!(t["message"].as_str().unwrap().contains("cloud mode"), "{t}");
    let r = s.call("printer_slots", json!({"name": "E2E CC2"}));
    assert!(r.is_error && r.body["message"].as_str().unwrap().contains("cloud mode"), "{}", r.body);
    s.ok("presets_select", json!({"preset_type": "printer", "name": "E2E CC2"}));
    s.ok("slice_start", json!({}));
    s.ok("slice_wait", json!({}));
    let r = s.call("printer_upload", json!({"name": "E2E CC2", "filename": "e2e_cloud"}));
    assert!(r.is_error && r.body["message"].as_str().unwrap().contains("cloud mode"), "{}", r.body);
    stop.store(true, Ordering::Relaxed);
    fake.join().unwrap();

    // No secret in any tool result or log line.
    let logs = app_log(&s.app.run) + &std::fs::read_to_string(s.app.run.dir.join("app.log")).unwrap_or_default();
    for secret in [&api_key, &password, &query_secret] {
        assert!(!s.results.iter().any(|r| r.contains(secret.as_str())), "a tool result carries a secret");
        assert!(!logs.contains(secret.as_str()), "a log line carries a secret");
    }
    // The failed test of E2E Other logged its URL, scrubbed.
    assert!(logs.contains("***:***@127.0.0.1:9"), "E2E Other's test left no scrubbed log line");
}

/// An ASCII STL box of `x` x `y` x `z` mm.
fn box_stl(x: f32, y: f32, z: f32) -> String {
    let v = |i: usize| [if i & 1 != 0 { x } else { 0. }, if i & 2 != 0 { y } else { 0. }, if i & 4 != 0 { z } else { 0. }];
    // Two triangles per face, wound outwards.
    let faces = [[0, 2, 3, 1], [4, 5, 7, 6], [0, 1, 5, 4], [2, 6, 7, 3], [0, 4, 6, 2], [1, 3, 7, 5]];
    let mut out = String::from("solid box\n");
    for f in faces {
        for tri in [[f[0], f[1], f[2]], [f[0], f[2], f[3]]] {
            out += "facet normal 0 0 0\nouter loop\n";
            for i in tri {
                let p = v(i);
                out += &format!("vertex {} {} {}\n", p[0], p[1], p[2]);
            }
            out += "endloop\nendfacet\n";
        }
    }
    out + "endsolid box\n"
}

/// The owner's Elegoo Centauri Carbon 2 over the local network: test, CANVAS trays, upload and a
/// start the owner confirms on screen, of a 20 x 20 x 1 mm square in PLA with the printer's own
/// profile. Runs only with `AISLICER_E2E_CC2=<printer address>` (and `AISLICER_E2E_CC2_CODE` when
/// the printer has an access code other than the default), with the owner at the printer and the
/// screen: nobody else answers the confirmation. `AISLICER_E2E_CC2_READONLY=1` stops after
/// printer.test and printer.slots, which only read from the printer.
#[test]
#[ignore = "drives the real printer; needs AISLICER_E2E_CC2 and the owner present"]
fn m5_cc2_lan() {
    let Ok(addr) = std::env::var("AISLICER_E2E_CC2") else {
        println!("AISLICER_E2E_CC2 is not set; skipped");
        return;
    };
    let code = std::env::var("AISLICER_E2E_CC2_CODE").unwrap_or_default();
    let mut machine = json!({"type": "machine", "name": "E2E CC2", "from": "User", "inherits": "Elegoo Centauri Carbon 2 0.4 nozzle",
                             "version": "2.6.0.0", "host_type": "elegoolink", "print_host": addr});
    if !code.is_empty() {
        machine["printhost_apikey"] = json!(code);
    }
    let process = "0.20mm Standard @Elegoo CC2 0.4 nozzle";
    let filament = "Elegoo PLA @ECC2";
    let conf = json!({
        "presets": {"machine": "E2E CC2", "process": process, "filament": filament, "filaments": [filament]},
        "orca_presets": [{"machine": "E2E CC2", "process": process, "filament": filament}],
        "models": [{"vendor": "Elegoo", "model": "Elegoo Centauri Carbon 2", "nozzle_diameter": "0.4"}]
    });
    let app = App::start_with_conf("m5_cc2_lan", &[("machine", machine)], &conf);
    std::fs::write(app.run.home.join("models/square.stl"), box_stl(20., 20., 1.)).unwrap();
    let mut s = Session { app, results: Vec::new() };

    let active = s.ok("presets_active", json!({}));
    assert_eq!(active["printer"], "E2E CC2", "{active}");
    let list = s.ok("printer_list", json!({}));
    let cc2 = list["printers"].as_array().unwrap().iter().find(|p| p["name"] == "E2E CC2").cloned().expect("E2E CC2 listed");
    assert_eq!(cc2["canvas"], true, "{cc2}");
    assert_eq!(cc2["can_start"], true);
    // Read-only mode: nothing is uploaded or started, and a printer in cloud mode (whose printer.test
    // fails, since uploads need LAN-only mode) still shows what MQTT answers.
    let readonly = std::env::var("AISLICER_E2E_CC2_READONLY").is_ok_and(|v| v == "1");
    let t = s.ok("printer_test", json!({"name": "E2E CC2"}));
    println!("printer.test: {t}");
    assert!(readonly || t["ok"] == true, "{t}");
    let slots = s.call("printer_slots", json!({"name": "E2E CC2"}));
    println!("printer.slots: {:#}", slots.body);
    if readonly {
        check_no_code(&s, &code);
        return;
    }
    assert!(!slots.is_error, "{}", slots.body);

    s.ok("model_import", json!({"paths": ["~/models/square.stl"]}));
    s.ok("slice_start", json!({}));
    s.ok("slice_wait", json!({}));
    let slots = s.ok("printer_slots", json!({"name": "E2E CC2"}));
    println!("CANVAS with the plate: {slots:#}");

    println!(">>> The owner confirms the print in AISlicer's dialog now (3 minutes).");
    let started = Instant::now();
    let r = s.call("printer_upload", json!({"name": "E2E CC2", "filename": "aislicer_e2e_square", "start": true, "timeout_ms": 180000}));
    assert!(!r.is_error, "{}", r.body);
    assert!(started.elapsed() > Duration::from_secs(1), "the start was not waiting for a person");
    let (st, _) = s.wait_upload(&r.body["job_id"]);
    assert_eq!(st["state"], "finished", "{st}");
    assert_eq!(st["started"], true, "{st}");

    check_no_code(&s, &code);
}

/// No tool result or log line carries the printer's access code.
fn check_no_code(s: &Session, code: &str) {
    if code.is_empty() {
        return;
    }
    let logs = app_log(&s.app.run) + &std::fs::read_to_string(s.app.run.dir.join("app.log")).unwrap_or_default();
    assert!(!s.results.iter().any(|r| r.contains(code)), "a tool result carries the access code");
    assert!(!logs.contains(code), "a log line carries the access code");
}
