// SPDX-License-Identifier: AGPL-3.0-only
//! The M1 scenario (docs/plan/04-roadmap.md): a real AISlicer under Xvfb, driven through the real
//! `aislicer-mcp` adapter over stdio, checked against the CLI as an oracle.
//!
//! Needs a built AISlicer (`build/src/Release/orca-slicer`), the adapter
//! (`tools/aislicer-mcp/target/release/aislicer-mcp`) and `Xvfb`, so it is ignored by default:
//!
//! ```text
//! cargo test --release -- --ignored --nocapture
//! AISLICER_E2E_RUNS=20 cargo test --release -- --ignored --nocapture
//! ```
//!
//! `AISLICER_BIN` and `AISLICER_ADAPTER` override the two paths. Logs, PNGs and G-code of each run
//! go to `tests/aislicer-e2e/.artifacts/run-<n>/`.

use std::fs;
use std::io::{BufRead, BufReader, Read, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStdin, ChildStdout, Command, Stdio};
use std::time::{Duration, Instant};

use base64::Engine;
use serde_json::{Value, json};

fn repo() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..").canonicalize().unwrap()
}

fn artifacts() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join(".artifacts")
}

fn env_path(var: &str, default: &str) -> PathBuf {
    std::env::var_os(var).map(PathBuf::from).unwrap_or_else(|| repo().join(default))
}

