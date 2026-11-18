# 06 Build and CI

Pinned to upstream `3838002`. The build script is `build_linux.sh` (not `BuildLinux.sh`).

## Machine

This machine: Ubuntu, 12 cores, 31 GB RAM, 393 GB free disk. `build_linux.sh` refuses to run with
10 GB or less available RAM or 10 GB or less free disk (`check_available_memory_and_disk`, lines
172-190); both are well clear.

## First build

```bash
cd /home/ivan/ClaudeSlicer
./build_linux.sh -u          # installs system packages with apt (asks for sudo)
./build_linux.sh -dL         # builds dependencies into deps/build (Ninja), lld linker
./build_linux.sh -stL        # builds OrcaSlicer (AISlicer) and the tests into build/
```

Useful flags (from `build_linux.sh` usage text): `-j N` cores, `-J N` dependencies in parallel, `-e`
RelWithDebInfo (build-dbginfo/), `-b` Debug (build-dbg/), `-L` lld, `-l` Clang, `-p` disable
precompiled headers (better ccache hit rate after header edits), `-g` run inside a Docker/Podman
Ubuntu 24.04 image that matches the GitHub Actions runner, `-i` AppImage, `-c` clean.

Estimated times on this machine (estimates, not measured; M0 records the real numbers in this file):

| Step | Estimate |
|---|---|
| `-u` system packages | 5 to 10 min |
| `-d` dependencies (Boost, wxWidgets, OCCT, OpenCV, CGAL, OpenVDB, TBB, Python, ...) | 45 to 90 min, once |
| `-s` full app build | 30 to 60 min |
| `-t` tests | 10 to 20 min extra |
| Incremental: one file in `src/aislicer/` + relink | 1 to 3 min (link dominates; use `-L`) |
| Incremental: a header included by `Plater.hpp` | 10 to 30 min |

Expected disk use: 25 to 40 GB for deps plus one build configuration (estimate).

## Dev loop

```bash
# Configure once with RelWithDebInfo for debuggable but fast code
./build_linux.sh -eL -s

# Rebuild only the app after editing src/aislicer/
cmake --build build-dbginfo --config RelWithDebInfo --target OrcaSlicer

# Run against a throwaway data dir so the real profile is never touched
AISLICER_MCP=1 <built binary> --datadir /tmp/aislicer-dev
```

The exact output path of the built binary under `build*/` is recorded in M0.

- Enable `ccache` (`build_linux.sh` passes `CMAKE_CCACHE_ARGS` when ccache is installed).
- Keep AISlicer code out of headers that `Plater.hpp`, `GUI_App.hpp` or `GLCanvas3D.hpp` include, so
  editing it never triggers a full rebuild. Only `.cpp` files in `src/aislicer/` include those
  upstream headers.
- Rust adapter: `cargo test --manifest-path tools/aislicer-mcp/Cargo.toml` runs against a mock core
  without rebuilding the app; `cargo build --release` produces `target/release/aislicer-mcp`.
- E2E: `xvfb-run -a -s "-screen 0 1920x1080x24" cargo test --manifest-path tests/aislicer-e2e/Cargo.toml`.
- Upstream tests: `ctest --test-dir build/tests -C Release --output-on-failure`.

## CI for a private repository

Upstream ships 31 workflow files in `.github/workflows/`, including scheduled ones
(`ofl-ota-cronjob.yml`, `stale.yml`, `parity_nightly.yml`). On a private repo every one of them would
run on GitHub-hosted runners and consume the private-repo minute quota (the free plan includes 2,000
Linux minutes a month; check your plan). A single full dependency build is likely over an hour.

**Before the first push**, disable Actions for the repository:

```bash
gh api -X PUT repos/<owner>/AISlicer/actions/permissions -F enabled=false
```

The upstream workflow files stay in the tree untouched (no diff, no merge conflicts). When AISlicer CI
is wanted, re-enable Actions and disable each upstream workflow by name with `gh workflow disable`,
then add AISlicer's own workflow file, `.github/workflows/aislicer-ci.yml` (a new file, so it never
conflicts).

Options:

| Option | Cost | Notes |
|---|---|---|
| **A. Self-hosted runner on this machine (recommended)** | No GitHub minutes | Register a runner for the private repo only. Run jobs with `build_linux.sh -g` (container matching the hosted runner) so the host stays clean. Deps cached on local disk; ccache persistent. Xvfb available. Safe because only you can push to the private repo; never attach a self-hosted runner to a public repo. Downside: CI runs only while this machine is on. |
| B. GitHub-hosted with caching | Minutes per run | Cache `deps/build` keyed by a hash of `deps/**` (as upstream's `build_deps.yml` does with `actions/cache`); ccache in the cache too. The 10 GB per-repo cache limit is tight for deps plus ccache. Fine for a nightly build, too expensive per push. |
| C. Hybrid | Small | Hosted runner for cheap jobs (docs lint, Rust adapter tests, secret scan with gitleaks); self-hosted for the C++ build, `ctest`, and the Xvfb E2E suite. |

Recommendation: C, with A as the build backbone. Jobs:

1. `lint` (hosted): gitleaks, shellcheck on our scripts, `cargo clippy -- -D warnings` on the adapter.
2. `adapter` (hosted): `cargo test` in `tools/aislicer-mcp` (stdio end-to-end against a mock core, about 10 s).
3. `build-test` (self-hosted): build app and tests, `ctest`, AISlicer Catch2 tests.
4. `e2e` (self-hosted): Xvfb E2E suite, upload rendered PNGs and logs as artifacts on failure.
5. `sync-check` (self-hosted, manual or weekly): merge `upstream/main` into a scratch branch, build,
   run 3 and 4, report conflicts. Does not push.
