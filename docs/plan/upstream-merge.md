# Merging a new ElegooSlicer release

How to bring a new official ElegooSlicer release (1.5.4, 1.6, ...) into ElegooSlicer AI. Our changes to
Elegoo's files are listed in [upstream-hooks.md](upstream-hooks.md); everything else of ours is in new
files that a merge does not touch. Run the steps in `C:\dev\esai` with Git Bash unless a step says
PowerShell or cmd. `<old>` is the Elegoo commit we are on now (see the top of upstream-hooks.md),
`<tag>` the release to merge, e.g. `elegoo-gh/tags/v1.5.4.2`.

Never push to Elegoo's repositories. Never push our branches or tags without the owner's yes.

## 1. Fetch Elegoo's releases (read only)

The `elegoo` remote points at an old local clone. Use `elegoo-gh`, the GitHub repository, read only
(its push URL is set to an invalid value, tags go to their own namespace so they never mix with ours):

```bash
git remote add elegoo-gh https://github.com/ELEGOO-3D/ElegooSlicer   # once
git config remote.elegoo-gh.pushurl "no-push: read-only upstream"
git config remote.elegoo-gh.tagOpt --no-tags
git config --add remote.elegoo-gh.fetch '+refs/tags/*:refs/remotes/elegoo-gh/tags/*'
git fetch elegoo-gh
git for-each-ref --sort=-creatordate --count=5 --format='%(refname:short) %(creatordate:short)' refs/remotes/elegoo-gh/tags
```

