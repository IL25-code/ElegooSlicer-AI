# Installing AISlicer

AISlicer has no ready-made downloads yet, so you build it from source. You need two programs:

| Program | What it is |
|---|---|
| **AISlicer** (`orca-slicer.exe` / `orca-slicer`) | The slicer, with the MCP core built in |
| **aislicer-mcp** (`aislicer-mcp.exe`) | A small adapter your AI agent starts. It forwards the agent's requests to the running AISlicer |

Your agent (Claude Code, Claude Desktop, Cursor, ...) starts `aislicer-mcp`, and `aislicer-mcp`
connects to the AISlicer window you have open.

- [Windows](#windows)
- [Linux](#linux)
- [Connect your AI agent](#connect-your-ai-agent)
- [Check that it works](#check-that-it-works)
- [Updating](#updating)

---

## Windows

Tested on Windows 11. The first build takes about 1.5 hours and needs about **25 GB** of free
disk space. With the settings below it stays under 8 GB of RAM.

### 1. Install the tools

| Tool | Notes |
|---|---|
| [Visual Studio Build Tools 2022](https://visualstudio.microsoft.com/downloads/#build-tools-for-visual-studio-2022) | Choose the **Desktop development with C++** workload (MSVC v143 and a Windows 11 SDK). Its CMake and Ninja are enough. |
| [Strawberry Perl](https://strawberryperl.com/) | Needed to build OpenSSL. Installing it needs administrator rights once. The Perl inside Git for Windows does **not** work. |
| [Git for Windows](https://git-scm.com/download/win) | |
| [Rust](https://rustup.rs/) | Install with `rustup` and the default MSVC toolchain. Needed for the adapter. |

You can also install Strawberry Perl with WinGet from an administrator PowerShell:

```powershell
winget install StrawberryPerl.StrawberryPerl
```

### 2. Get the source

```powershell
git config --global core.longpaths true
git clone https://github.com/IL25-code/AISlicer.git C:\dev\AISlicer
cd C:\dev\AISlicer
git config core.autocrlf false
```

The guides use `C:\dev\AISlicer`. Any short path without spaces works, but change it in the
commands.

### 3. Build AISlicer

Open a new PowerShell window and run, one line at a time:

```powershell
$cm = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake'
$env:Path = [Environment]::GetEnvironmentVariable('Path','Machine') + ';' + [Environment]::GetEnvironmentVariable('Path','User') + ";$cm\CMake\bin;$cm\Ninja"
cmd /c "C:\dev\AISlicer\build_win.bat -d -j 4"
cmd /c "C:\dev\AISlicer\build_win.bat -s --tests -j 4"
```

- The first `build_win.bat` line builds the libraries AISlicer needs into `deps\build` (about 35
  minutes). You do this only once.
- The libraries include Elegoo's **elegoo-link** SDK for printing through your Elegoo account.
  It brings the **Agora RTM** library (`agora_rtm_sdk.dll`, `libaosl.dll`), a closed binary from
  Elegoo's SDK repository that prints are started through. It is downloaded during this step and
  copied next to AISlicer; it is never in AISlicer's repository, and its terms do not allow giving
  it to others, so keep builds that contain it to yourself. If you built the libraries before
  this was added, run the first line again: it builds only what is new.
- The second builds AISlicer itself into `build\` (about 50 minutes the first time, under a
  minute for small changes later).
- `-j 4` limits the build to 4 parallel compilers, which keeps memory use under 8 GB. On a
  machine with lots of RAM you can raise it.
- Call `build_win.bat` with its full path as shown: `cmd` started from PowerShell does not see
  PowerShell's current folder.

The slicer is now at `C:\dev\AISlicer\build\src\Release\orca-slicer.exe`. Most of its code is in
`OrcaSlicer.dll` next to it.

### 4. Build the adapter

```powershell
cd C:\dev\AISlicer\tools\aislicer-mcp
cargo build --release
```

The adapter is now at `C:\dev\AISlicer\tools\aislicer-mcp\target\release\aislicer-mcp.exe`.

### 5. Optional: run the tests

```powershell
ctest --test-dir C:\dev\AISlicer\build\tests -C Release -L AISlicer --output-on-failure
cd C:\dev\AISlicer\tools\aislicer-mcp; cargo test --release
```

### 6. First start

```powershell
& "C:\dev\AISlicer\build\src\Release\orca-slicer.exe"
```

The first time, OrcaSlicer's setup wizard asks for your printers and filaments, as usual.
AISlicer keeps its settings in `%APPDATA%\ElegooSlicerAI`, separate from a normal OrcaSlicer install,
so both can live side by side.

Then switch MCP on once: **Preferences → General → Features → AI agent connection (MCP)**, and restart AISlicer. It stays on until you turn it off
there. (Starting AISlicer with the environment variable `AISLICER_MCP=1` also switches it on, for
that run only.)

---

## Linux

Tested on Ubuntu 24.04, natively and in WSL2. The first build takes about 45 minutes and needs
about **15 GB** of free disk space.

```bash
sudo apt install git curl
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh      # Rust, for the adapter
git clone https://github.com/IL25-code/AISlicer.git ~/AISlicer
cd ~/AISlicer

./build_linux.sh -u                 # system packages (asks for your sudo password)
./build_linux.sh -d                 # libraries into deps/build, once
./build_linux.sh -st                # AISlicer and its tests into build/

cd tools/aislicer-mcp && cargo build --release
```

- `-d` also builds Elegoo's elegoo-link SDK, which brings Agora's closed RTM library
  (`libagora_rtm_sdk.so`, `libaosl.so`); see the Windows notes above. Run `-d` again after
  updating if you built the libraries before it was added.
- Install `ccache` for much faster rebuilds.
- If you have Homebrew on your `PATH`, build with a system-only `PATH`. Otherwise CMake picks up
  Homebrew's libraries. See [06-build-ci.md](../plan/06-build-ci.md#first-build).
- The `en_US.UTF-8` locale must exist (`sudo locale-gen en_US.UTF-8`). Without it OrcaSlicer
  stops at a "Switching language failed" dialog.

Start AISlicer and switch MCP on in **Preferences → General → Features → AI agent connection (MCP)**, then restart it. Or start it with the
variable, for that run only:

```bash
AISLICER_MCP=1 ~/AISlicer/build/src/Release/orca-slicer
```

Its settings live in `~/.config/ElegooSlicerAI/`.

**In WSL2:** WSLg works for using AISlicer, but the automated tests need
`guiApplications=false`. More notes are in
[06-build-ci.md](../plan/06-build-ci.md#linux-reference-build-in-wsl2).

---

## Connect your AI agent

The agent starts the adapter itself. You only tell it where the adapter is. The adapter finds the
running AISlicer and its access token on its own, as long as both run as the same user.

### Claude Code

```powershell
claude mcp add aislicer -- C:\dev\AISlicer\tools\aislicer-mcp\target\release\aislicer-mcp.exe
```

On Linux: `claude mcp add aislicer -- ~/AISlicer/tools/aislicer-mcp/target/release/aislicer-mcp`.

### Claude Desktop

Add AISlicer as a local connector: open **Settings → Developer → Edit Config**, or edit
`%APPDATA%\Claude\claude_desktop_config.json` directly. Add the server, then quit Claude Desktop
from the tray icon and start it again. AISlicer then appears in the connectors list of the chat
box (the **+** / tools menu), where you can turn it on and off per chat:

```json
{
  "mcpServers": {
    "aislicer": {
      "command": "C:\\dev\\AISlicer\\tools\\aislicer-mcp\\target\\release\\aislicer-mcp.exe"
    }
  }
}
```

### Cursor and other MCP clients

Any client that runs local (stdio) MCP servers works. Give it the adapter's path as the command,
with no arguments. For Cursor, add the same `mcpServers` block as above to `~/.cursor/mcp.json`.

### Settings you rarely need

The adapter finds AISlicer by these defaults. Set the variables only for an unusual setup.

| Variable | Windows default | Linux default |
|---|---|---|
| `AISLICER_SOCKET` | `\\.\pipe\elegooslicerai-<your user SID>` | `$XDG_RUNTIME_DIR/elegooslicerai/rpc.sock` |
| `AISLICER_TOKEN_FILE` | `%APPDATA%\ElegooSlicerAI\aislicer\mcp_token` | `~/.config/ElegooSlicerAI/aislicer/mcp_token` |

---

## Check that it works

1. Start AISlicer with MCP switched on (see above).
2. Start your agent and ask: *"What version of AISlicer is running?"* The agent calls `app_info`
   and answers with the version and the graphics card.
3. Put any STL file in your `Documents` folder and ask: *"Import Documents\test.stl and slice
   it."* The model appears in the AISlicer window and gets sliced. The undo history (the undo
   arrow's drop-down above the 3D view) shows a step named `AI: model.import`.

If the agent sees only one tool, `aislicer_status`, then AISlicer was not running (or MCP was
not switched on) when the agent started. Start AISlicer, then ask the agent to call
`aislicer_status`, which connects and loads all the tools. More help is under
[Troubleshooting](usage.md#troubleshooting).

---

## Updating

```powershell
cd C:\dev\AISlicer
git pull
cmake --build build --config Release --target OrcaSlicer
cd tools\aislicer-mcp; cargo build --release
```

Run the `cmake` line from the PowerShell window where you set `$env:Path` in step 3. Rebuild the
libraries (`build_win.bat -d`) only when the `deps/` folder changed.
