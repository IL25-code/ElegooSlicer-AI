// SPDX-License-Identifier: AGPL-3.0-only
//! The M2 scenario (docs/plan/04-roadmap.md): every project, model, preset and filament tool, and
//! the object-scope settings, against a real AISlicer under Xvfb.
//!
//! Each mutating model tool goes through `step`, which checks that the call is exactly one undo
//! step named "AI: <tool>", that undoing it restores the model and the object list exactly, and
//! that redoing it brings the result back. The assertions after each step read the Model
//! (`project.state` objects) and the object list panel (`project.state` object_list).
//!
//! ```text
//! cargo test --release --test m2_project_model -- --ignored --nocapture
//! ```

use std::fs;
use std::thread;
use std::time::{Duration, Instant};

use aislicer_e2e::{App, CallResult, Mcp, cubes_stl, presets, type_at, user_preset, window_centre};
use serde_json::{Value, json};

const STATE_URI: &str = "aislicer://project/state";
const CONFIRM_TITLE: &str = "Confirm AI agent change";
/// Keys that move from the focused No to Yes and press it.
const ACCEPT: &[&str] = &["Shift_L+Tab", "space"];

/// The Model and the object list, as project.state reports them.
fn state(mcp: &mut Mcp) -> Value {
    let s = mcp.ok("project_state", json!({"include": "objects"})).body;
    json!({"objects": s["objects"], "object_list": s["object_list"]})
}

fn undo_labels(mcp: &mut Mcp) -> Vec<Value> {
    mcp.ok("project_history", json!({})).body["undo"].as_array().unwrap().clone()
}

/// Calls a mutating model tool and checks its undo step; returns the tool's result and the state after it.
fn step(mcp: &mut Mcp, tool: &str, args: Value, changes: bool) -> (Value, Value) {
    let before = state(mcp);
    let labels = undo_labels(mcp);
    let result = mcp.ok(tool, args).body;
    let after = state(mcp);
    let now = undo_labels(mcp);
    let label = format!("AI: {}", tool.replacen('_', ".", 1));
    assert_eq!(now.first(), Some(&json!(label)), "{tool}: the newest undo step");
    assert_eq!(now.len(), labels.len() + 1, "{tool}: one undo step, history {now:?}");
    if changes {
        assert_ne!(after, before, "{tool} changed neither the model nor the object list");
    }
    mcp.ok("project_undo", json!({}));
    assert_eq!(state(mcp), before, "{tool}: undo does not restore the model and the object list");
    mcp.ok("project_redo", json!({}));
    assert_eq!(state(mcp), after, "{tool}: redo does not restore the result");
    (result, after)
}

fn object<'a>(state: &'a Value, id: &Value) -> &'a Value {
    state["objects"].as_array().unwrap().iter().find(|o| &o["object_id"] == id).unwrap_or_else(|| panic!("no object {id} in {state}"))
}

fn ids(state: &Value) -> Vec<Value> {
    state["objects"].as_array().unwrap().iter().map(|o| o["object_id"].clone()).collect()
}

/// The object list entry of an object.
fn entry<'a>(state: &'a Value, id: &Value) -> &'a Value {
    fn find<'a>(items: &'a Value, id: &Value) -> Option<&'a Value> {
        items.as_array()?.iter().find_map(|i| {
            if i["type"] == "object" && &i["object_id"] == id { Some(i) } else { find(&i["children"], id) }
        })
    }
    find(&state["object_list"], id).unwrap_or_else(|| panic!("object {id} is not in the object list: {}", state["object_list"]))
}

fn children<'a>(entry: &'a Value, kind: &str) -> Vec<&'a Value> {
    entry["children"].as_array().map(|c| c.iter().filter(|i| i["type"] == kind).collect()).unwrap_or_default()
}

fn volume<'a>(object: &'a Value, id: &Value) -> &'a Value {
    object["volumes"].as_array().unwrap().iter().find(|v| &v["volume_id"] == id).unwrap_or_else(|| panic!("no part {id} in {object}"))
}

fn close(a: &Value, b: f64) -> bool {
    (a.as_f64().unwrap() - b).abs() < 1e-3
}

