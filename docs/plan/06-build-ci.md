# 06 Build and CI

Pinned to upstream `3838002`. The build script is `build_linux.sh` (not `BuildLinux.sh`).

## Machine

This machine: Ubuntu, 12 cores, 31 GB RAM, 393 GB free disk. `build_linux.sh` refuses to run with
10 GB or less available RAM or 10 GB or less free disk (`check_available_memory_and_disk`, lines
172-190); both are well clear.

## First build

Commands that worked on this machine (2026-11-18/19). Homebrew (`/home/linuxbrew/.linuxbrew`) is on
the user's `PATH`; left there, CMake links Homebrew's EXPAT and OpenSSL into the dependencies. Every
build command therefore runs with a system-only `PATH` and ignores the Homebrew prefix:

```bash
cd /home/ivan/ClaudeSlicer
./build_linux.sh -u     # system packages with apt (asks for sudo)

# dependencies into deps/build
env -u CMAKE_PREFIX_PATH -u PKG_CONFIG_PATH PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
  ./build_linux.sh -cdL -- -DCMAKE_IGNORE_PREFIX_PATH=/home/linuxbrew/.linuxbrew

# app and tests into build/ (GNU ld, see below)
env -u CMAKE_PREFIX_PATH -u PKG_CONFIG_PATH PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
  ./build_linux.sh -st -- -DCMAKE_IGNORE_PREFIX_PATH=/home/linuxbrew/.linuxbrew
```

**Do not combine `-L` (lld) with GCC for the app.** oneTBB 2021.5.0 always compiles with `-flto`
under GCC (`deps/build/dep_TBB-prefix/src/dep_TBB/cmake/compilers/GNU.cmake:68`; the
`TBB_ENABLE_IPO=OFF` passed by `deps/TBB/TBB.cmake` is not an option in that version), so
`libtbb.a` contains GCC LTO bytecode that lld cannot read: the link fails with undefined
`tbb::detail::r1::*` and `scalable_malloc`. GNU ld reads it through
`/usr/lib/bfd-plugins/liblto_plugin.so`. Use either GCC with the default linker (as above) or Clang
with lld for everything (`-lL`, as upstream CI does). `-L` for the dependency build alone is harmless.

Useful flags (from `build_linux.sh` usage text): `-j N` cores, `-J N` dependencies in parallel, `-e`
RelWithDebInfo (build-dbginfo/), `-b` Debug (build-dbg/), `-L` lld, `-l` Clang, `-p` disable
precompiled headers (better ccache hit rate after header edits), `-g` run inside a Docker/Podman
Ubuntu 24.04 image that matches the GitHub Actions runner, `-i` AppImage, `-c` clean.

Measured on this machine (12 cores, no ccache):

| Step | Measured |
|---|---|
| `-d` dependencies | 19 min 12 s (211 steps) |
| `-st` app + tests, GCC + GNU ld (compile objects reused from a failed lld attempt) | 12 min 16 s; a cold build will be longer |
| Upstream test suites (`libslic3r`, `fff_print`, `sla_print`, `libnest2d`, `filament_group`) | 3,444 test cases, all pass (5 skipped as upstream) |
| Disk | `deps/build` 6.5 GB, `build` 8.1 GB |
| Full `ctest -C Release` | 7 min 22 s; all pass except `Http digest authentication` (labelled `NotWorking`, network-dependent, passes on rerun) |
| GUI first start under Xvfb (software GL) | about 90 s to the setup wizard; creates `~/.config/AISlicer/` with `AISlicer.conf`, `system/`, `user/` |

At startup, the GUI shows a modal dialog asking whether to use the system SSL certificate
(`/etc/ssl/certs/ca-certificates.crt`). That dialog blocks any unattended run. Setting
`SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt` skips it, so the E2E harness sets it.

The Linux binary is `build/src/Release/orca-slicer` (upstream already sets that output name); the
package is `build/package`. Install `ccache` for faster rebuilds.

## Windows build

Native MSVC build with `build_win.bat` (measured on a Windows 11 PC, 32 GB RAM, kept under 8 GB
for development). Prerequisites:

