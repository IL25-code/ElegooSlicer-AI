// SPDX-License-Identifier: AGPL-3.0-only
//! The M4 scenario (docs/plan/04-roadmap.md): painting by rule, cut, lay flat and the paint render
//! against a real AISlicer under Xvfb (on the desktop on Windows).
//!
//! Every mutating call goes through `step`, the m2 pattern: one undo step named "AI: <tool>", undo
//! restores the model, the paint (project.state reports a digest of each part's painted data) and
//! the object list exactly, and redo brings the result back.
//!
//! ```text
//! cargo test --release --test m4_gizmos -- --ignored --nocapture
//! ```

use std::fs;
use std::io::Read;
use std::path::Path;
use std::process::{Command, Stdio};

use aislicer_e2e::{App, Mcp, presets, write_json};
use serde_json::{Value, json};

fn state(mcp: &mut Mcp) -> Value {
    let s = mcp.ok("project_state", json!({"include": "objects"})).body;
    json!({"objects": s["objects"], "object_list": s["object_list"]})
}

fn undo_labels(mcp: &mut Mcp) -> Vec<Value> {
    mcp.ok("project_history", json!({})).body["undo"].as_array().unwrap().clone()
}

/// Calls a mutating tool and checks its undo step; returns the tool's result and the state after it.
fn step(mcp: &mut Mcp, tool: &str, args: Value) -> (Value, Value) {
    let before = state(mcp);
    let labels = undo_labels(mcp);
    let result = mcp.ok(tool, args).body;
    let after = state(mcp);
    let now = undo_labels(mcp);
    let label = format!("AI: {}", tool.replacen('_', ".", 1));
    assert_eq!(now.first(), Some(&json!(label)), "{tool}: the newest undo step");
    assert_eq!(now.len(), labels.len() + 1, "{tool}: one undo step, history {now:?}");
    assert_ne!(after, before, "{tool} changed neither the model, the paint nor the object list");
    mcp.ok("project_undo", json!({}));
    assert_eq!(state(mcp), before, "{tool}: undo does not restore the model, the paint and the object list");
    mcp.ok("project_redo", json!({}));
    assert_eq!(state(mcp), after, "{tool}: redo does not restore the result");
    (result, after)
}

/// A call that changes nothing: no undo step and the same state.
fn no_step(mcp: &mut Mcp, tool: &str, args: Value) -> Value {
    let before = state(mcp);
    let labels = undo_labels(mcp);
    let result = mcp.ok(tool, args).body;
    assert_eq!(undo_labels(mcp), labels, "{tool}: no undo step");
    assert_eq!(state(mcp), before, "{tool}: no change");
    result
}

fn object<'a>(state: &'a Value, id: &Value) -> &'a Value {
    state["objects"].as_array().unwrap().iter().find(|o| &o["object_id"] == id).unwrap_or_else(|| panic!("no object {id} in {state}"))
}

fn import(mcp: &mut Mcp, file: &str) -> Value {
    mcp.ok("model_import", json!({"paths": [format!("~/models/{file}")]})).body["objects"][0]["object_id"].clone()
}

fn bbox(o: &Value) -> ([f64; 3], [f64; 3]) {
    let v = |k: &str| -> [f64; 3] { std::array::from_fn(|i| o["bbox"][k][i].as_f64().unwrap()) };
    (v("min"), v("max"))
}

