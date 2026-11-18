# 07 Repository, upstream sync, branding, licence

Pinned to upstream `3838002`. GitHub account in use: `IL25-code` (`gh auth status`: logged in, token
scopes `repo`, `workflow`, `read:org`, `gist`). A repository named `IL25-code/AISlicer` does not exist
yet.

## Setup steps (run only after your confirmation)

`/home/ivan/ClaudeSlicer` already contains `docs/plan/`, so the upstream code is fetched into it
instead of cloned (git refuses to clone into a non-empty directory). Upstream's default branch is
`main`.

```bash
cd /home/ivan/ClaudeSlicer
git init -b main
git config rerere.enabled true
git remote add upstream https://github.com/SoftFever/OrcaSlicer.git
git fetch upstream --tags                    # full history
git checkout -B main upstream/main           # docs/plan/ stays as untracked files
```

```bash
gh repo create AISlicer --private --description "AISlicer: OrcaSlicer fork with an MCP server"
gh api -X PUT repos/IL25-code/AISlicer/actions/permissions -F enabled=false   # before any push
git remote add origin https://github.com/IL25-code/AISlicer.git
git push -u origin main
git push origin --tags
```

Then the first AISlicer commits on `main`: `.gitignore` additions, `docs/plan/`, and the rebrand.
Each push is confirmed with you first.

`gh repo create` without `--add-readme`, `--license` or `--gitignore` creates an empty repository, as
required. The Fork button is not used (GitHub does not allow private forks of public repositories).

## Branch model and upstream sync

- `main`: AISlicer. Always builds; E2E green.
- `feature/<name>`: AISlicer work, merged into `main`.
- `sync/<yyyy-mm-dd>`: upstream intake.

Sync procedure (every 2 to 4 weeks, or when upstream ships a release):

```bash
git fetch upstream --tags
git switch -c sync/2026-12-15 main
git merge --no-ff upstream/main            # rerere replays earlier conflict resolutions
# resolve, then: build, ctest, AISlicer unit tests, Xvfb E2E
git switch main && git merge --no-ff sync/2026-12-15
git tag aislicer-base-$(git rev-parse --short upstream/main)
git push origin main --tags                # after confirmation
```

Merge, not rebase: `main` is published, merges keep upstream commit ids intact, and the AISlicer delta
stays measurable at any time with

```bash
git diff --stat upstream/main...main -- . ':!src/aislicer' ':!tools/aislicer-mcp' ':!tests/aislicer*' ':!docs/plan'
```

which lists exactly the upstream files we modified. That number is tracked per sync; the goal is
under 15 files and under 150 lines.

Keeping conflicts small:

1. New code only in new directories (`src/aislicer/`, `tools/aislicer-mcp/`, `tests/aislicer*/`,
   `docs/plan/`, `.github/workflows/aislicer-*.yml`).
2. Hooks into upstream files are single calls or single lines, placed next to stable anchors (function
   starts), never in the middle of code upstream is actively changing.
3. Binary assets (icons) are replaced in place under their existing names, so no code points at new
   file names.
4. Every hook is listed in `docs/plan/upstream-hooks.md` with the reason, so a conflicting hunk can be
   re-applied by intent.
5. Upstream workflow files are never edited or deleted; they are disabled through the API.

## Secrets and .gitignore

Nothing secret is generated inside the repository: the MCP token lives in
`<datadir>/aislicer/mcp_token` (0600) and printer credentials stay in Orca's own data directory. As a
second line of defence, append one marked block at the end of the root `.gitignore`:

```gitignore
# --- AISlicer local files (never commit) ---
mcp_token
*.token
.env
.env.*
aislicer.local.*
/tools/aislicer-mcp/.venv/
/tests/aislicer-e2e/.artifacts/
```

Plus a `gitleaks` pre-commit hook and the CI secret scan (06-build-ci.md).

## Rebrand

Central definitions found in the source:

