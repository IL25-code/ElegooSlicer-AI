// SPDX-License-Identifier: AGPL-3.0-only
//! The M3 cancel acceptance (docs/plan/04-roadmap.md): slice.cancel during slicing returns within
//! 2 s, 100 start/cancel cycles run without a hang (a deadlock regression test), and the app is
//! usable afterwards.
//!
//! Every cycle changes the layer height first, so each start slices the object anew rather than
//! finishing at once from the previous cycle's steps.
//!
//! ```text
//! cargo test --release --test m3_slice_cancel -- --ignored --nocapture
//! ```

use std::fs;
use std::time::{Duration, Instant};

use aislicer_e2e::{App, cubes_stl};
use serde_json::json;

const CYCLES: u64 = 100;

#[test]
#[ignore = "needs a built AISlicer, aislicer-mcp and Xvfb (the desktop on Windows)"]
fn m3_slice_cancel() {
    let mut app = App::start("m3_cancel", &[]);
    // A tall object with gyroid infill takes seconds to slice, long enough to be cancelled.
    fs::write(app.run.home.join("models/tall.stl"), cubes_stl(100, &[0])).unwrap();
    let mcp = &mut app.mcp;
    mcp.ok("model_import", json!({"paths": ["~/models/tall.stl"]}));
    mcp.ok("settings_set", json!({"values": {"sparse_infill_pattern": "gyroid", "sparse_infill_density": "40%"}}));

    let (mut cancelled, mut finished) = (0, 0);
    let mut slowest = Duration::ZERO;
    let mut total = Duration::ZERO;
    for i in 0..CYCLES {
        let layer = if i % 2 == 0 { 0.24 } else { 0.2 };
        mcp.ok("settings_set", json!({"values": {"layer_height": layer}}));
        let started = mcp.ok("slice_start", json!({})).body;
        assert_eq!(started["state"], "running", "cycle {i}: {started}");
        // Cancel at different points of the slice.
        std::thread::sleep(Duration::from_millis(50 + (i % 5) * 150));
        let t = Instant::now();
        let r = mcp.ok("slice_cancel", json!({"job_id": started["job_id"]})).body;
        let took = t.elapsed();
        slowest = slowest.max(took);
        total += took;
        assert!(took < Duration::from_secs(2), "cycle {i}: slice.cancel took {took:?}");
        match r["state"].as_str() {
            Some("cancelled") => cancelled += 1,
            Some("finished") => finished += 1,
            _ => panic!("cycle {i}: unexpected state after cancel: {r}"),
        }
        let status = mcp.ok("slice_status", json!({})).body;
        assert_ne!(status["state"], "running", "cycle {i}: the job still runs after slice.cancel: {status}");
    }
    println!("{CYCLES} start/cancel cycles: {cancelled} cancelled, {finished} finished before the cancel; \
              slice.cancel took {:.0} ms on average, {:.0} ms at most",
             total.as_secs_f64() * 1000.0 / CYCLES as f64, slowest.as_secs_f64() * 1000.0);
    assert!(cancelled >= CYCLES * 9 / 10, "only {cancelled} of {CYCLES} slices were cancelled; the object slices too fast");

    // The app is still usable: a full slice finishes and the 3D view still draws.
    let started = mcp.ok("slice_start", json!({})).body;
    let waited = mcp.ok("slice_wait", json!({"job_id": started["job_id"]})).body;
    assert_eq!(waited["state"], "finished", "{waited}");
    assert_eq!(waited["result"]["sliced"], true, "{waited}");
    assert_eq!(mcp.ok("render_model", json!({"width": 160, "height": 120})).images.len(), 1);
    // Cancelling when nothing runs reports the finished job and changes nothing.
    assert_eq!(mcp.ok("slice_cancel", json!({})).body["state"], "finished");
}
