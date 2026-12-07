# Install ElegooSlicer AI on Windows

ElegooSlicer AI installs **next to** the official ElegooSlicer and does not change it: it has its own
program folder, Start menu entry, uninstall entry and settings. The user guide, from install to
printing with an AI app, is [README.md](README.md).

| | ElegooSlicer AI | Official ElegooSlicer |
|---|---|---|
| Installer | `ElegooSlicer_AI_Windows_Installer_V<version>.exe` | `ElegooSlicer_Windows_Installer_V<version>.exe` |
| Program folder | `C:\Program Files\ElegooSlicerAI\` | `C:\Program Files\ElegooSlicer\` |
| Program | `elegoo-ai-slicer.exe` | `elegoo-slicer.exe` |
| Settings, presets, logs | `%APPDATA%\ElegooSlicerAI` | `%APPDATA%\ElegooSlicer` |
| Shortcuts, Settings > Apps | "ElegooSlicer AI" | "ElegooSlicer" |

**Install:** run the installer (it asks for administrator rights) and keep the suggested folder. If an
older ElegooSlicer AI is installed, the installer offers to remove it first; it never looks at the
official ElegooSlicer, and it only asks to close ElegooSlicer AI, not ElegooSlicer.

The program folder also holds the MCP adapter `aislicer-mcp.exe` and the Claude Desktop extension
`ElegooSlicer-AI.mcpb`: to connect Claude, see [mcp-connector.md](mcp-connector.md).

## Connect AI apps (installer page)

After the folder page the installer shows **Connect AI apps**: the AI apps it finds for your Windows
account, each checked. For every checked app it adds ElegooSlicer AI as the MCP server `elegooslicer`
(the program `aislicer-mcp.exe` in the program folder). To use it, ElegooSlicer AI must be running with
Preferences > General > Features > AI agent connection (MCP) on.

| App | What the installer changes | Found when this exists |
|---|---|---|
| Claude Code | `claude mcp add --scope user elegooslicer -- <program>` (or `mcpServers` in `%USERPROFILE%\.claude.json` if `claude` is not on PATH) | `%USERPROFILE%\.claude` |
| Codex (CLI, IDE extension, app) | `[mcp_servers.elegooslicer]` in `%USERPROFILE%\.codex\config.toml` (`CODEX_HOME` if set) | that folder |
| Antigravity (app, IDE, `agy`) | `mcpServers` in `%USERPROFILE%\.gemini\config\mcp_config.json` | `%USERPROFILE%\.gemini\config` |
| Gemini CLI | `mcpServers` in `%USERPROFILE%\.gemini\settings.json` | `%USERPROFILE%\.gemini` |
| Cursor | `mcpServers` in `%USERPROFILE%\.cursor\mcp.json` | `%USERPROFILE%\.cursor` |
| VS Code | `servers` in `%APPDATA%\Code\User\mcp.json` | `%APPDATA%\Code\User` |
| Claude Desktop | opens `ElegooSlicer-AI.mcpb`; Claude Desktop asks you to **Install** it | an app that opens `.mcpb` files |

Only the `elegooslicer` entry is touched: other settings stay. Before a file changes, the old one is kept
next to it as `<file>.elegooslicer-ai.bak` (Claude Code keeps its own backups when its `claude` command
does the change). A file that cannot be read as that app's settings (for example a `mcp.json` with
comments) is left alone and the installer log says so. Restart an app that is open to see the server.
To check: `claude mcp list`, `codex mcp list`, `agy mcp list`, `gemini mcp list`, or the app's MCP
settings, show `elegooslicer`.

The page only works for the account that is signed in: if Windows asks for another account's password
to install (a standard account), the page says the apps are skipped. Connect them from your own account
by running `"C:\Program Files\ElegooSlicerAI\aislicer-mcp.exe" --register <app>` (apps: `claude-code`,
`codex`, `antigravity`, `gemini`, `cursor`, `vscode`, `claude-desktop`; `--detect` lists the ones found,
`--unregister <app>` removes the entry).

**Silent install** (`/S`) connects no app unless you name them:
`ElegooSlicer_AI_Windows_Installer_V<version>.exe /S /AIAPPS=claude-code,codex`.

Close the AI apps before you update or uninstall ElegooSlicer AI: while they run, they keep
`aislicer-mcp.exe` open and Windows cannot replace or delete it.

**Language:** Preferences > General > Language; all the languages of ElegooSlicer are included.

**Files and links:** to open .3mf/.stl/.step files with ElegooSlicer AI, turn on the file associations
in its Preferences (they are separate from the official app's). `elegooslicer://` links from the
web keep opening the official ElegooSlicer while it is installed.

**Uninstall:** Settings > Apps > ElegooSlicer AI > Uninstall (or "Uninstall" in its Start menu folder).
It first removes the `elegooslicer` entry from the AI apps the installer connected (the `.bak` files
stay; the Claude Desktop extension stays too: remove it in Claude Desktop under Settings > Extensions),
then the program folder and its shortcuts; your settings in `%APPDATA%\ElegooSlicerAI` stay (delete
that folder by hand to remove them). The official ElegooSlicer is not affected.

## Printer pages (Elegoo printer tab)

The installer ships the Elegoo printer web pages from the newest public release of
[elegoo-fdm-web](https://github.com/elegooofficial/elegoo-fdm-web/releases) (20260625), fetched by
`scripts/download_web_dep.*`. The official ElegooSlicer can carry newer ones (2026-07-24 in 1.5.3).
Elegoo publishes these pages without a license, so they are never committed here. To build an
installer with the newer pages from your own official install, run
`scripts\use_official_web_pages.ps1 -To build\pkg` after `cmake --install` and before makensis.