/// Runs a call that asks the user on screen and lets the question time out. Returns the error code
/// and whether the confirmation window was on the display meanwhile.
fn unanswered_confirmation(app: &mut App, tool: &str, args: Value) -> (Value, bool) {
    let (r, shown) = confirmation(app, tool, args, &[]);
    assert!(r.is_error, "{tool} should have failed: {}", r.body);
    (r.body["aislicer_code"].clone(), shown)
}

/// Calls `tool` and, once its confirmation window is on screen, types `keys` into it as the person
/// at the screen would; no keys leave it to time out. Returns the result and whether the window showed.
fn confirmation(app: &mut App, tool: &str, args: Value, keys: &'static [&'static str]) -> (CallResult, bool) {
    let display = app.display.clone();
    let watcher = thread::spawn(move || {
        let centre = window_centre(&display, CONFIRM_TITLE, Duration::from_secs(60));
        if let Some((x, y)) = centre.filter(|_| !keys.is_empty()) {
            type_at(&display, x, y, keys);
        }
        centre.is_some()
    });
    let r = app.mcp.call(tool, args);
    (r, watcher.join().unwrap())
}

fn printer_b() -> Value {
    let mut p = presets()[0].1.clone();
    p["name"] = json!("E2E Printer B");
    p["printable_height"] = json!("200");
    p
}