/// A closed prism as ASCII STL: the counter-clockwise profile `points` in the XZ plane, star-shaped
/// around its last point, extruded along Y from 0 to `depth`.
fn prism_stl(points: &[(f64, f64)], depth: f64) -> String {
    let mut s = String::from("solid prism\n");
    let mut tri = |a: [f64; 3], b: [f64; 3], c: [f64; 3]| {
        s += "facet normal 0 0 0\nouter loop\n";
        for p in [a, b, c] {
            s += &format!("vertex {} {} {}\n", p[0], p[1], p[2]);
        }
        s += "endloop\nendfacet\n";
    };
    let n = points.len();
    let at = |i: usize, y: f64| [points[i % n].0, y, points[i % n].1];
    // The end caps, fanned from the last point: counter-clockwise seen from -Y at y = 0.
    for i in 1..n - 1 {
        tri(at(n - 1, 0.), at(i - 1, 0.), at(i, 0.));
        tri(at(n - 1, depth), at(i, depth), at(i - 1, depth));
    }
    for i in 0..n {
        let (a0, b0, a1, b1) = (at(i, 0.), at(i + 1, 0.), at(i, depth), at(i + 1, depth));
        tri(a0, b1, b0);
        tri(a0, a1, b1);
    }
    s + "endsolid prism\n"
}

/// The G-code's extrusions: (feature, tool, x, y, z, e) for every move that extrudes along a path.
fn extrusions(gcode: &str) -> Vec<(String, i32, f64, f64, f64, f64)> {
    let (mut feature, mut tool, mut relative) = (String::new(), 0, true);
    let (mut x, mut y, mut z, mut e) = (0., 0., 0., 0.);
    let mut out = Vec::new();
    for line in gcode.lines() {
        let line = line.trim();
        if let Some(f) = line.strip_prefix(";TYPE:").or_else(|| line.strip_prefix("; FEATURE: ")) {
            feature = f.trim().to_owned();
            continue;
        }
        let code = line.split(';').next().unwrap().trim();
        if code == "M83" {
            relative = true;
        } else if code == "M82" {
            relative = false;
        } else if code.starts_with("G92") && code.contains('E') {
            e = 0.;
        } else if let Some(t) = code.strip_prefix('T').and_then(|t| t.parse::<i32>().ok()) {
            tool = t;
        } else if ["G0 ", "G1 ", "G2 ", "G3 "].iter().any(|g| code.starts_with(g)) {
            let mut de = 0.;
            // An unretract (E alone) is not a path; it happens wherever the last travel ended.
            let path = code.contains('X') || code.contains('Y');
            for word in code.split_whitespace().skip(1) {
                let v = word[1..].parse::<f64>().unwrap_or(0.);
                match &word[..1] {
                    "X" => x = v,
                    "Y" => y = v,
                    "Z" => z = v,
                    "E" => {
                        de = if relative { v } else { v - e };
                        if !relative {
                            e = v;
                        }
                    }
                    _ => {}
                }
            }
            if de > 0. && path {
                out.push((feature.clone(), tool, x, y, z, de));
            }
        }
    }
    out
}

fn slice_gcode(mcp: &mut Mcp, home: &Path, name: &str) -> String {
    let started = mcp.ok("slice_start", json!({})).body;
    let waited = mcp.ok("slice_wait", json!({"job_id": started["job_id"], "timeout_ms": 600000})).body;
    assert_eq!(waited["state"], "finished", "{waited}");
    mcp.ok("export_gcode", json!({"path": format!("~/out/{name}.gcode")}));
    fs::read_to_string(home.join(format!("out/{name}.gcode"))).unwrap()
}

fn is_support(feature: &str) -> bool {
    feature.to_ascii_lowercase().starts_with("support")
}

fn inside(p: (f64, f64), b: &([f64; 3], [f64; 3]), margin: f64) -> bool {
    p.0 >= b.0[0] - margin && p.0 <= b.1[0] + margin && p.1 >= b.0[1] - margin && p.1 <= b.1[1] + margin
}

/// The matrix of the transform at `path` in an object of project.state, as rows of [r r r t].
fn matrix(o: &Value, path: &str) -> [[f64; 4]; 3] {
    let m = &o.pointer(path).unwrap()["transform"]["matrix"];
    std::array::from_fn(|r| std::array::from_fn(|c| m[r * 4 + c].as_f64().unwrap()))
}

