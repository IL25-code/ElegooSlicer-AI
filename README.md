<div align="center">

<img alt="AISlicer logo (OrcaSlicer placeholder)" src="resources/images/OrcaSlicer.png" width="120">

# AISlicer

**OrcaSlicer that AI agents can drive.**

AISlicer is a fork of [OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) with a built-in
[MCP](https://modelcontextprotocol.io) server. An AI agent such as Claude can import models, change
settings, paint supports, slice, compare results, render pictures and send prints. You watch it
all happen in the normal OrcaSlicer window, and you stay in control.

[Install](docs/guide/install.md) · [Use](docs/guide/usage.md) · [Tools](docs/plan/03-tool-catalog.md) · [Design](docs/plan/02-architecture.md)

</div>

---

## What it does

You ask, the agent works in the slicer:

> *"Import `bracket.stl`, lay it flat on its largest face, use 0.16 mm layers with 4 walls,
> block supports under the logo, slice it and show me the preview of the first 20 layers."*

- **The real slicer, not a copy.** The agent calls the same code as the menus and buttons of
  OrcaSlicer, so results match what you would get by clicking. Everything appears live in the
  window.
- **About 75 tools** for projects, models, parts, presets and settings, painting (supports,
  seams, colour, fuzzy skin), plates, slicing, G-code export, rendering, and printers. See the
  [tool catalog](docs/plan/03-tool-catalog.md).
- **Sees what it does.** `render.model`, `render.preview` and `render.paint` return PNG pictures
  to the agent.
- **Knows slicing.** Built-in guides on common failures (stringing, warping, elephant foot and
  more), strength, surface quality and print physics, from
  [orcaslicer-mcp](https://github.com/maxellis/orcaslicer-mcp).
- **Compares slices.** `slice.compare` shows time, filament and settings differences between two
  G-code files.
- **Prints.** Upload to Moonraker/Klipper, OctoPrint, PrusaLink and other OrcaSlicer print hosts,
  and to an Elegoo Centauri Carbon 2 on the local network or through your Elegoo account.
- **Every change can be undone.** Each agent action is one undo step, named `AI: <tool>`.

## You stay in control

- **MCP is off** until you turn on **Preferences → General → Features → AI agent connection (MCP)** (or start AISlicer with `AISLICER_MCP=1`).
- **Local only.** It listens on a Unix socket or a Windows named pipe that only your own user
  account can open, never on the network. Each client also needs a secret token.
- **Starting a print always asks you** in a dialog on screen. No setting or argument can skip it.
- **Risky settings ask you too.** Start/end G-code, post-processing scripts and other settings
  that run code on the printer or the PC need your confirmation. Printer addresses, API keys and
  access codes are never shown to the agent and cannot be changed by it.
- **Files stay in your home folder.** The agent can read and write only below your home folder,
  never in hidden folders, `AppData` or system locations.

## Status

| Platform | State |
|---|---|
| Windows 10/11 (x64) | Main platform. Builds from source, all tests pass. |
| Linux (Ubuntu 24.04) | Builds from source, all tests pass (also under WSL2). |
| macOS | Not built or tested yet. |

There are **no ready-made downloads yet**: you build AISlicer from source. The
[installation guide](docs/guide/install.md) walks you through it (about 1.5 hours of build
time on Windows the first time).

Works with any MCP client that runs a local (stdio) server: Claude Code, Claude Desktop, Cursor
and others.

## Quick start (Windows)

After [building](docs/guide/install.md):

1. Register the MCP adapter with your agent, for example Claude Code:
   ```powershell
   claude mcp add aislicer -- C:\dev\AISlicer\tools\aislicer-mcp\target\release\aislicer-mcp.exe
   ```
2. In AISlicer, turn on **Preferences → General → Features → AI agent connection (MCP)** and restart AISlicer. It stays on from then on.
3. Ask your agent to do something in the slicer.

More in the [user guide](docs/guide/usage.md).

## Documentation

| Guide | For |
|---|---|
| [Installation](docs/guide/install.md) | Building AISlicer and the adapter, connecting an agent |
| [Usage](docs/guide/usage.md) | Starting, example requests, printers, safety, troubleshooting |
| [Tool catalog](docs/plan/03-tool-catalog.md) | Every tool with its inputs and outputs |
| [Architecture](docs/plan/02-architecture.md) | How it works, security model |
| [Build and tests](docs/plan/06-build-ci.md) | Developer build, test suites, CI |
| [Adapter](tools/aislicer-mcp/README.md) | The `aislicer-mcp` stdio server |

Everything else that makes OrcaSlicer great (calibration, profiles, the
[OrcaSlicer wiki](https://www.orcaslicer.com/wiki)) applies unchanged.

## Credits

AISlicer stands on the work of many people:

- **[OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer)** by SoftFever and contributors,
  the slicer AISlicer is built on. Please support them:
  [OrcaSlicer.com](https://www.orcaslicer.com/),
  [GitHub Sponsors](https://github.com/sponsors/SoftFever).
- OrcaSlicer itself grew from [Bambu Studio](https://github.com/bambulab/BambuStudio),
  [PrusaSlicer](https://github.com/prusa3d/PrusaSlicer) and
  [Slic3r](https://github.com/Slic3r/Slic3r) by Alessandro Ranellucci and the RepRap community,
  with ideas from [SuperSlicer](https://github.com/supermerill/SuperSlicer) and Cura.
- **[orcaslicer-mcp](https://github.com/maxellis/orcaslicer-mcp)** by Max Ellis, the source of
  the slicing knowledge guides and the idea behind `slice.compare`
  ([notice](tools/aislicer-mcp/knowledge/NOTICE.md)).
- The [Rust MCP SDK](https://github.com/modelcontextprotocol/rust-sdk) (Apache-2.0) for the
  adapter.

- Elegoo's [elegoo-link](https://github.com/ELEGOO-3D/elegoo-link) SDK (Apache-2.0) for printing
  through an Elegoo account, and [ElegooSlicer](https://github.com/elegooofficial/ElegooSlicer)
  (AGPL-3.0), whose sign-in and cloud printing AISlicer follows.

AISlicer is not affiliated with or endorsed by OrcaSlicer, Bambu Lab, Prusa Research or Elegoo.

## License

- **AISlicer**, like OrcaSlicer, is licensed under the
  [GNU Affero General Public License, version 3](LICENSE.txt). If you share a modified version,
  including as a network service, you must share its source under the same license.
- The knowledge guides from orcaslicer-mcp are AGPL-3.0 as well and keep their copyright notices.
- OrcaSlicer includes a **pressure advance calibration pattern test** adapted from Andrew Ellis'
  generator (GPL-3.0), itself adapted from Sineos' generator for Marlin (GPL-3.0).
- The **Bambu networking plugin** is based on non-free libraries from Bambu Lab. It is optional
  and provides extended functions for Bambu Lab printers.
- Printing through an Elegoo account uses **Agora's RTM library**, a closed binary that comes with
  Elegoo's SDK. The build downloads it and places it next to AISlicer; it is not part of this
  repository and its terms do not allow passing it on, so builds that contain it are for your own
  use. `resources/cert/cacert.pem` is Mozilla's CA bundle as published by curl (MPL-2.0).