- Visual Studio Build Tools 2022 with MSVC 14.44 and the Windows SDK 10.0.26100. Its bundled CMake
  (3.31) and Ninja are enough; no separate CMake install is needed. They live in
  `Common7\IDE\CommonExtensions\Microsoft\CMake\{CMake\bin,Ninja}` under the Build Tools folder and
  must be on `PATH`.
- Strawberry Perl, for OpenSSL's `Configure`. The Perl that ships with Git (MSYS) does not work for
  the MSVC targets. Its installer (also what `build_win.bat -u` runs through WinGet) is a
  per-machine MSI and needs administrator rights once.
- Git, and Rust with the MSVC toolchain (`rustup`, per user) for the adapter and the E2E crate.

Commands that worked, from PowerShell (call the script by its full path: `cmd` started from
PowerShell does not inherit `Set-Location`):

```powershell
$cm = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake'
$env:Path = [Environment]::GetEnvironmentVariable('Path','Machine') + ';' + [Environment]::GetEnvironmentVariable('Path','User') + ";$cm\CMake\bin;$cm\Ninja"
cmd /c "C:\dev\AISlicer\build_win.bat -d -j 4"            # dependencies into deps\build
cmd /c "C:\dev\AISlicer\build_win.bat -s --tests -j 4"    # app and tests into build\
ctest --test-dir C:\dev\AISlicer\build\tests -C Release -L AISlicer --output-on-failure
```

With the Visual Studio generator `-j 4` sets `CL_MPCount=4` and MSBuild builds one project at a
time, so at most four compilers run; that stays under 8 GB.

The path-policy test "Short 8.3 names of closed folders are refused" needs short names on the
volume that holds `%TEMP%`. Where that volume has them turned off (C: on this PC) it is skipped
with a message; to run it, point `TMP` and `TEMP` at a folder on a volume that has them (D: here)
before `ctest`.

| Step | Measured |
|---|---|
| `-d` dependencies | 36 min 28 s |
| `-s --tests` app and tests, first build | 50 min 18 s |
| `OrcaSlicer` after a change in `src/aislicer/` (`cmake --build build --config Release --target OrcaSlicer`) | 35 s |
| Disk | `deps\build` 7.1 GB, `build` 16 GB |

The app is `build\src\Release\orca-slicer.exe` (most of the code is in `OrcaSlicer.dll` next to
it). Start it with MCP enabled with `$env:AISLICER_MCP = "1"` before launching it; its data folder
is `%APPDATA%\AISlicer` unless `--datadir` is given.

## Linux reference build in WSL2

On a Windows machine the Linux build and the Linux E2E suites run in WSL2 (Ubuntu 24.04) with the
same commands as above. Things WSL needs on top of a plain Ubuntu:

- **The `en_US.UTF-8` locale must exist** (`sudo locale-gen en_US.UTF-8`). Without it AISlicer
  blocks at startup on a modal "Switching language failed" dialog, so every E2E run times out.
- **`x11-utils`** for `xwininfo`, which the E2E harness uses to find windows under Xvfb.
- **WSLg off**: `guiApplications=false` under `[wsl2]` in `%UserProfile%\.wslconfig`. WSLg mounts
  `/tmp/.X11-unix` read-only, so Xvfb cannot create its socket there and the harness never gets a
  display.
- **A RAM cap**: `memory=8GB` in the same section keeps a parallel build from starving Windows.
  Build with `-j 4` and one link at a time (`-DCMAKE_JOB_POOLS=link=1 -DCMAKE_JOB_POOL_LINK=link`),
  and never at the same time as a Windows build.
- Run commands from Windows with `wsl -d Ubuntu-24.04 --exec bash -lc '...'`. Without `--exec`, WSL
  hands the line to a shell first, which expands `$variables` before `bash -lc` sees them.
- Keep the tree in the Linux file system (`~/AISlicer`), not under `/mnt/c`, where builds are much
  slower. A Linux worktree can fetch a branch from the Windows clone
  (`git fetch /mnt/c/dev/AISlicer <branch>`).

## Dev loop

```bash
# Configure once with RelWithDebInfo for debuggable but fast code
./build_linux.sh -e -s      # with the clean PATH shown above; no -L with GCC

# Rebuild only the app after editing src/aislicer/
cmake --build build-dbginfo --config RelWithDebInfo --target OrcaSlicer   # same PATH caveat

# Run against a throwaway data dir so the real profile is never touched
AISLICER_MCP=1 build-dbginfo/src/RelWithDebInfo/orca-slicer --datadir /tmp/aislicer-dev
```