/// The linear part of `m` applied to a direction.
fn apply(m: &[[f64; 4]; 3], d: [f64; 3]) -> [f64; 3] {
    std::array::from_fn(|r| m[r][0] * d[0] + m[r][1] * d[1] + m[r][2] * d[2])
}

/// The upstream CLI lays the wedge on its largest face (--ground-largest-face: the Lay on face
/// gizmo's candidate faces and rotation); returns the rotation of its 3MF build item, as rows.
fn cli_largest_face_rotation(bin: &Path, run_dir: &Path, stl: &Path) -> [[f64; 3]; 3] {
    let oracle = run_dir.join("oracle");
    for (kind, preset) in presets() {
        write_json(&oracle.join(format!("{kind}.json")), &preset);
    }
    // Without --slice the CLI does not create the output folder.
    fs::create_dir_all(oracle.join("out")).unwrap();
    let status = Command::new(bin)
        .arg("--datadir").arg(oracle.join("data"))
        .arg("--load-settings").arg(format!("{};{}", oracle.join("machine.json").display(), oracle.join("process.json").display()))
        .arg("--load-filaments").arg(oracle.join("filament.json"))
        .arg("--ground-largest-face")
        .arg("--outputdir").arg(oracle.join("out"))
        .args(["--export-3mf", "out.3mf"]).arg(stl)
        .stdout(fs::File::create(oracle.join("cli.log")).unwrap())
        .stderr(Stdio::null())
        .status()
        .unwrap();
    assert!(status.success(), "CLI oracle failed: {status}");
    let mut archive = zip::ZipArchive::new(fs::File::open(oracle.join("out/out.3mf")).unwrap()).unwrap();
    let mut model = String::new();
    archive.by_name("3D/3dmodel.model").unwrap().read_to_string(&mut model).unwrap();
    let item = &model[model.find("<item ").expect("a build item")..];
    let t = &item[item.find("transform=\"").unwrap() + 11..];
    let v: Vec<f64> = t[..t.find('"').unwrap()].split_whitespace().map(|x| x.parse().unwrap()).collect();
    // 3MF matrices multiply row vectors (v' = v M), so the rotation's rows are M's columns.
    std::array::from_fn(|r| std::array::from_fn(|c| v[c * 3 + r]))
}

/// Width, height and RGB of each pixel.
fn png_pixels(png: &[u8]) -> (u32, u32, Vec<[u8; 3]>) {
    let mut decoder = png::Decoder::new(png);
    decoder.set_transformations(png::Transformations::EXPAND);
    let mut reader = decoder.read_info().unwrap();
    let mut buf = vec![0; reader.output_buffer_size()];
    let info = reader.next_frame(&mut buf).unwrap();
    let channels = info.color_type.samples();
    let pixels = buf[..info.buffer_size()].chunks(channels).map(|p| [p[0], p[1], p[2]]).collect();
    (info.width, info.height, pixels)
}

/// Red well above green and blue: the painting gizmo's blocker colour, not the grey of unpainted facets.
fn reddish(p: [u8; 3]) -> bool {
    i32::from(p[0]) - i32::from(p[1].max(p[2])) > 50
}