#[test]
#[ignore = "needs a built AISlicer, aislicer-mcp and Xvfb (the desktop on Windows)"]
fn m2_project_model() {
    let extra = [
        ("process", user_preset(json!({"type": "process", "name": "E2E Process Fine", "layer_height": "0.12",
            "initial_layer_print_height": "0.2", "compatible_printers": []}))),
        ("filament", user_preset(json!({"type": "filament", "name": "E2E PETG", "filament_type": ["PETG"], "compatible_printers": []}))),
        ("filament", user_preset(json!({"type": "filament", "name": "E2E PLA B", "filament_type": ["PLA"], "compatible_printers": []}))),
        ("machine", printer_b()),
    ];
    let mut app = App::start("m2", &extra);
    fs::write(app.run.home.join("models/two_cubes.stl"), cubes_stl(10, &[0, 30])).unwrap();
    let mcp = &mut app.mcp;

    let listed = mcp.request("tools/list", json!({}));
    let names: Vec<&str> = listed["tools"].as_array().unwrap().iter().map(|t| t["name"].as_str().unwrap()).collect();
    for want in ["project_new", "project_open", "project_save", "project_state", "project_undo", "project_redo", "project_history",
                 "model_add_part", "model_arrange", "model_auto_orient", "model_clone", "model_delete", "model_delete_part",
                 "model_duplicate", "model_export_stl", "model_fill_plate", "model_height_ranges", "model_merge", "model_rename",
                 "model_set_filament", "model_set_part_type", "model_set_printable", "model_split", "model_transform",
                 "presets_list", "presets_active", "presets_compare", "presets_select", "presets_save", "presets_delete",
                 "presets_discard_changes", "filaments_set_count", "filaments_set_color", "settings_reset", "settings_dirty"] {
        assert!(names.contains(&want), "tool {want} missing from {names:?}");
    }
    let dialogs_before = mcp.ok("app_info", json!({})).body["dialogs"].clone();

    // The project state resource, and its change notifications.
    let resources = mcp.request("resources/list", json!({}));
    assert!(resources["resources"].as_array().unwrap().iter().any(|r| r["uri"] == STATE_URI), "{resources}");
    let read = mcp.request("resources/read", json!({"uri": STATE_URI}));
    let doc: Value = serde_json::from_str(read["contents"][0]["text"].as_str().unwrap()).unwrap();
    assert_eq!(doc["objects"], json!([]));
    mcp.request("resources/subscribe", json!({"uri": STATE_URI}));

    // --- Objects ---
    let (r, s) = step(mcp, "model_import", json!({"paths": ["~/models/cube.stl"]}), true);
    let a = r["objects"][0]["object_id"].clone();
    entry(&s, &a);

    let (_, s) = step(mcp, "model_rename", json!({"object_id": a, "name": "Cube A"}), true);
    assert_eq!(object(&s, &a)["name"], "Cube A");
    assert_eq!(entry(&s, &a)["name"], "Cube A");
    assert_eq!(mcp.err("model_rename", json!({"object_id": a, "name": "a/b"})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("model_rename", json!({"object_id": 999999999, "name": "x"})), "NOT_FOUND");

    let x0 = object(&s, &a)["instances"][0]["transform"]["offset"][0].as_f64().unwrap();
    let (_, s) = step(mcp, "model_transform", json!({"target": {"object_id": a}, "translate": [10, 0, 0]}), true);
    assert!(close(&object(&s, &a)["instances"][0]["transform"]["offset"][0], x0 + 10.0), "{}", object(&s, &a));
    let (_, s) = step(mcp, "model_transform", json!({"target": {"object_id": a}, "rotate_deg": [0, 0, 30]}), true);
    assert!(close(&object(&s, &a)["instances"][0]["transform"]["rotation_deg"][2], 30.0), "{}", object(&s, &a));
    let (_, s) = step(mcp, "model_transform", json!({"target": {"object_id": a}, "scale": 1.5}), true);
    assert!(close(&object(&s, &a)["instances"][0]["transform"]["scale"][0], 1.5), "{}", object(&s, &a));
    step(mcp, "model_transform", json!({"target": {"object_id": a}, "mirror": "x"}), true);

    let (_, s) = step(mcp, "model_duplicate", json!({"object_id": a, "count": 1}), true);
    let instances = object(&s, &a)["instances"].as_array().unwrap().clone();
    assert_eq!(instances.len(), 2);
    assert_eq!(children(entry(&s, &a), "instances").len(), 1, "{}", entry(&s, &a));

    let (_, s) = step(mcp, "model_set_printable", json!({"object_id": a, "instance_id": instances[1]["instance_id"], "printable": false}), true);
    assert_eq!(object(&s, &a)["instances"][1]["printable"], false);
    let list_instances = &children(entry(&s, &a), "instances")[0]["children"];
    assert_eq!(list_instances[1]["printable"], false, "{list_instances}");

    let (_, s) = step(mcp, "model_clone", json!({"object_ids": [a]}), true);
    let b = ids(&s).into_iter().find(|id| id != &a).expect("the clone");
    entry(&s, &b);

    // --- Parts ---
    let two = mcp.ok("filaments_set_count", json!({"count": 2})).body;
    assert_eq!(two["filaments"].as_array().unwrap().len(), 2);

    let (r, s) = step(mcp, "model_add_part", json!({"object_id": a, "type": "modifier", "shape": {"primitive": "box", "size": [5, 5, 5]}}), true);
    let modifier = r["volume_id"].clone();
    assert_eq!(volume(object(&s, &a), &modifier)["type"], "modifier");
    assert_eq!(children(entry(&s, &a), "part").len(), 2, "{}", entry(&s, &a));

    let (_, s) = step(mcp, "model_set_part_type", json!({"volume_id": modifier, "type": "negative"}), true);
    assert_eq!(volume(object(&s, &a), &modifier)["type"], "negative");

    let (r, s) = step(mcp, "model_add_part", json!({"object_id": a, "type": "part", "shape": {"primitive": "cylinder"}}), true);
    let part = r["volume_id"].clone();
    assert_eq!(volume(object(&s, &a), &part)["type"], "part");
    assert_eq!(children(entry(&s, &a), "part").len(), 3);

    let (_, s) = step(mcp, "model_set_filament", json!({"volume_id": part, "slot": 2}), true);
    assert_eq!(volume(object(&s, &a), &part)["filament"], 2);
    assert!(children(entry(&s, &a), "part").iter().any(|p| p["filament"] == 2), "{}", entry(&s, &a));
    let (_, s) = step(mcp, "model_set_filament", json!({"object_id": b, "slot": 2}), true);
    assert_eq!(entry(&s, &b)["filament"], 2);
    assert_eq!(mcp.err("model_set_filament", json!({"object_id": b, "slot": 7})), "INVALID_ARGUMENT");

    let (_, s) = step(mcp, "model_height_ranges", json!({"object_id": a, "ranges": [{"z_min": 0, "z_max": 5, "settings": {"layer_height": 0.1}}]}), true);
    let ranges = &object(&s, &a)["height_ranges"];
    assert_eq!(ranges[0]["settings"]["layer_height"], json!(0.1), "{ranges}");
    assert_eq!(children(entry(&s, &a), "layers").len(), 1, "{}", entry(&s, &a));
    assert_eq!(mcp.err("model_height_ranges", json!({"object_id": a, "ranges": [{"z_min": 0, "z_max": 5}, {"z_min": 4, "z_max": 8}]})),
               "INVALID_ARGUMENT");

    // --- Settings of an object, a part and a height range ---
    let had_settings = entry(&s, &a)["has_settings"].clone();
    let (_, s) = step(mcp, "settings_set", json!({"values": {"wall_loops": 3}, "scope": {"object_id": a}}), true);
    assert_eq!(object(&s, &a)["config"]["wall_loops"], 3);
    assert_eq!(entry(&s, &a)["has_settings"], true, "{}", entry(&s, &a));
    let (_, s) = step(mcp, "settings_set", json!({"values": {"sparse_infill_density": "40%"}, "scope": {"object_id": a, "volume_id": part}}), true);
    assert_eq!(volume(object(&s, &a), &part)["config"]["sparse_infill_density"], "40%");
    assert!(children(entry(&s, &a), "part").iter().any(|p| p["name"] == "Generic-Cylinder" && p["has_settings"] == true), "{}", entry(&s, &a));
    let (_, s) = step(mcp, "settings_set", json!({"values": {"sparse_infill_density": "50%"}, "scope": {"object_id": a, "layer_range": [0, 5]}}), true);
    assert_eq!(object(&s, &a)["height_ranges"][0]["settings"]["sparse_infill_density"], "50%");
    let got = mcp.ok("settings_get", json!({"keys": ["wall_loops", "layer_height"], "scope": {"object_id": a}})).body;
    assert_eq!(got["settings"]["wall_loops"], json!({"value": 3, "is_set": true}));
    assert_eq!(got["settings"]["layer_height"]["is_set"], false);
    assert_eq!(got["settings"]["layer_height"]["value"], json!(0.2));
    assert_eq!(mcp.err("settings_set", json!({"values": {"printable_height": 100}, "scope": {"object_id": a}})), "INVALID_ARGUMENT");
    assert_eq!(mcp.err("settings_set", json!({"values": {"extruder": 2}, "scope": {"object_id": a}})), "INVALID_ARGUMENT");
    let (_, s) = step(mcp, "settings_reset", json!({"keys": ["wall_loops"], "scope": {"object_id": a}}), true);
    assert!(object(&s, &a)["config"].get("wall_loops").is_none(), "{}", object(&s, &a));
    assert_eq!(entry(&s, &a)["has_settings"], had_settings);

    let (_, s) = step(mcp, "model_delete_part", json!({"volume_id": modifier}), true);
    assert_eq!(object(&s, &a)["volumes"].as_array().unwrap().len(), 2);
    assert_eq!(children(entry(&s, &a), "part").len(), 2);
    let only = object(&s, &b)["volumes"][0]["volume_id"].clone();
    assert_eq!(mcp.err("model_delete_part", json!({"volume_id": only})), "PRECONDITION_FAILED");
    assert_eq!(mcp.err("model_set_part_type", json!({"volume_id": only, "type": "modifier"})), "PRECONDITION_FAILED");

    // --- Split and merge ---
    let (r, _) = step(mcp, "model_import", json!({"paths": ["~/models/two_cubes.stl"]}), true);
    let c = r["objects"][0]["object_id"].clone();
    let before_split = ids(&state(mcp));
    let (_, s) = step(mcp, "model_split", json!({"object_id": c, "into": "objects"}), true);
    let pieces: Vec<Value> = ids(&s).into_iter().filter(|id| !before_split.contains(id)).collect();
    assert_eq!(pieces.len(), 2, "{s}");
    let (r, s) = step(mcp, "model_merge", json!({"object_ids": pieces}), true);
    let merged = r["object_id"].clone();
    assert_eq!(object(&s, &merged)["volumes"].as_array().unwrap().len(), 2);
    assert_eq!(children(entry(&s, &merged), "part").len(), 2);
    let (r, _) = step(mcp, "model_import", json!({"paths": ["~/models/two_cubes.stl"]}), true);
    let d = r["objects"][0]["object_id"].clone();
    let (_, s) = step(mcp, "model_split", json!({"object_id": d, "into": "parts"}), true);
    assert_eq!(object(&s, &d)["volumes"].as_array().unwrap().len(), 2);
    let (_, s) = step(mcp, "model_delete", json!({"object_ids": [merged, d]}), true);
    assert_eq!(ids(&s).len(), 2);

    // --- Jobs: one undo step each, the job's own snapshot folded in ---
    step(mcp, "model_arrange", json!({}), false);
    step(mcp, "model_auto_orient", json!({"object_ids": [a]}), false);
    let (_, s) = step(mcp, "model_fill_plate", json!({"object_id": b}), true);
    assert!(object(&s, &b)["instances"].as_array().unwrap().len() > 1);
    assert_eq!(children(entry(&s, &b), "instances").len(), 1);
    let (_, s) = step(mcp, "model_delete", json!({"object_ids": [b]}), true);
    assert_eq!(ids(&s), vec![a.clone()]);

    let stl = mcp.ok("model_export_stl", json!({"path": "~/out/a.stl", "object_ids": [a]})).body;
    assert!(fs::metadata(app.run.home.join("out/a.stl")).unwrap().len() > 0, "{stl}");
    let mcp = &mut app.mcp;
    assert_eq!(mcp.err("model_export_stl", json!({"path": "~/out/a.stl"})), "PRECONDITION_FAILED");
    assert_eq!(mcp.err("model_export_stl", json!({"path": "~/.config/a.stl"})), "PERMISSION_DENIED");

    // --- Project ---
    assert_eq!(mcp.err("project_save", json!({"path": "~/proj/p.stl"})), "INVALID_ARGUMENT");
    let saved = mcp.ok("project_save", json!({"path": "~/proj/p.3mf"})).body;
    assert!(std::path::Path::new(saved["path"].as_str().unwrap()).ends_with("proj/p.3mf"), "{saved}");
    let project = mcp.ok("project_state", json!({"include": "objects"})).body["project"].clone();
    assert!(project["path"].as_str().unwrap().ends_with("p.3mf"), "{project}");
    assert_eq!(project["dirty"], false);
    let saved_objects = state(mcp)["objects"].as_array().unwrap().len();

    mcp.ok("model_rename", json!({"object_id": a, "name": "Renamed"}));
    assert_eq!(mcp.err("project_new", json!({})), "CONFLICT");
    mcp.ok("project_new", json!({"discard_unsaved": true}));
    assert_eq!(state(mcp)["objects"], json!([]));

    // The saved presets inherit nothing and change G-code (layer_change_gcode), so the user decides.
    assert_eq!(mcp.err("project_open", json!({"path": "~/proj/p.3mf"})), "CONFIRMATION_REQUIRED");
    assert_eq!(state(mcp)["objects"], json!([]));
    let (code, shown) =
        unanswered_confirmation(&mut app, "project_open", json!({"path": "~/proj/p.3mf", "trust_project_gcode": true, "timeout_ms": 12000}));
    assert_eq!(code, "CONFIRMATION_DECLINED");
    assert!(shown, "no confirmation window was shown");
    let mcp = &mut app.mcp;
    assert_eq!(state(mcp)["objects"], json!([]));
    let (_, s) = step(mcp, "project_open", json!({"path": "~/proj/p.3mf", "load": "geometry_only"}), true);
    assert_eq!(s["objects"].as_array().unwrap().len(), saved_objects);

    // --- Presets ---
    let printers = mcp.ok("presets_list", json!({"preset_type": "printer"})).body;
    let names: Vec<&str> = printers["presets"].as_array().unwrap().iter().map(|p| p["name"].as_str().unwrap()).collect();
    assert!(names.contains(&"E2E Printer"), "{printers}");
    assert!(names.contains(&"E2E Printer B"), "{printers}");
    assert_eq!(mcp.ok("presets_active", json!({})).body["print"], "E2E Process");

    let layer = |mcp: &mut Mcp| mcp.ok("settings_get", json!({"keys": ["layer_height"]})).body["settings"]["layer_height"].clone();
    mcp.ok("settings_set", json!({"values": {"layer_height": 0.3}}));
    let dirty = mcp.ok("settings_dirty", json!({"preset_type": "print"})).body;
    assert!(dirty["dirty"]["print"]["keys"].as_array().unwrap().contains(&json!("layer_height")), "{dirty}");
    assert_eq!(mcp.err("presets_select", json!({"preset_type": "print", "name": "E2E Process Fine"})), "CONFLICT");
    assert_eq!(mcp.ok("presets_active", json!({})).body["print"], "E2E Process");
    assert_eq!(layer(mcp)["value"], json!(0.3));
    mcp.ok("presets_select", json!({"preset_type": "print", "name": "E2E Process Fine", "on_unsaved": "transfer"}));
    assert_eq!(mcp.ok("presets_active", json!({})).body["print"], "E2E Process Fine");
    assert_eq!(layer(mcp), json!({"value": 0.3, "preset_type": "print", "preset": "E2E Process Fine", "is_dirty": true}));
    mcp.ok("presets_select", json!({"preset_type": "print", "name": "E2E Process", "on_unsaved": "discard"}));
    assert_eq!(layer(mcp), json!({"value": 0.2, "preset_type": "print", "preset": "E2E Process", "is_dirty": false}));
    let diff = mcp.ok("presets_compare", json!({"preset_type": "print", "a": "E2E Process", "b": "E2E Process Fine"})).body;
    assert!(diff["differences"].as_array().unwrap().iter().any(|d| d["key"] == "layer_height" && d["b"] == json!(0.12)), "{diff}");

    // With one filament the sidebar switches the filament tab, so its edits are at stake.
    mcp.ok("filaments_set_count", json!({"count": 1}));
    mcp.ok("settings_set", json!({"values": {"filament_flow_ratio": "0.95"}}));
    assert_eq!(mcp.err("presets_select", json!({"preset_type": "filament", "name": "E2E PETG"})), "CONFLICT");
    // The dialog offers no transfer to a filament of another type.
    assert_eq!(mcp.err("presets_select", json!({"preset_type": "filament", "name": "E2E PETG", "on_unsaved": "transfer"})),
               "INVALID_ARGUMENT");
    mcp.ok("presets_select", json!({"preset_type": "filament", "name": "E2E PETG", "on_unsaved": "discard"}));
    assert_eq!(mcp.ok("presets_active", json!({})).body["filaments"][0]["name"], "E2E PETG");
    mcp.ok("presets_select", json!({"preset_type": "filament", "name": "E2E Filament"}));
    // To a filament of the same type the edits carry over, as the dialog's Transfer does.
    mcp.ok("settings_set", json!({"values": {"filament_flow_ratio": "0.95"}}));
    mcp.ok("presets_select", json!({"preset_type": "filament", "name": "E2E PLA B", "on_unsaved": "transfer"}));
    assert_eq!(mcp.ok("presets_active", json!({})).body["filaments"][0]["name"], "E2E PLA B");
    let ratio = mcp.ok("settings_get", json!({"keys": ["filament_flow_ratio"]})).body["settings"]["filament_flow_ratio"].clone();
    let value = if ratio["value"].is_array() { &ratio["value"][0] } else { &ratio["value"] };
    assert!(close(value, 0.95), "{ratio}");
    assert_eq!(ratio["preset"], "E2E PLA B");
    assert_eq!(ratio["is_dirty"], true);
    mcp.ok("presets_select", json!({"preset_type": "filament", "name": "E2E Filament", "on_unsaved": "discard"}));

    mcp.ok("settings_set", json!({"values": {"printable_height": 240}}));
    assert_eq!(mcp.err("presets_select", json!({"preset_type": "printer", "name": "E2E Printer B", "on_unsaved": "transfer"})),
               "INVALID_ARGUMENT");
    mcp.ok("presets_select", json!({"preset_type": "printer", "name": "E2E Printer B", "on_unsaved": "discard"}));
    let height = mcp.ok("settings_get", json!({"keys": ["printable_height"]})).body["settings"]["printable_height"].clone();
    assert!(close(&height["value"], 200.0), "{height}");
    assert_eq!(height["is_dirty"], false);
    mcp.ok("presets_select", json!({"preset_type": "printer", "name": "E2E Printer"}));

    mcp.ok("settings_set", json!({"values": {"layer_height": 0.16}}));
    assert_eq!(mcp.err("presets_save", json!({"preset_type": "print", "name": "E2E Process Fine"})), "CONFLICT");
    assert_eq!(mcp.err("presets_save", json!({"preset_type": "print", "name": "a/b"})), "INVALID_ARGUMENT");
    mcp.ok("presets_save", json!({"preset_type": "print", "name": "E2E Process Saved"}));
    assert_eq!(mcp.ok("presets_active", json!({})).body["print"], "E2E Process Saved");
    assert_eq!(layer(mcp)["is_dirty"], false);
    assert!(app.run.data.join("user/default/process/E2E Process Saved.json").exists());
    let mcp = &mut app.mcp;

    assert_eq!(mcp.err("presets_delete", json!({"preset_type": "print", "name": "E2E Process Saved"})), "PRECONDITION_FAILED");
    mcp.ok("presets_select", json!({"preset_type": "print", "name": "E2E Process"}));
    let (code, shown) =
        unanswered_confirmation(&mut app, "presets_delete", json!({"preset_type": "print", "name": "E2E Process Saved", "timeout_ms": 12000}));
    assert_eq!(code, "CONFIRMATION_DECLINED");
    assert!(shown, "no confirmation window was shown");
    let mcp = &mut app.mcp;
    let prints = mcp.ok("presets_list", json!({"preset_type": "print"})).body;
    assert!(prints["presets"].as_array().unwrap().iter().any(|p| p["name"] == "E2E Process Saved"), "the declined delete removed the preset");

    // Enter presses the focused button, which is No, so a stray key press cannot accept. The dialog
    // would wait 55 s, so a quick answer is the key's, not the timer's.
    let delete = json!({"preset_type": "print", "name": "E2E Process Saved", "timeout_ms": 60000});
    let started = Instant::now();
    let (r, shown) = confirmation(&mut app, "presets_delete", delete.clone(), &["Return"]);
    assert!(shown, "no confirmation window was shown");
    assert_eq!(r.body["aislicer_code"], "CONFIRMATION_DECLINED", "{}", r.body);
    assert!(started.elapsed() < Duration::from_secs(30), "Enter did not answer the confirmation");
    // The person moves to Yes and presses it.
    let (r, shown) = confirmation(&mut app, "presets_delete", delete, ACCEPT);
    assert!(shown, "no confirmation window was shown");
    assert!(!r.is_error, "the accepted delete failed: {}", r.body);
    let mcp = &mut app.mcp;
    let prints = mcp.ok("presets_list", json!({"preset_type": "print"})).body;
    assert!(!prints["presets"].as_array().unwrap().iter().any(|p| p["name"] == "E2E Process Saved"), "{prints}");
    assert!(!app.run.data.join("user/default/process/E2E Process Saved.json").exists());
    let mcp = &mut app.mcp;
    assert_eq!(mcp.ok("presets_active", json!({})).body["print"], "E2E Process");

    mcp.ok("settings_set", json!({"values": {"layer_height": 0.24}}));
    assert_eq!(mcp.ok("presets_discard_changes", json!({"preset_type": "print"})).body["discarded"], json!(["print"]));
    assert_eq!(layer(mcp)["value"], json!(0.2));

    let colored = mcp.ok("filaments_set_color", json!({"slot": 1, "color": "#ff0000"})).body;
    assert_eq!(colored["filaments"][0]["color"], "#FF0000");
    assert_eq!(mcp.ok("filaments_set_count", json!({"count": 3})).body["filaments"].as_array().unwrap().len(), 3);
    assert_eq!(mcp.ok("filaments_set_count", json!({"count": 1})).body["filaments"].as_array().unwrap().len(), 1);

    // Subscribers heard of the changes. No dialog reached the screen unanswered: the two confirmations,
    // checked above, are not counted, and the "Add Modifier" notices were answered by the policy.
    let updates = mcp.notifications.iter()
        .filter(|n| n["method"] == "notifications/resources/updated" && n["params"]["uri"] == STATE_URI).count();
    assert!(updates > 0, "no resource update notification: {:?}", mcp.notifications);
    let dialogs = mcp.ok("app_info", json!({})).body["dialogs"].clone();
    assert_eq!(dialogs["shown"], dialogs_before["shown"], "{dialogs}");

    // Opened with its settings once the person accepts its G-code, the project brings its objects back.
    mcp.ok("project_new", json!({"discard_unsaved": true}));
    let open = json!({"path": "~/proj/p.3mf", "trust_project_gcode": true, "timeout_ms": 60000});
    let (r, shown) = confirmation(&mut app, "project_open", open, ACCEPT);
    assert!(shown, "no confirmation window was shown");
    assert!(!r.is_error, "the accepted open failed: {}", r.body);
    let mcp = &mut app.mcp;
    assert_eq!(state(mcp)["objects"].as_array().unwrap().len(), saved_objects);
    let project = mcp.ok("project_state", json!({"include": "objects"})).body["project"].clone();
    assert!(project["path"].as_str().unwrap().ends_with("p.3mf"), "{project}");
}