A release is new when it is not already in our history: `git merge-base --is-ancestor <tag> HEAD`
exits 1. (2026-12-07: newest tag `v1.5.3.5`, already merged; our base is that tag plus one ADMesh fix
from Elegoo's `main`.)

## 2. Preview the conflicts

Without touching the work tree:

```bash
git merge-tree --write-tree --name-only HEAD <tag>
```

The file names after the first line are the conflicts. Each should be in upstream-hooks.md; a file
that is not means Elegoo and we both changed something the list does not know about: look at it
before merging. (2026-12-07 dry run with Elegoo's release branch `v1.5.3`, which has the same files
as tag `v1.5.3.5` but different commits: conflicts in `.gitignore` and `src/slic3r/GUI/GUI_App.cpp`,
both in the list.)

## 3. Merge on a new branch

Start from the branch the owner releases from (`feature/elegoo-mcp` = `origin/main` today), with a
clean tree:

```bash
git switch -c feature/upstream-<version> feature/elegoo-mcp
git merge --no-ff --no-commit <tag>        # merge the tag itself, not a branch
```

Resolve each conflict with its row in upstream-hooks.md: take Elegoo's new code, then put our change
back as the row describes, with its `AISlicer` comment. `git diff <old> HEAD -- <file>` shows exactly
what we had changed in that file. Typical cases:

- `version.inc`: keep our `SLIC3R_APP_NAME` / `SLIC3R_APP_KEY` lines, take Elegoo's version numbers.
- `package.nsi`: take Elegoo's changes, keep our product name, folder, exe name, icons and the
  "Connect AI apps" page and macros.
- `GUI_App.cpp`, `Plater.cpp`: re-apply our hunks around Elegoo's new code; if Elegoo moved the code
  a hook sits in, move the hook with it.

Give up with `git merge --abort` (the branch stays as it was).

## 4. Run the check script

While the merge is still uncommitted (it then compares with the tag being merged and with your
pre-merge commit):

```bash
python scripts/check_upstream_hooks.py
```

It lists the upstream files we changed and fails on: a changed file that is not in upstream-hooks.md,
a listed file without an `AISlicer` marker or with fewer markers than before the merge (a hunk
resolved to Elegoo's side), conflict markers, or a changed `GLCanvas3D::render()` (next step). Fix
until it says `OK`. `--self-test` checks the script itself. After the merge commit, run it as
`python scripts/check_upstream_hooks.py --upstream <tag> --ref HEAD^1`.

A file reported as "changed but not in upstream-hooks.md" that we never touched is Elegoo's own change
missing from what you merge: `git log --oneline <tag>..HEAD -- <file>` then shows only Elegoo commits.
(The 2026-12-07 dry run with the `v1.5.3` branch reported `deps_src/admesh/stlinit.cpp`: the ADMesh fix
is on Elegoo's `main` but not on that branch. Its two conflicts were Elegoo's history re-adding lines
we had removed, so ours was right.) Merging a tag that is on Elegoo's `main` avoids this.

If you changed another Elegoo file while resolving, add a row to upstream-hooks.md (full path) and an
`AISlicer` comment in the file.

## 5. CanvasCapture

`render.model`, `render.preview` and `render.paint` draw the scene into an offscreen buffer
(`src/aislicer/render/CanvasCapture.cpp`, members of `GLCanvas3D` declared in `GLCanvas3D.hpp`).
ElegooSlicer's `GLCanvas3D::render()` has no separate scene function, so the capture repeats parts of
it. A changed `render()` compiles fine and can silently give wrong or empty images. What is repeated:

- `render_offscreen`: the preconditions at the top of `render()` (`_is_shown_on_screen`,
  `_set_current`, `wxGetApp().init_opengl()`, `is_initialized()`/`init()`, `m_bed.build_volume().valid()`,
  the `m_in_render` guard), then the camera set-up (`camera.set_viewport`, `apply_viewport`,
  `apply_projection(_max_bounding_box(true, true, true))`) with the capture size.
- `render_scene_for_capture`: the "draw scene" part, in `render()`'s order: `glClear`,
  `_render_background`; the plate flags (`only_current`, `only_body`, `no_partplate`, `show_grid` from
  the toolbar state and the painting gizmos `FdmSupports`, `Seam`, `MmSegmentation`, `FuzzySkin`,
  `BrimEars`); then per canvas type: 3D view `_render_bed`, `_render_platelist`,
  `_render_cast_shadows_on_plate`, `_render_objects` (opaque), `_render_sla_slices`,
  `_render_selection`, `_render_objects` (transparent); preview `_render_objects`,
  `_render_sla_slices`, `_render_selection`, `_render_bed`, `_render_platelist`, `_render_gcode`;
  assemble view `_render_objects`, `_render_selection`, `_render_plane`, `_render_objects`; then for all
  `_render_sequential_clearance`, `_render_selection_sidebar_hints`, `_render_current_gizmo`.
- Left out on purpose: zoom requests, `imgui()->new_frame`, picking, mouse scene position, rectangle
  selection, SSAO, FXAA, overlays, FPS and debug windows, tooltips, `SwapBuffers`.

`CanvasCapture.cpp` has a line `Synced with GLCanvas3D::render() body hash: <12 hex>`. The check script
hashes the body of `render()` (whitespace ignored) and fails when it differs, printing the diff of
`render()` against `--ref`. Then: bring the two functions above in step with the new `render()` (new
scene passes, renamed calls, changed conditions), put the new hash the script printed into that line,
and run the script again. Check the images in the live check (step 9).

## 6. Code we use without a hook

upstream-hooks.md, "Reached without a hook", lists Elegoo functions and events our code calls or
copies. A rename shows up as a compile or link error; a behaviour change does not. For each file
named there, look at what changed: `git diff <old> <tag> -- <file>`, at least:
`src/slic3r/GUI/Plater.cpp` (slice and export events, `EVT_PROCESS_COMPLETED`, plates, presets),
`src/slic3r/GUI/Tab.cpp` (our `TabApply.cpp` follows its change path), `src/libslic3r/utils.cpp` (the
log line formats our scrubber copies in `src/aislicer/PrinterLogic.cpp`),
`src/slic3r/GUI/Gizmos/GLGizmoCut.cpp`, `src/slic3r/Utils/Elegoo/` (PrinterManager, upload, MMS),
`src/slic3r/Utils/PrintHost.cpp` (`PrintHostJobQueue::priv::perform_job`, the upload parameters) and
`src/slic3r/GUI/Elegoo/PrintSendDialogEx.cpp` (the send dialog's defaults).

## 7. Commit the merge, then the rest

```bash
git commit                                  # merge commit: "Merge ElegooSlicer <version>"
```

- **Dependencies**: `git diff --stat <old> <tag> -- deps deps_src`. If Elegoo changed `deps/`,
  rebuild them first with `C:\dev\logs\esai-deps.sh` (long; Strawberry perl first on PATH for OpenSSL).
- **Printer web pages** (`resources\plugins\elegoolink\web`, git-ignored): `scripts/download_web_dep.*`
  are Elegoo's files and the merge brings their release tag (20260625 today). If it changed, run
  `scripts\download_web_dep.bat` from the repo root (cmd). The owner decided to ship the public pages;
  `scripts\use_official_web_pages.ps1` (copying the newer, unlicensed pages of an installed official
  ElegooSlicer) stays opt-in. Newest public release:
  `curl -s https://api.github.com/repos/ELEGOO-3D/elegoo-fdm-web/releases/latest | grep tag_name`. If
  it is newer than the scripts' tag, ask the owner; changing the scripts makes them hooked files
  (row + marker).
- **Profiles**: Elegoo's vendor profiles (`resources/profiles`) come with the merge. Nothing to copy.
- **Translations**: `scripts\run_gettext.bat` (cmd, repo root, without `--full`) compiles Elegoo's
  `.po` files into `resources\i18n\<lang>\ElegooSlicer.mo` (git-ignored). Do not regenerate the `.pot`.

## 8. Build and test

Close ElegooSlicer AI if it runs from `C:\dev\esai` (wait for it, never kill it; the official
ElegooSlicer may run). One build at a time (RAM).

```bash
bash /c/dev/logs/esai-build.sh > /c/dev/logs/upstream-build.log 2>&1   # configure + build, Release
cd build && ctest -C Release -L AISlicer      # VS BuildTools ctest, not Strawberry's; 92 tests today
cd ../tools/aislicer-mcp && cargo test && cargo clippy --all-targets   # never cargo fmt
```

## 9. Package and live check

PowerShell, repo root:

```powershell
tools\connector\pack.ps1                       # release adapter + build\connector\ElegooSlicer-AI.mcpb
cmake --install build --config Release --prefix build\pkg
```

Live check from the install tree with its own data folder (never the real `%APPDATA%\ElegooSlicerAI`):

```powershell
$env:AISLICER_MCP = '1'; build\pkg\elegoo-ai-slicer.exe --datadir C:\dev\esai-data
python C:\dev\logs\p4_mcp_client.py build\pkg\aislicer-mcp.exe C:\dev\esai-data\aislicer\mcp_token
```

Check: `aislicer_status` reachable and the tool count as before; import a model, slice, export G-code;
`render_model` and `render_preview` images show the bed and the model (CanvasCapture); a non-English
language loads; the Device tab shows the printer pages. Close the app afterwards.

Installer (Git Bash; the repo's makensis 3.08, it has nsProcess):

```bash
MSYS_NO_PATHCONV=1 tools/NSIS/makensis.exe /V4 /DPRODUCT_VERSION=<version> \
  /DINSTALL_PATH='C:\dev\esai\build\pkg' package.nsi > /c/dev/logs/upstream-nsis.log
```

It writes `build\ElegooSlicer_AI_Windows_Installer_V<version>.exe`. Never run it yourself.

## 10. Versions

- `PRODUCT_VERSION` = `ELEGOOSLICER_VERSION` from `version.inc` (`ELEGOOSLICER_SHORT_VERSION` +
  `BUILD_NUMBER`), Elegoo's number: our build carries the version of the release it is based on.
- Adapter (`tools/aislicer-mcp/Cargo.toml`) and extension (`tools/connector/manifest.json`) versions
  are ours and equal (a test checks it). Bump them only when the adapter, its tools or the manifest
  changed; an Elegoo merge alone does not need it.

## 11. Owner tests, docs, release

- Owner: install next to the official ElegooSlicer, both start and stay separate; the "Connect AI
  apps" page; MCP from the installed copy (`aislicer_status`, a slice); a printer in the Device tab; a
  real print only with the owner present; uninstall leaves the official app alone.
- Docs: the base commit at the top of upstream-hooks.md; rows whose wording changed; the version in
  `docs/guide/README.md` ("ElegooSlicer 1.5.3") and `docs/guide/install.md`. `docs/` is git-ignored but
  tracked: `git add -f`.
- With the owner's yes only: merge into `feature/elegoo-mcp`, tag (e.g. `ai-v<version>`), push to
  `origin`.