#[test]
#[ignore = "needs a built AISlicer, aislicer-mcp and Xvfb (the desktop on Windows)"]
fn m4_gizmos() {
    let mut app = App::start("m4", &[]);
    let home = app.run.home.clone();
    let models = home.join("models");
    // A column with an arm: the arm's underside (z = 15, x 10..30, 10 deep) overhangs.
    let gamma = [(0., 0.), (10., 0.), (10., 15.), (30., 15.), (30., 20.), (0., 20.)];
    fs::write(models.join("gamma_a.stl"), prism_stl(&gamma, 10.)).unwrap();
    fs::write(models.join("gamma_b.stl"), prism_stl(&gamma, 10.)).unwrap();
    // A wedge whose slope (632 mm²) is larger than its back (600 mm²) and its base (200 mm²).
    fs::write(models.join("wedge.stl"), prism_stl(&[(0., 0.), (10., 0.), (0., 30.)], 20.)).unwrap();
    let (bin, run_dir) = (app.bin.clone(), app.run.dir.clone());
    let mcp = &mut app.mcp;

    let listed = mcp.request("tools/list", json!({}));
    let names: Vec<&str> = listed["tools"].as_array().unwrap().iter().map(|t| t["name"].as_str().unwrap()).collect();
    for want in ["paint_supports", "paint_seam", "paint_color", "paint_fuzzy_skin", "paint_clear", "paint_stats", "model_cut",
                 "model_lay_flat", "render_paint"] {
        assert!(names.contains(&want), "tool {want} missing from {names:?}");
    }

    // --- 1. Supports only under the painted area ---
    let a = import(mcp, "gamma_a.stl");
    let b = import(mcp, "gamma_b.stl");
    // Imports land at the plate's centre; B goes 40 mm behind A.
    mcp.ok("model_transform", json!({"target": {"object_id": b}, "translate": [0, 40, 0]}));
    // Supports from enforcers only: support on, of a manual type.
    mcp.ok("settings_set", json!({"values": {"enable_support": true, "support_type": "normal(manual)"}}));
    let unpainted = extrusions(&slice_gcode(mcp, &home, "supports_none"));
    let support_none: f64 = unpainted.iter().filter(|m| is_support(&m.0)).map(|m| m.5).sum();
    assert_eq!(support_none, 0., "no support without painting");

    let (r, s) = step(mcp, "paint_supports", json!({"target": {"object_id": a}, "rule": {"overhang": {"max_angle_deg": 45}}, "state": "enforce"}));
    // The arm's underside, 20 x 10 mm; the base faces down too but is 10 x 10 mm.
    assert!((r["area_mm2"].as_f64().unwrap() - 300.).abs() < 1e-3, "{r}");
    assert_eq!(object(&s, &a)["volumes"][0]["painted"], json!(["supports"]));
    let stats = mcp.ok("paint_stats", json!({"target": {"object_id": a}})).body;
    assert!((stats["supports"]["enforce"]["area_mm2"].as_f64().unwrap() - 300.).abs() < 1e-3, "{stats}");
    let painted = extrusions(&slice_gcode(mcp, &home, "supports_painted"));
    let support: Vec<_> = painted.iter().filter(|m| is_support(&m.0)).collect();
    let support_e: f64 = support.iter().map(|m| m.5).sum();
    let (ba, bb) = (bbox(object(&s, &a)), bbox(object(&s, &b)));
    // The support base outline reaches about 4 mm past the arm; B is 30 mm away.
    let under_a = support.iter().filter(|m| inside((m.2, m.3), &ba, 5.)).count();
    let under_b = support.iter().filter(|m| inside((m.2, m.3), &bb, 0.)).count();
    println!("SUPPORT: unpainted {support_none:.3} mm of filament; painted {support_e:.3} mm in {} moves ({under_a} under A, {under_b} under B)",
             support.len());
    assert!(support_e > 1., "support under the painted arm: {support_e}");
    assert_eq!(under_a, support.len(), "every support move lies under the painted object");
    assert_eq!(under_b, 0, "no support under the unpainted object");
    // B's arm needs support too: automatic supports put some under both.
    mcp.ok("settings_set", json!({"values": {"support_type": "normal(auto)"}}));
    let auto: Vec<_> = extrusions(&slice_gcode(mcp, &home, "supports_auto")).into_iter().filter(|m| is_support(&m.0)).collect();
    let auto_b: f64 = auto.iter().filter(|m| inside((m.2, m.3), &bb, 0.)).map(|m| m.5).sum();
    let auto_e: f64 = auto.iter().map(|m| m.5).sum();
    println!("SUPPORT: automatic {auto_e:.3} mm, {auto_b:.3} mm of it under B");
    assert!(auto_b > 1., "B needs support as well");
    mcp.ok("settings_set", json!({"values": {"enable_support": false, "support_type": "normal(manual)"}}));

    // --- 7. Refusals ---
    let all = json!({"all": true});
    assert_eq!(mcp.err("paint_supports", json!({"target": {"object_id": 999999999}, "rule": all, "state": "enforce"})), "NOT_FOUND");
    assert_eq!(mcp.err("paint_supports", json!({"target": {"object_id": a, "volume_ids": [999999999]}, "rule": all, "state": "enforce"})), "NOT_FOUND");
    let b_part = object(&s, &b)["volumes"][0]["volume_id"].clone();
    assert_eq!(mcp.err("paint_supports", json!({"target": {"object_id": a, "volume_ids": [b_part]}, "rule": all, "state": "enforce"})), "NOT_FOUND");
    let modifier = mcp.ok("model_add_part", json!({"object_id": a, "type": "modifier", "shape": {"primitive": "box"}})).body["volume_id"].clone();
    assert_eq!(mcp.err("paint_seam", json!({"target": {"object_id": a, "volume_ids": [modifier]}, "rule": all, "state": "enforce"})), "INVALID_ARGUMENT");
    mcp.ok("project_undo", json!({}));
    assert_eq!(mcp.err("paint_supports", json!({"target": {"object_id": a}, "rule": {"overhang": {"max_angle_deg": 95}}, "state": "enforce"})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("paint_supports", json!({"target": {"object_id": a}, "rule": {"normal": {"direction": [0, 0, 1], "tolerance_deg": -1}}, "state": "enforce"})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("paint_supports", json!({"target": {"object_id": a}, "rule": {"facets": {"indices": [1000000]}}, "state": "enforce"})), "INVALID_ARGUMENT");
    let too_many: Vec<u32> = (0..100_001).collect();
    assert_eq!(mcp.err("paint_supports", json!({"target": {"object_id": a}, "rule": {"facets": {"indices": too_many}}, "state": "enforce"})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("paint_supports", json!({"target": {"object_id": a}, "rule": {"seed": {"point": [500, 500, 500], "angle_deg": 30}}, "state": "enforce"})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("paint_supports", json!({"target": {"object_id": a}, "rule": all, "state": "paint"})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("paint_color", json!({"target": {"object_id": a}, "rule": all, "slot": 2})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("paint_color", json!({"target": {"object_id": a}, "rule": all, "slot": 33})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("paint_color", json!({"target": {"object_id": a}, "rule": all, "slot": 1})), "PRECONDITION_FAILED");
    assert_eq!(mcp.err("render_paint", json!({"object_id": a, "kind": "color"})), "PRECONDITION_FAILED");
    // A rule that matches nothing paints nothing and takes no undo step.
    let none = no_step(mcp, "paint_seam", json!({"target": {"object_id": a}, "rule": {"height": {"z_min": 100, "z_max": 200}}, "state": "enforce"}));
    assert_eq!(none["facets_painted"], 0, "{none}");

    // --- 9. The paint render ---
    // The underside paint is out of sight from the iso camera; blockers on the top faces are not.
    let args = json!({"object_id": a, "kind": "supports", "width": 320, "height": 240});
    let labels = undo_labels(mcp);
    let unpainted_png = mcp.ok("render_paint", args.clone()).images.remove(0);
    assert_eq!(undo_labels(mcp), labels, "render_paint takes no undo step");
    let (w, h, before) = png_pixels(&unpainted_png);
    assert_eq!((w, h), (320, 240));
    mcp.ok("paint_supports", json!({"target": {"object_id": a}, "rule": {"normal": {"direction": [0, 0, 1], "tolerance_deg": 1}}, "state": "block"}));
    let shown = mcp.ok("render_paint", args).images.remove(0);
    let model_png = mcp.ok("render_model", json!({"width": 320, "height": 240})).images.remove(0);
    mcp.ok("project_undo", json!({}));
    fs::write(run_dir.join("paint_supports.png"), &shown).unwrap();
    fs::write(run_dir.join("paint_none.png"), &unpainted_png).unwrap();
    // The arm's top (30 x 10 mm) covers several thousand pixels in this picture; at least 1000 of
    // them must turn from grey to the blocker red.
    let (_, _, after) = png_pixels(&shown);
    let turned_red = before.iter().zip(&after).filter(|(b, a)| !reddish(**b) && reddish(**a)).count();
    let red_before = before.iter().filter(|p| reddish(**p)).count();
    println!("RENDER: {turned_red} pixels turned to the blocker colour ({red_before} red before painting)");
    assert!(turned_red >= 1000, "the painted top shows in the render: {turned_red} pixels");
    assert_ne!(shown, model_png);
    assert_eq!(state(mcp)["objects"].as_array().unwrap().len(), 2);

    // --- 5. Undo steps for the other kinds, combine modes and clear ---
    let (r, _) = step(mcp, "paint_seam", json!({"target": {"object_id": b}, "rule": {"normal": {"direction": [1, 0, 0], "tolerance_deg": 5}}, "state": "enforce"}));
    assert!(r["facets_painted"].as_u64().unwrap() >= 2, "{r}");
    let top = bbox(object(&state(mcp), &b)).1[2];
    let seed = {
        let (lo, hi) = bbox(object(&state(mcp), &b));
        json!([lo[0] + 5., (lo[1] + hi[1]) / 2., top])
    };
    step(mcp, "paint_seam", json!({"target": {"object_id": b}, "rule": {"seed": {"point": seed, "angle_deg": 5}}, "state": "block", "combine": "replace"}));
    step(mcp, "paint_fuzzy_skin", json!({"target": {"object_id": b}, "rule": {"box": {"min": [-1000, -1000, 10], "max": [1000, 1000, 1000]}}, "state": "enable"}));
    step(mcp, "paint_fuzzy_skin", json!({"target": {"object_id": b}, "rule": all, "state": "enable", "combine": "subtract"}));
    let (r, _) = step(mcp, "paint_clear", json!({"target": {"object_id": a}, "kind": "all"}));
    assert_eq!(r["cleared"], json!(["supports"]));
    no_step(mcp, "paint_clear", json!({"target": {"object_id": a}, "kind": "seam"}));

    // --- 2. Color by height: the filament change layers ---
    mcp.ok("model_delete", json!({"all": true}));
    mcp.ok("filaments_set_count", json!({"count": 2}));
    let cube = import(mcp, "cube.stl");
    let (r, s) = step(mcp, "paint_color", json!({"target": {"object_id": cube}, "rule": {"height": {"z_min": 8, "z_max": 12}}, "slot": 2}));
    // The four side walls between 8 and 12 mm, within the brush's split resolution.
    assert!((r["area_mm2"].as_f64().unwrap() - 320.).abs() < 20., "{r}");
    assert_eq!(object(&s, &cube)["volumes"][0]["painted"], json!(["color"]));
    let stats = mcp.ok("paint_stats", json!({"target": {"object_id": cube}})).body;
    assert!(stats["color"]["2"]["area_mm2"].as_f64().unwrap() > 300., "{stats}");
    assert_eq!(mcp.err("paint_color", json!({"target": {"object_id": cube}, "rule": all, "slot": 3})), "INVALID_ARGUMENT");
    let gcode = slice_gcode(mcp, &home, "color");
    let mut t1: Vec<f64> = extrusions(&gcode).iter().filter(|m| m.1 == 1 && !m.0.to_ascii_lowercase().contains("tower")).map(|m| m.4).collect();
    t1.sort_by(f64::total_cmp);
    t1.dedup_by(|x, y| (*x - *y).abs() < 1e-6);
    // Each tool change at the height of the layer it starts (the ;Z: marker), after the first layer.
    let mut changes: Vec<(String, f64)> = Vec::new();
    let mut layer = None;
    for line in gcode.lines() {
        if let Some(z) = line.strip_prefix(";Z:") {
            layer = z.trim().parse::<f64>().ok();
        }
        let code = line.split(';').next().unwrap().trim();
        if let (Some(z), true) = (layer, code == "T0" || code == "T1") {
            changes.push((code.to_owned(), z));
        }
    }
    println!("COLOR: filament 2 printed at z {:?}..{:?} ({} layers); tool changes (tool, layer z) {changes:?}", t1.first(), t1.last(), t1.len());
    assert_eq!(changes.len(), 2, "{changes:?}");
    assert_eq!(changes[0].0, "T1");
    assert!((changes[0].1 - 8.2).abs() < 1e-6, "{changes:?}");
    assert_eq!(changes[1].0, "T0");
    assert!((changes[1].1 - 12.2).abs() < 1e-6, "{changes:?}");
    let (lo, hi) = (*t1.first().expect("filament 2 printed"), *t1.last().unwrap());
    assert!((8.0..=8.41).contains(&lo), "first filament 2 layer at {lo}");
    assert!((11.79..=12.21).contains(&hi), "last filament 2 layer at {hi}");
    assert!(t1.iter().all(|z| (8.0..=12.21).contains(z)), "filament 2 only in the band: {t1:?}");

    // --- 6. All four kinds survive project.save -> project.open ---
    step(mcp, "paint_supports", json!({"target": {"object_id": cube}, "rule": {"overhang": {"max_angle_deg": 30}}, "state": "block"}));
    step(mcp, "paint_seam", json!({"target": {"object_id": cube}, "rule": {"normal": {"direction": [0, -1, 0], "tolerance_deg": 1}}, "state": "enforce"}));
    let (_, s) = step(mcp, "paint_fuzzy_skin", json!({"target": {"object_id": cube}, "rule": {"facets": {"indices": [0, 1]}}, "state": "enable"}));
    let paint = object(&s, &cube)["volumes"][0]["paint"].clone();
    assert_eq!(paint.as_object().unwrap().len(), 4, "{paint}");
    let mut stats_saved = mcp.ok("paint_stats", json!({"target": {"object_id": cube}})).body;
    mcp.ok("project_save", json!({"path": "~/proj/painted.3mf"}));
    mcp.ok("project_new", json!({"discard_unsaved": true}));
    mcp.ok("project_open", json!({"path": "~/proj/painted.3mf", "load": "geometry_only"}));
    let s = state(mcp);
    let reopened = &s["objects"][0];
    assert_eq!(reopened["volumes"][0]["paint"], paint, "the paint after save and open");
    let mut stats_open = mcp.ok("paint_stats", json!({"target": {"object_id": reopened["object_id"]}})).body;
    stats_open.as_object_mut().unwrap().remove("volumes");
    stats_saved.as_object_mut().unwrap().remove("volumes");
    assert_eq!(stats_open, stats_saved);
    // Written by the unchanged 3MF writer, with upstream's attribute for each kind.
    let mut archive = zip::ZipArchive::new(fs::File::open(home.join("proj/painted.3mf")).unwrap()).unwrap();
    let mut xml = String::new();
    for i in 0..archive.len() {
        let mut f = archive.by_index(i).unwrap();
        if f.name().ends_with(".model") {
            f.read_to_string(&mut xml).unwrap();
        }
    }
    for attr in ["paint_supports=", "paint_seam=", "paint_color=", "paint_fuzzy_skin="] {
        assert!(xml.contains(attr), "{attr} missing from the 3MF");
    }

    // --- 3. Cut by a Z plane ---
    mcp.ok("model_delete", json!({"all": true}));
    let cube = import(mcp, "cube.stl");
    assert_eq!(mcp.err("model_cut", json!({"object_id": cube, "plane": {"z": 30}})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("model_cut", json!({"object_id": cube, "plane": {"point": [0, 0, 5], "normal": [0, 0, 0]}})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("model_cut", json!({"object_id": 999999999, "plane": {"z": 5}})), "NOT_FOUND");
    let (r, s) = step(mcp, "model_cut", json!({"object_id": cube, "plane": {"z": 7}}));
    let parts = r["objects"].as_array().unwrap().clone();
    assert_eq!(parts.len(), 2, "{r}");
    let heights: Vec<f64> = parts.iter().map(|o| {
        let (lo, hi) = bbox(object(&s, &o["object_id"]));
        hi[2] - lo[2]
    }).collect();
    println!("CUT: heights {heights:?}, sum {}", heights.iter().sum::<f64>());
    assert!((heights.iter().sum::<f64>() - 20.).abs() < 1e-3, "{heights:?}");
    assert!(heights.iter().any(|h| (h - 7.).abs() < 1e-3), "{heights:?}");
    assert!(heights.iter().any(|h| (h - 13.).abs() < 1e-3), "{heights:?}");
    assert_eq!(s["objects"].as_array().unwrap().len(), 2);
    let (r, _) = step(mcp, "model_cut", json!({"object_id": parts[0]["object_id"], "plane": {"point": [0, 0, 3], "normal": [0, 0, 1]}, "keep": "lower"}));
    assert_eq!(r["objects"].as_array().unwrap().len(), 1, "{r}");

    // --- 4. Lay flat on the largest face ---
    mcp.ok("model_delete", json!({"all": true}));
    let w = import(mcp, "wedge.stl");
    assert_eq!(mcp.err("model_lay_flat", json!({"object_id": w, "face": "largest", "normal": [0, 0, -1]})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("model_lay_flat", json!({"object_id": w, "normal": [0, 0, 0]})), "INVALID_ARGUMENT");
    let (r, s) = step(mcp, "model_lay_flat", json!({"object_id": w}));
    assert!((r["face"]["area_mm2"].as_f64().unwrap() - 632.456).abs() < 0.5, "{r}");
    let o = object(&s, &w);
    let inst = matrix(o, "/instances/0");
    // The slope's outward normal (STL and mesh coordinates differ only by a translation) faces down...
    let n = 10f64.sqrt();
    let down = apply(&inst, [3. / n, 0., 1. / n]);
    assert!((down[2] + 1.).abs() < 1e-6, "the slope faces down: {down:?}");
    // ...and is the object's lowest face, at Z = 0: every facet facing straight down is the slope.
    assert!(bbox(o).0[2].abs() < 1e-3, "{o}");
    let facing_down = mcp.ok("paint_seam", json!({"target": {"object_id": w}, "rule": {"normal": {"direction": [0, 0, -1], "tolerance_deg": 0.5}}, "state": "enforce"})).body;
    mcp.ok("project_undo", json!({}));
    assert!((facing_down["area_mm2"].as_f64().unwrap() - 632.456).abs() < 0.5, "{facing_down}");
    let cli = cli_largest_face_rotation(&bin, &run_dir, &models.join("wedge.stl"));
    println!("LAY_FLAT: rotation_deg {}, matrix {inst:?}; CLI --ground-largest-face rotation {cli:?}", r["rotation_deg"]);
    for (row, cli_row) in inst.iter().zip(cli.iter()) {
        for (g, c) in row.iter().zip(cli_row.iter()) {
            assert!((g - c).abs() < 1e-6, "the rotation {inst:?} differs from the CLI's {cli:?}");
        }
    }
    let (r, s) = step(mcp, "model_lay_flat", json!({"object_id": w, "normal": [1, 0, 0]}));
    println!("LAY_FLAT by normal: {}", r["face"]);
    assert!(bbox(object(&s, &w)).0[2].abs() < 1e-3);
    step(mcp, "model_lay_flat", json!({"object_id": w, "face": "lowest_cg"}));
}