| What | Where | Change |
|---|---|---|
| App name, key | `version.inc`: `SLIC3R_APP_NAME "OrcaSlicer"`, `SLIC3R_APP_KEY "OrcaSlicer"`, substituted into `src/libslic3r/libslic3r_version.h.in:4-5` | both to `"AISlicer"` |
| Full name, viewer names | `src/libslic3r/libslic3r.h:11-13`: `SLIC3R_APP_FULL_NAME "Orca Slicer"`, `GCODEVIEWER_APP_NAME`, `GCODEVIEWER_APP_KEY` | `"AISlicer"`, `"AISlicer G-code Viewer"`, `"AISlicerGcodeViewer"` |
| Window title, About menu, settings dialog title | `MainFrame.cpp:2966,3608,3947,4866` use the macros | none, follows the macros |
| wx app name | `GUI_App.cpp:2736` `SetAppName(SLIC3R_APP_KEY)` | none |
| **Data directory** | Linux: `default_data_dir()` returns `xdg_config_dir(SLIC3R_APP_KEY)` (`src/libslic3r/utils.cpp:442`), used at `GUI_App.cpp:2747-2751`; config file name from `SLIC3R_APP_KEY` (`AppConfig.cpp:1963`) | none; becomes `~/.config/AISlicer/` with `AISlicer.conf`, leaving `~/.config/OrcaSlicer/` untouched |
| Single-instance D-Bus names | hardcoded prefix `com.orcaslicer.OrcaSlicer.InstanceCheck...` (`src/slic3r/GUI/InstanceCheck.cpp:254,256,567,605,625-626`) plus a hash of the executable path (`:321-343`) | optional, cosmetic: the path hash already separates a differently installed AISlicer; M0 verifies with both apps running |
| Translations | `.mo` files are generated as `OrcaSlicer.mo` (`CMakeLists.txt:978`) but looked up with `AddCatalog(SLIC3R_APP_KEY)` (`GUI_App.cpp:8765`, also `:8596`) | name the `.mo` `${SLIC3R_APP_KEY}.mo` in that one CMake line; `.po` sources unchanged |
| Binary name | target `OrcaSlicer` (`src/CMakeLists.txt:143-150`) | keep the target name (scripts reference it); add `OUTPUT_NAME aislicer` for Linux |
| Desktop file | `src/dev-utils/platform/unix/com.orcaslicer.OrcaSlicer.desktop` | add `com.aislicer.AISlicer.desktop`; wire the install step to it (M0 locates the install rule) |
| Icons | loaded by file name: `OrcaSlicer_192px.png` (`AboutDialog.cpp:41`), `OrcaSlicer_192px_transparent.png` (`ConfigWizard.cpp:1512`), `OrcaSlicer.png` (`DesktopIntegrationDialog.cpp:315`), plus `.svg`, `.ico`, `_64`, `_128` in `resources/images/` | replace the image contents, keep the names |
| About dialog | `src/slic3r/GUI/AboutDialog.cpp` | add: "AISlicer is based on OrcaSlicer by SoftFever and contributors, which is based on Bambu Studio by Bambu Lab, which is based on PrusaSlicer by Prusa Research, which is based on Slic3r by Alessandro Ranellucci and the RepRap community." Keep all existing copyright lines. |
| 3MF `Application` metadata | `bbs_3mf.cpp:7326` writes `BambuStudio-<SLIC3R_VERSION>` | leave unchanged (compatibility) |

### G-code header (decision for you)

`header_slic3r_generated()` (`utils.cpp:1561`) returns `SLIC3R_APP_NAME " " SoftFever_VERSION`;
`GCode.cpp:4261` writes `; generated by <that> on <timestamp>`. After the rename the header would read
`; generated by AISlicer 2.6.0-dev`. Two consequences:

- Printer-side tools identify the slicer from this line (Moonraker's metadata parser has per-slicer
  detection, including OrcaSlicer). An unknown name can lose estimated time, filament use and
  thumbnails in the printer UI. To be verified against the Moonraker version you run.
- Orca's own G-code config loader (`Config.cpp`, around line 1417) looks for `; OrcaSlicer` or
  `; generated by <SLIC3R_APP_NAME>`. OrcaSlicer would then not recognise AISlicer G-code.

Recommendation: keep the line OrcaSlicer-compatible, for example
`; generated by OrcaSlicer 2.6.0-dev (AISlicer) on ...`, by changing `header_slic3r_generated()` and
adding the matching accept in `Config.cpp`. Two small edits.

## Licence (AGPL-3.0)

- `LICENSE.txt` and every copyright and licence notice in the tree stay intact. New AISlicer files
  carry an AGPL-3.0 header.
- Private use (building and running it yourself) creates no obligation to publish anything; keeping
  the repo private is fine.
- Giving a binary to anyone else, publicly or privately, requires giving them (or offering) the
  complete corresponding source under AGPL-3.0, including AISlicer's changes and build scripts.
- AGPL section 13: if a modified AISlicer is offered for other people to use over a network (for
  example hosting the MCP endpoint for others), those users must be offered the source too.
- The Bambu network plugin is proprietary, downloaded by the user at runtime
  (`BBLNetworkPlugin.cpp:114-121`), and is not part of anything we distribute.
- The MCP adapter in `tools/aislicer-mcp/` is part of the same work and is also AGPL-3.0. It uses the
  official Rust SDK `rmcp`, licensed Apache-2.0 (workspace `Cargo.toml` of
  `modelcontextprotocol/rust-sdk`, checked 2026-11-18), which is compatible with (A)GPLv3.

## Upstream's own documentation rules

The fork inherits upstream's `AGENTS.md` (included by `CLAUDE.md`), which says planning output belongs
in `docs/superpowers/` (gitignored, `.gitignore:56`) and that `docs/` holds design-as-it-stands, not
phased plans. Committing this plan under `docs/plan/` is your explicit instruction and overrides that
for AISlicer; `.gitignore` does not match `docs/plan/`. The exception itself
is `docs/plan/AGENTS.md`, a nested file rather than an edit to the root one, which states the exception so future agent sessions do not delete or move the plan.
