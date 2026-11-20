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
use std::io::Read;
use std::path::Path;
use std::process::{Command, Stdio};

use aislicer_e2e::{App, Mcp, Run, app_log, presets, write_json};
use serde_json::json;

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

/// The CLI slices the cube with the same presets and the two changed settings; returns its G-code.
fn oracle_gcode(bin: &Path, run: &Run) -> String {
    let oracle = run.dir.join("oracle");
    for (kind, mut preset) in presets() {
        if kind == "process" {
            preset["layer_height"] = json!("0.28");
            preset["sparse_infill_density"] = json!("15%");
        }
        write_json(&oracle.join(format!("{kind}.json")), &preset);
    }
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
    let mut app = App::start(&format!("run-{index}"), &[]);
    let (run, bin) = (app.run.clone(), app.bin.clone());
    let mcp = &mut app.mcp;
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
    assert!(!listeners.contains(&format!("pid={},", app.app.0.id())), "AISlicer listens on TCP:\n{listeners}");
    // A client with the wrong token is refused at the handshake.
    let wrong = run.dir.join("wrong_token");
    fs::write(&wrong, "0".repeat(64)).unwrap();
    fs::set_permissions(&wrong, std::os::unix::fs::PermissionsExt::from_mode(0o600)).unwrap();
    let refused = Mcp::start(&app.adapter, &app.socket, &wrong).call("aislicer_status", json!({}));
    assert!(refused.is_error, "a wrong token was accepted: {}", refused.body);
    assert!(refused.body["error"].as_str().unwrap_or_default().contains("core error -32001"), "{}", refused.body);

    // No dialog was shown to the user, nor answered on the agent's behalf.
    assert_eq!(app.mcp.ok("app_info", json!({})).body["dialogs"], dialogs_before, "a dialog appeared");
    drop(app);

    assert!(app_log(&run).contains("snapshot name AI: model.import"), "no undo step named AI: model.import");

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