- Enable `ccache` (`build_linux.sh` passes `CMAKE_CCACHE_ARGS` when ccache is installed).
- Keep AISlicer code out of headers that `Plater.hpp`, `GUI_App.hpp` or `GLCanvas3D.hpp` include, so
  editing it never triggers a full rebuild. Only `.cpp` files in `src/aislicer/` include those
  upstream headers.
- Rust adapter: `cargo test --manifest-path tools/aislicer-mcp/Cargo.toml` runs against a mock core
  without rebuilding the app; `cargo build --release` produces `target/release/aislicer-mcp`.
- E2E: `cargo test --release --manifest-path tests/aislicer-e2e/Cargo.toml -- --ignored` (needs the built app, the adapter and `Xvfb`, which the test starts itself; `AISLICER_E2E_RUNS=20` repeats the scenario).
  The harness waits on events, not delays, so suites from different checkouts can run on one
  machine at once. Two suites in one checkout cannot, because each run starts by deleting its
  `.artifacts/run-<n>` folder. Startup works like this:
  - Xvfb picks a free display itself (`-displayfd`) and reports it once it accepts clients.
    Choosing a display by checking `/tmp/.X11-unix` races with another Xvfb starting meanwhile.
  - The app counts as ready once a connect to the MCP socket succeeds. The socket file
    appears at `bind()`, before `listen()`.
  - The first run copies the vendor profiles into `.artifacts/system_cache`, which takes minutes
    on this disk, and later runs reuse that copy. It is written under a temporary name and
    renamed, so a run that fails during the copy leaves no partial cache behind.

  Besides the scenario, each run checks three M1 acceptance items. AISlicer must have no TCP
  listener (`ss -ltnp`). A client with a wrong token must be refused with `-32001`. The undo
  stack must hold a step named `AI: model.import`, which the harness reads from the debug log.
  It sets `log_severity_level` to `debug` for this. A client of another UID is not checked live,
  because that needs a second user account; a user namespace does not help, since `SO_PEERCRED`
  reports the kernel UID. `tests/aislicer` checks the permissions that keep other users out:
  socket mode 0600 inside a 0700 folder. The core also compares the peer UID (`RpcServer.cpp`,
  `peer_is_same_user`).
- E2E on Windows: the same `cargo test` command, from a normal (not elevated) shell. There is no
  Xvfb; AISlicer opens on the desktop and the harness clicks and types with real input, so nobody
  may use the PC while a suite runs, and suites run one at a time. `m3_plates_output` clicks the
  plate thumbnail and the Export button at fixed offsets in the main window, which hold at 100 %
  display scale (the window opens at the same 1200 x 800 client size as under Xvfb). The pipe is
  `\\.\pipe\aisl-<suite>-<pid>`; the no-TCP check reads `netstat -ano`. A client of another user is
  again not checked live; `tests/aislicer` checks the owner-only DACL, the refusal of a squatted
  pipe name, and the SID comparison (`win::process_is_current_user`) with the System process.
- Moonraker container (`m5_printers`): the suite starts a simulated Klipper printer with Moonraker
  from the maintained image `ghcr.io/mainsail-crew/virtual-klipper-printer` (Klipper on simulavr,
  Moonraker on port 7125, about 250 MB, about 220 MB of RAM, ready after about 25 s) and removes it
  at the end:

  ```bash
  docker pull ghcr.io/mainsail-crew/virtual-klipper-printer:latest      # once
  docker run -d --name aislicer-e2e-moonraker -p 127.0.0.1:7125:7125       ghcr.io/mainsail-crew/virtual-klipper-printer:latest              # what the suite runs
  docker rm -f aislicer-e2e-moonraker                                   # what it runs at the end
  ```

  In WSL Docker runs inside the distribution (user in the `docker` group). With
  `AISLICER_E2E_MOONRAKER=host:port` the suite uses a Moonraker that is already running instead,
  for example the WSL container from the Windows build (WSL forwards `127.0.0.1` ports to Windows).
  The printer preset points at a proxy inside the test that can slow uploads down, so
  `printer.cancel_upload` meets an upload in flight.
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
