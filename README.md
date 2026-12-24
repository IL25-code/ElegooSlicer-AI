<!-- AISlicer: this README replaces ElegooSlicer's own (https://github.com/ELEGOO-3D/ElegooSlicer). -->
<p align="center">
  <img src="resources/images/ElegooSlicerAI.png" alt="ElegooSlicer AI logo" width="128">
</p>

<h1 align="center">ElegooSlicer AI</h1>

<p align="center">
  The official ElegooSlicer with a built-in MCP server, so AI apps can run the slicer and your Elegoo printers.
</p>

ElegooSlicer AI is the official [ElegooSlicer](https://github.com/ELEGOO-3D/ElegooSlicer) 1.5.3.5 for
Windows and macOS with an [MCP](https://modelcontextprotocol.io) server built in. AI apps such as Claude (Desktop
and Code), Codex, Antigravity, Gemini CLI, Cursor and VS Code can import models, change settings, slice,
look at previews, export G-code and send prints to Elegoo printers, the same way you do in the slicer
window. It installs next to the official ElegooSlicer and does not change it.

> [!IMPORTANT]
> ElegooSlicer AI is an independent project. It is **not made or endorsed by ELEGOO**. For the official
> slicer and its support, go to [ELEGOO-3D/ElegooSlicer](https://github.com/ELEGOO-3D/ElegooSlicer).

## Contents

- [Features](#features)
- [Installation](#installation)
- [Build from source](#build-from-source)
- [Documentation](#documentation)
- [License and credits](#license-and-credits)

## Features

- **77 MCP tools that mirror the slicer window:**

  | Group | What the AI can do |
  |---|---|
  | Project | New, open, save, undo, redo, read the project state |
  | Models | Import, move, rotate, scale, arrange, auto orient, lay flat, cut, split, merge, clone, parts and modifiers, export STL |
  | Settings and presets | Search, read and change print, filament and printer settings; select, compare, save and delete presets |
  | Plates and filaments | Add, select and delete plates, move objects between them, plate settings, filament count and colours |
  | Painting | Supports, seams, colours, fuzzy skin |
  | Slicing | Slice, wait, cancel, result (time, filament), compare two slices |
  | Pictures | Images of the model, the sliced preview and the painting, so the AI can check its work |
  | Export | G-code, 3MF, sliced 3MF, toolpaths as OBJ |
  | Printers | Elegoo printers (LAN and cloud): list, status and temperatures, material slots, upload a file and start it |

- **A slicing knowledge base** the AI reads before it recommends settings (warping, stringing,
  overhangs, strength, speed vs quality, and more).
- **You stay in control:** a print only starts after you click **Yes** in a dialog in the slicer
  window (no answer in 120 seconds counts as No). Deleting a preset or setting custom G-code asks the
  same way. There are no pause or stop tools, and the AI only reads and writes files in your user folder.
- **Local and private:** the connection is off until you turn it on, works only on this computer for
  your user account, and needs a token. This build sends no crash reports to Elegoo.
- **Windows installer with a "Connect AI apps" page** that adds the server to the AI apps it finds, and a
  **Claude Desktop extension** (`.mcpb`, version 0.3.1).
- All of ElegooSlicer's languages, and its own logo.

## Installation

### Windows

You need Windows 10 or 11 (64-bit).

1. Download `ElegooSlicer_AI_Windows_Installer_V1.5.3.5.exe` from
   [Releases](https://github.com/IL25-code/ElegooSlicer-AI/releases/latest).
2. Run it and keep the suggested folder, `C:\Program Files\ElegooSlicerAI\`. It asks for administrator
   rights. The installer is not code-signed, so Windows SmartScreen may warn: click **More info** >
   **Run anyway**.
3. On the **Connect AI apps** page, keep the apps you want checked. The installer adds the MCP server
   `elegooslicer` to Claude Code, Codex, Antigravity, Gemini CLI, Cursor and VS Code (it keeps a
   `.elegooslicer-ai.bak` copy of each file it changes). Restart an app that was open.
4. Start **ElegooSlicer AI**, open **Preferences > General > Features**, turn on
   **AI agent connection (MCP)** and restart ElegooSlicer AI.
5. In your AI app, ask: *"Run aislicer_status."* It says whether the slicer is reachable.

**Claude Desktop:** install the extension `ElegooSlicer-AI.mcpb` (in the program folder, and attached
to each release) in Claude Desktop under **Settings > Extensions > Advanced settings > Install
Extension**. Details: [docs/guide/mcp-connector.md](docs/guide/mcp-connector.md).

**Other apps, or another Windows account:** run
`"C:\Program Files\ElegooSlicerAI\aislicer-mcp.exe" --register <app>` from your own account (apps:
`claude-code`, `codex`, `antigravity`, `gemini`, `cursor`, `vscode`, `claude-desktop`; `--detect` lists
the ones found, `--unregister <app>` removes the entry).

**Uninstall:** **Settings > Apps > ElegooSlicer AI > Uninstall**. It removes the `elegooslicer` entries
it added to your AI apps, then the program. Remove the Claude Desktop extension in Claude Desktop. Your
settings in `%APPDATA%\ElegooSlicerAI` stay; delete that folder to remove them. The official
ElegooSlicer is not affected.

Close the AI apps before you update or uninstall: while they run they keep `aislicer-mcp.exe` open.
More: [user guide](docs/guide/README.md), [what the installer does](docs/guide/install.md).

### macOS

You need macOS 10.15 or newer.

1. Get the disk image for your Mac (**Apple menu > About This Mac** shows the chip):
   `ElegooSlicer_AI_Mac_arm64_V1.5.3.5.dmg` for Apple silicon (M1 and newer),
   `ElegooSlicer_AI_Mac_x86_64_V1.5.3.5.dmg` for Intel. If the
   [latest release](https://github.com/IL25-code/ElegooSlicer-AI/releases/latest) has none, build it:
   [Build on macOS](#build-on-macos).
2. Open it and drag **ElegooSlicer AI** to **Applications**.
3. Open the app. It is not signed with an Apple certificate, so macOS blocks the first start. Click
   **Done**, open **System Settings > Privacy & Security**, scroll down and click **Open Anyway**. On
   macOS 14 or older, right-click the app and choose **Open** instead.
4. Turn on **AI agent connection (MCP)** in **Preferences > General > Features** and restart
   ElegooSlicer AI.
5. Connect your AI apps from the Terminal. For Claude Code:

   ```bash
   "/Applications/ElegooSlicer AI.app/Contents/MacOS/aislicer-mcp" --register claude-code
   ```

   Same options and app names as on Windows, except Claude Desktop: the `.mcpb` extension is for
   Windows only, so [add the server to its config](docs/guide/mcp-connector.md#claude-desktop-on-a-mac).

**Uninstall:** run the same command with `--unregister <app>` for each app you connected, then move
**ElegooSlicer AI** to the Trash. Your settings in `~/Library/Application Support/ElegooSlicerAI` stay;
delete that folder to remove them.

## Build from source

### Build on Windows

You need:

| What | Notes |
|---|---|
| Windows 10 or 11, x64 | |
| [Visual Studio 2022](https://visualstudio.microsoft.com/downloads/) (Build Tools is enough) | Workload **Desktop development with C++** with **C++ CMake tools for Windows** and a Windows SDK |
| [Strawberry Perl](https://strawberryperl.com) in `C:\Strawberry` | Builds OpenSSL; the build script puts it first on PATH (another folder: set `STRAWBERRY_PERL` to its `perl\bin`) |
| [Git for Windows](https://git-scm.com/download/win) | Git Bash runs the build script |
| [Rust](https://rustup.rs) stable, 1.88 or newer | The MCP adapter `aislicer-mcp.exe` |
| [Node.js](https://nodejs.org) | `npx` runs the official `mcpb` packer for the Claude Desktop extension |
| [Python 3](https://www.python.org) | `scripts/check_upstream_hooks.py`; Pillow only if you remake the icons |

Measured on the PC this was built on (Ryzen 7 3700X, 8 cores, 32 GB RAM): the dependencies take about
1.5 hours the first time and 11 GB in `depsuild`; the app with its tests about 40 minutes and 12 GB in
`build`; the adapter 4 GB in `tools\aislicer-mcp\target`. Plan for 30 GB of free disk. The script caps
the build at 4 compiler processes and one project at a time: the build peaked at about 14 GB of RAM.
With less RAM run `MP=2 scripts/build_windows.sh`.

To build, test and package, in Git Bash:

```bash
git clone https://github.com/IL25-code/ElegooSlicer-AI.git
cd ElegooSlicer-AI
scripts/build_windows.sh        # dependencies (first time), printer web pages, app and tests, Release
```

The app is `build\src\Release\elegoo-ai-slicer.exe`. Then in **Developer PowerShell for VS 2022**, in
the repository folder:

```powershell
cd build; ctest -C Release -L AISlicer; cd ..                             # the MCP server's tests
cd tools\aislicer-mcp; cargo test; cargo clippy --all-targets; cd ..\..   # the adapter's tests
powershell -ExecutionPolicy Bypass -File scripts\package_windows.ps1
```

`package_windows.ps1` compiles the translations, builds the adapter and the Claude Desktop extension
(`build\connector\ElegooSlicer-AI.mcpb`), installs a clean copy of the app into `build\pkg` and makes
the installer `build\ElegooSlicer_AI_Windows_Installer_V<version>.exe` with the NSIS in `tools\NSIS`.
It prints the SHA-256 of both files.

To try a build without touching your real settings, start it with its own data folder:
`build\pkg\elegoo-ai-slicer.exe --datadir <empty folder>`.

### Build on macOS

You need a Mac with Xcode, [Rust](https://rustup.rs) and [Homebrew](https://brew.sh).

```bash
brew install cmake ninja gettext automake texinfo libtool pkgconf yasm nasm
git clone https://github.com/IL25-code/ElegooSlicer-AI.git
cd ElegooSlicer-AI
scripts/build_macos.sh deps     # dependencies, first time only
scripts/build_macos.sh app      # the app's disk image: build/<arch>/ElegooSlicer_AI_Mac_<arch>_V<version>.dmg
scripts/build_macos.sh tests    # the C++ tests
```

Without a Mac: push to a branch named `macos-build` in your fork, and
[GitHub Actions](.github/workflows/macos.yml) builds both disk images, starts the app and runs the
tests. The images are under **Artifacts** on the run's page.

## Documentation

- [User guide](docs/guide/README.md): install, first start, connecting AI apps, what the AI can and
  cannot do, privacy, troubleshooting.
- [Installer](docs/guide/install.md) and [connecting MCP clients by hand](docs/guide/mcp-connector.md).
- For developers: [changes to Elegoo's files](docs/plan/upstream-hooks.md) (and the Elegoo files this
  repository deletes), [merging a new ElegooSlicer release](docs/plan/upstream-merge.md), the
  [MCP adapter](tools/aislicer-mcp/README.md). The MCP server is in `src/aislicer`, its tests in
  `tests/aislicer`.

## License and credits

ElegooSlicer AI is licensed under the [GNU Affero General Public License, version 3](LICENSE.txt).

It is based on [ElegooSlicer](https://github.com/ELEGOO-3D/ElegooSlicer) by ELEGOO (Shenzhen Elegoo
Technology Co., Ltd.), which is based on [OrcaSlicer](https://github.com/SoftFever/OrcaSlicer) by
SoftFever, which is based on [Bambu Studio](https://github.com/bambulab/BambuStudio) by Bambu Lab,
which is based on [PrusaSlicer](https://github.com/prusa3d/PrusaSlicer) by Prusa Research, which is
based on [Slic3r](https://github.com/slic3r/Slic3r) by Alessandro Ranellucci and its contributors. All
of them are licensed under the AGPL-3.0. OrcaSlicer includes a pressure advance calibration pattern
adapted from Andrew Ellis' generator, itself adapted from Sineos' generator for Marlin (GPL-3.0).

The Elegoo printer pages in the installer come from Elegoo's public
[elegoo-fdm-web](https://github.com/ELEGOO-3D/elegoo-fdm-web) releases and are not part of this
repository. ELEGOO and ElegooSlicer are trademarks of their owner; their use here only describes what
this software is based on.