/// Stops the child when dropped, so a failed assertion does not leave AISlicer or Xvfb running.
struct Guard(Child, &'static str);

impl Drop for Guard {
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

fn write_json(path: &Path, value: &Value) {
    fs::create_dir_all(path.parent().unwrap()).unwrap();
    fs::write(path, serde_json::to_string_pretty(value).unwrap()).unwrap();
}

fn copy_dir(from: &Path, to: &Path) {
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

/// A 20 mm cube as ASCII STL.
fn cube_stl() -> String {
    let v: Vec<[u32; 3]> = (0..8u32).map(|i| [20 * (i & 1), 20 * ((i >> 1) & 1), 20 * (i >> 2)]).collect();
    let mut s = String::from("solid cube\n");
    for [a, b, c, d] in [[0, 2, 3, 1], [4, 5, 7, 6], [0, 1, 5, 4], [2, 6, 7, 3], [0, 4, 6, 2], [1, 3, 7, 5]] {
        for tri in [[a, b, c], [a, c, d]] {
            s += "facet normal 0 0 0\nouter loop\n";
            for p in tri {
                s += &format!("vertex {} {} {}\n", v[p][0], v[p][1], v[p][2]);
            }
            s += "endloop\nendfacet\n";
        }
    }
    s + "endsolid cube\n"
}

/// User presets shared by the GUI run and the CLI oracle. They inherit nothing, so both sides slice
/// with exactly these values and the defaults. Relative extrusion needs `G92 E0` at layer change.
fn presets() -> [(&'static str, Value); 3] {
    let with = |extra: Value| {
        let mut v = json!({"from": "User", "inherits": "", "version": "2.6.0.0"});
        v.as_object_mut().unwrap().extend(extra.as_object().unwrap().clone());
        v
    };
    [
        ("machine", with(json!({"type": "machine", "name": "E2E Printer", "printer_technology": "FFF",
            "printable_area": ["0x0", "220x0", "220x220", "0x220"], "printable_height": "250",
            "nozzle_diameter": ["0.4"], "gcode_flavor": "marlin2", "layer_change_gcode": "G92 E0"}))),
        ("process", with(json!({"type": "process", "name": "E2E Process", "layer_height": "0.2",
            "initial_layer_print_height": "0.2", "sparse_infill_density": "20%", "compatible_printers": []}))),
        ("filament", with(json!({"type": "filament", "name": "E2E Filament", "filament_type": ["PLA"],
            "compatible_printers": []}))),
    ]
}

struct Run {
    dir: PathBuf,
    home: PathBuf,
    data: PathBuf,
}

/// A fresh home with the cube and a data dir with the presets selected. An existing AISlicer.conf
/// and a non-default printer keep the configuration wizard away (GUI_App::config_wizard_startup).
fn seed(dir: &Path) -> Run {
    let _ = fs::remove_dir_all(dir);
    let run = Run { dir: dir.into(), home: dir.join("home"), data: dir.join("data") };
    fs::create_dir_all(run.home.join("models")).unwrap();
    fs::write(run.home.join("models/cube.stl"), cube_stl()).unwrap();
    for (kind, preset) in presets() {
        let name = preset["name"].as_str().unwrap().to_owned();
        write_json(&run.data.join(format!("user/default/{kind}/{name}.json")), &preset);
        let mut oracle = preset.clone();
        if kind == "process" {
            oracle["layer_height"] = json!("0.28");
            oracle["sparse_infill_density"] = json!("15%");
        }
        write_json(&run.dir.join(format!("oracle/{kind}.json")), &oracle);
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

/// A minimal MCP client over the adapter's stdio.
struct Mcp {
    stdin: ChildStdin,
    stdout: BufReader<ChildStdout>,
    next_id: u64,
    _child: Guard,
}

struct CallResult {
    body: Value,
    is_error: bool,
    images: Vec<Vec<u8>>,
}

impl Mcp {
    fn start(adapter: &Path, socket: &Path, token: &Path) -> Mcp {
        let mut child = Command::new(adapter)
            .env("AISLICER_SOCKET", socket)
            .env("AISLICER_TOKEN_FILE", token)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .expect("start aislicer-mcp");
        let stdin = child.stdin.take().unwrap();
        let stdout = BufReader::new(child.stdout.take().unwrap());
        let mut mcp = Mcp { stdin, stdout, next_id: 0, _child: Guard(child, "aislicer-mcp") };
        mcp.request("initialize", json!({"protocolVersion": "2025-06-18", "capabilities": {},
                                          "clientInfo": {"name": "aislicer-e2e", "version": "0"}}));
        mcp.send(json!({"jsonrpc": "2.0", "method": "notifications/initialized"}));
        mcp
    }

    fn send(&mut self, msg: Value) {
        writeln!(self.stdin, "{msg}").unwrap();
        self.stdin.flush().unwrap();
    }

    fn request(&mut self, method: &str, params: Value) -> Value {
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
        }
    }

    fn call(&mut self, tool: &str, args: Value) -> CallResult {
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

    fn ok(&mut self, tool: &str, args: Value) -> CallResult {
        let r = self.call(tool, args);
        assert!(!r.is_error, "{tool} failed: {}", r.body);
        r
    }

    /// The `aislicer_code` of a call that must fail.
    fn err(&mut self, tool: &str, args: Value) -> Value {
        let r = self.call(tool, args);
        assert!(r.is_error, "{tool} should have failed: {}", r.body);
        r.body["aislicer_code"].clone()
    }
}

/// (width, height, pixels that differ from the top-left pixel) of a PNG.
fn png_stats(bytes: &[u8]) -> (u32, u32, usize) {
    let mut reader = png::Decoder::new(bytes).read_info().unwrap();
    let mut buf = vec![0; reader.output_buffer_size()];
    let info = reader.next_frame(&mut buf).unwrap();
    let pixels: Vec<&[u8]> = buf[..info.buffer_size()].chunks(info.color_type.samples()).collect();
    (info.width, info.height, pixels.iter().filter(|p| **p != pixels[0]).count())
}

fn layer_changes(gcode: &str) -> usize {
    gcode.lines().filter(|l| l.starts_with(";LAYER_CHANGE")).count()
}

/// Starts Xvfb on a display it picks itself and returns it once Xvfb accepts clients. Choosing a
/// free display here instead races with other Xvfb instances started on this machine meanwhile.
fn start_xvfb() -> (Guard, String) {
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
fn wait_for_socket(path: &Path, app: &mut Child) {
    let deadline = Instant::now() + Duration::from_secs(400);
    while std::os::unix::net::UnixStream::connect(path).is_err() {
        assert!(Instant::now() < deadline, "the MCP socket did not start accepting");
        assert!(app.try_wait().unwrap().is_none(), "AISlicer exited during startup");
        std::thread::sleep(Duration::from_millis(500));
    }
}

/// The CLI slices the cube with the same presets and the two changed settings; returns its G-code.
fn oracle_gcode(bin: &Path, run: &Run) -> String {
    let oracle = run.dir.join("oracle");
    let status = Command::new(bin)
        .arg("--datadir").arg(oracle.join("data"))
        .arg("--load-settings").arg(format!("{};{}", oracle.join("machine.json").display(), oracle.join("process.json").display()))
        .arg("--load-filaments").arg(oracle.join("filament.json"))
        .args(["--slice", "0", "--outputdir"]).arg(oracle.join("out"))
        .args(["--export-3mf", "out.3mf"]).arg(run.home.join("models/cube.stl"))
        .stdout(fs::File::create(oracle.join("cli.log")).unwrap())
        .stderr(Stdio::null())
        .status()
        .unwrap();
    assert!(status.success(), "CLI oracle failed: {status}");
    let mut archive = zip::ZipArchive::new(fs::File::open(oracle.join("out/out.3mf")).unwrap()).unwrap();
    let name = archive.file_names().find(|n| n.ends_with(".gcode")).expect("G-code in the oracle 3MF").to_owned();
    let mut gcode = String::new();
    archive.by_name(&name).unwrap().read_to_string(&mut gcode).unwrap();
    gcode
}

fn scenario(index: usize) {
    let bin = env_path("AISLICER_BIN", "build/src/Release/orca-slicer");
    let adapter = env_path("AISLICER_ADAPTER", "tools/aislicer-mcp/target/release/aislicer-mcp");
    assert!(bin.exists(), "AISlicer not found at {}", bin.display());
    assert!(adapter.exists(), "aislicer-mcp not found at {}; build it with cargo build --release", adapter.display());

    let run = seed(&artifacts().join(format!("run-{index}")));
    // A socket path must stay under 108 bytes, so not under the artifacts folder.
    let rt = std::env::temp_dir().join(format!("aisl-e2e-{}", std::process::id()));
    let _ = fs::remove_dir_all(&rt);
    fs::create_dir_all(&rt).unwrap();
    // AISlicer refuses a socket folder that others can reach.
    fs::set_permissions(&rt, std::os::unix::fs::PermissionsExt::from_mode(0o700)).unwrap();
    let socket = rt.join("rpc.sock");
    let token = run.data.join("aislicer/mcp_token");

    let (xvfb, display) = start_xvfb();
    let log = fs::File::create(run.dir.join("app.log")).unwrap();
    let app = Command::new(&bin)
        .arg("--datadir").arg(&run.data)
        .env("HOME", &run.home)
        .env("DISPLAY", &display)
        .env("AISLICER_MCP", "1")
        .env("AISLICER_SOCKET", &socket)
        .env("AISLICER_TOKEN_FILE", &token)
        .env("SSL_CERT_FILE", "/etc/ssl/certs/ca-certificates.crt")
        .stdout(log.try_clone().unwrap())
        .stderr(log)
        .spawn()
        .expect("start AISlicer");
    let mut app = Guard(app, "AISlicer");
    wait_for_socket(&socket, &mut app.0);
    let cache = artifacts().join("system_cache");
    if !cache.exists() {
        // Copied under another name first: a cache cut short by a failed run would break every later run.
        let partial = artifacts().join(format!("system_cache.{}", std::process::id()));
        let _ = fs::remove_dir_all(&partial);
        copy_dir(&run.data.join("system"), &partial);
        fs::rename(&partial, &cache).unwrap();
    }

    let mut mcp = Mcp::start(&adapter, &socket, &token);
    let listed = mcp.request("tools/list", json!({}));
    let names: Vec<&str> = listed["tools"].as_array().unwrap().iter().map(|t| t["name"].as_str().unwrap()).collect();
    for want in ["app_info", "model_import", "settings_search", "settings_describe", "settings_get", "settings_set",
                 "slice_start", "slice_status", "slice_wait", "slice_result", "export_gcode", "render_model", "render_preview"] {
        assert!(names.contains(&want), "tool {want} missing from {names:?}");
    }
    let dialogs_before = mcp.ok("app_info", json!({})).body["dialogs"].clone();

    let hits = mcp.ok("settings_search", json!({"query": "sparse infill density", "limit": 5})).body;
    assert_eq!(hits["settings"][0]["key"], "sparse_infill_density");
    let described = mcp.ok("settings_describe", json!({"keys": ["layer_height"]})).body;
    assert_eq!(described["settings"]["layer_height"]["preset_type"], "print");

    // Printer host credentials are never shown or written.
    let host = mcp.ok("settings_get", json!({"keys": ["print_host"]})).body;
    assert_eq!(host["settings"]["print_host"]["value"], "<empty>");
    assert_eq!(mcp.err("settings_set", json!({"values": {"print_host": "192.0.2.1"}})), "PERMISSION_DENIED");

    let imported = mcp.ok("model_import", json!({"paths": ["~/models/cube.stl"]})).body;
    assert_eq!(imported["objects"].as_array().unwrap().len(), 1);
    assert_eq!(mcp.err("model_import", json!({"paths": ["~/.config/x.stl"]})), "PERMISSION_DENIED");
    // Showing the Preview tab would slice; an unsliced plate is refused instead.
    assert_eq!(mcp.err("render_preview", json!({})), "PRECONDITION_FAILED");

    // A rejected batch changes nothing.
    assert_eq!(mcp.err("settings_set", json!({"values": {"layer_height": 0.28, "layer_hight": 1}})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("settings_set", json!({"values": {"layer_height": 0.28, "sparse_infill_density": 150}})), "INVALID_ARGUMENT");
    let got = mcp.ok("settings_get", json!({"keys": ["layer_height"]})).body;
    assert_eq!(got["settings"]["layer_height"]["value"], json!(0.2));

    mcp.ok("settings_set", json!({"values": {"layer_height": 0.28, "sparse_infill_density": "15%"}}));
    let got = mcp.ok("settings_get", json!({"keys": ["layer_height", "sparse_infill_density"]})).body;
    assert_eq!(got["settings"]["layer_height"]["value"], json!(0.28));
    assert_eq!(got["settings"]["layer_height"]["is_dirty"], json!(true));
    assert_eq!(got["settings"]["sparse_infill_density"]["value"], json!("15%"));

    let job = mcp.ok("slice_start", json!({})).body;
    let done = mcp.ok("slice_wait", json!({"job_id": job["job_id"], "timeout_ms": 600000})).body;
    assert_eq!(done["state"], "finished", "{done}");
    let layers = done["result"]["layers"].as_u64().expect("layer count in the slice result");
    assert_eq!(mcp.ok("slice_status", json!({"job_id": job["job_id"]})).body["state"], "finished");
    assert_eq!(mcp.ok("slice_result", json!({})).body["layers"], json!(layers));

    let exported = mcp.ok("export_gcode", json!({"path": "~/AISlicer/out/cube.gcode", "overwrite": true})).body;
    assert!(exported["bytes"].as_u64().unwrap() > 0);
    assert_eq!(mcp.err("export_gcode", json!({"path": "~/AISlicer/out/cube.gcode"})), "PRECONDITION_FAILED");

    let first10 = mcp.ok("render_preview", json!({"layers": {"from": 1, "to": 10}, "camera": "top", "width": 800, "height": 600}));
    let all = mcp.ok("render_preview", json!({"camera": "top", "width": 800, "height": 600}));
    let model = mcp.ok("render_model", json!({"camera": "iso"}));
    assert_eq!(first10.body["layers"]["to"], json!(10));
    for (name, r, w, h) in [("preview_1_10_top", &first10, 800, 600), ("preview_all_top", &all, 800, 600), ("model_iso", &model, 1024, 768)] {
        assert_eq!(r.images.len(), 1, "{name}: one image");
        fs::write(run.dir.join(format!("{name}.png")), &r.images[0]).unwrap();
        let (pw, ph, drawn) = png_stats(&r.images[0]);
        assert_eq!((pw, ph), (w, h), "{name}: size");
        assert!(drawn > (w * h / 50) as usize, "{name}: only {drawn} pixels differ from the background");
    }
    assert_ne!(first10.images[0], all.images[0], "layers 1-10 and all layers render the same picture");

    // The core serves only the Unix socket: AISlicer has no TCP listener.
    let ss = Command::new("ss").arg("-ltnpH").output().expect("run ss");
    let listeners = String::from_utf8_lossy(&ss.stdout);
    assert!(!listeners.contains(&format!("pid={},", app.0.id())), "AISlicer listens on TCP:\n{listeners}");
    // A client with the wrong token is refused at the handshake.
    let wrong = run.dir.join("wrong_token");
    fs::write(&wrong, "0".repeat(64)).unwrap();
    fs::set_permissions(&wrong, std::os::unix::fs::PermissionsExt::from_mode(0o600)).unwrap();
    let refused = Mcp::start(&adapter, &socket, &wrong).call("aislicer_status", json!({}));
    assert!(refused.is_error, "a wrong token was accepted: {}", refused.body);
    assert!(refused.body["error"].as_str().unwrap_or_default().contains("core error -32001"), "{}", refused.body);

    // No dialog was shown to the user, nor answered on the agent's behalf.
    assert_eq!(mcp.ok("app_info", json!({})).body["dialogs"], dialogs_before, "a dialog appeared");
    drop(mcp);
    drop(app);
    drop(xvfb);
    let _ = fs::remove_dir_all(&rt);

    let log: String = fs::read_dir(run.data.join("log")).unwrap()
        .map(|e| String::from_utf8_lossy(&fs::read(e.unwrap().path()).unwrap()).into_owned()).collect();
    assert!(log.contains("snapshot name AI: model.import"), "no undo step named AI: model.import");

    let gui = fs::read_to_string(run.home.join("AISlicer/out/cube.gcode")).unwrap();
    let cli = oracle_gcode(&bin, &run);
    for (side, gcode) in [("exported", &gui), ("oracle", &cli)] {
        assert!(gcode.contains("; layer_height = 0.28"), "{side} G-code lacks layer_height = 0.28");
        assert!(gcode.contains("; sparse_infill_density = 15%"), "{side} G-code lacks sparse_infill_density = 15%");
    }
    assert_eq!(layer_changes(&gui), layer_changes(&cli), "layer count differs from the CLI oracle");
    assert_eq!(layer_changes(&gui) as u64, layers, "slice result layers differ from the exported G-code");
    println!("run {index}: {layers} layers, as the CLI");
}

#[test]
#[ignore = "needs a built AISlicer, aislicer-mcp and Xvfb"]
fn m1_scenario() {
    let runs: usize = std::env::var("AISLICER_E2E_RUNS").ok().and_then(|v| v.parse().ok()).unwrap_or(1);
    for i in 0..runs {
        scenario(i);
    }
}
