# ElegooSlicer AI user guide

ElegooSlicer AI is the official ElegooSlicer 1.5.3 with an MCP server built in. MCP is the way AI
apps such as Claude, Codex or Cursor use other programs. With it, an AI app on your computer can
import models, change settings, slice, show previews, export G-code and send prints, the same way
you do in the slicer window.

It installs next to the official ElegooSlicer and does not change it. Both can be installed and
run at the same time.

More detail:

- [install.md](install.md): what the installer does, the "Connect AI apps" page, silent install,
  uninstall.
- [mcp-connector.md](mcp-connector.md): connecting Claude Desktop, Claude Code and apps that take a
  URL, by hand.
- For developers: see [10. For developers](#10-for-developers).

## 1. Install

1. Run `ElegooSlicer_AI_Windows_Installer_V<version>.exe`. It asks for administrator rights.
2. Keep the suggested folder, `C:\Program Files\ElegooSlicerAI\`.
3. On the **Connect AI apps** page, keep the apps you want checked. See section 4.
4. Finish. The Start menu and desktop now have **ElegooSlicer AI**.

On a Mac: [Mac install](../../README.md#macos).

## 2. First start

ElegooSlicer AI keeps its own settings in `%APPDATA%\ElegooSlicerAI` (on a Mac:
`~/Library/Application Support/ElegooSlicerAI`). It does not share presets or printers with the official ElegooSlicer. On the first start the setup wizard asks for your printers
and filaments, as ElegooSlicer does. Add your Elegoo printers as you would in ElegooSlicer.

## 3. Turn on the AI connection

The connection is off until you turn it on.

1. In ElegooSlicer AI open **Preferences > General > Features**.
2. Turn on **AI agent connection (MCP)**.
3. Restart ElegooSlicer AI.

Leave **MCP HTTP port** at 0 unless an app needs a URL (see [By URL](mcp-connector.md#by-url)).

## 4. Connect your AI apps

Pick one way per app:

- **Installer page.** The **Connect AI apps** page adds the server `elegooslicer` to Claude Code,
  Codex, Antigravity, Gemini CLI, Cursor and VS Code. For Claude Desktop it opens the extension
  file; click **Install** in Claude Desktop. Details: [install.md](install.md#connect-ai-apps-installer-page).
- **Claude Desktop extension.** Install `ElegooSlicer-AI.mcpb` from the program folder in
  Claude Desktop: **Settings > Extensions > Advanced settings > Install Extension**. Details:
  [mcp-connector.md](mcp-connector.md#claude-desktop).
- **Command.** Run, from your own account:

  ```powershell
  & "C:\Program Files\ElegooSlicerAI\aislicer-mcp.exe" --register claude-code
  ```

  Apps: `claude-code`, `codex`, `antigravity`, `gemini`, `cursor`, `vscode`, `claude-desktop`.
  `--detect` lists the apps found. `--unregister <app>` removes the entry.

  On a Mac use this way for every app except Claude Desktop
  ([by hand](mcp-connector.md#claude-desktop-on-a-mac)):

  ```bash
  "/Applications/ElegooSlicer AI.app/Contents/MacOS/aislicer-mcp" --register claude-code
  ```

Restart an AI app that was open, so it loads the new server.

To check: ask the AI app *"Run aislicer_status."* It says whether the slicer is reachable.

## 5. What the AI can do

The tools mirror the slicer window:

| Group | What it does |
|---|---|
| Project | New, open, save, undo, redo, read the project state |
| Models | Import, move, rotate, scale, arrange, auto orient, lay flat, cut, split, merge, clone, parts and modifiers, export STL |
| Settings and presets | Search, read and change print, filament and printer settings; select, compare, save and delete presets |
| Plates and filaments | Add, select, delete plates; move objects; plate settings; filament count and colours |
| Painting | Supports, seams, colours, fuzzy skin |
| Slicing | Slice, wait, cancel, result (time, filament), compare two slices |
| Pictures | Images of the model, the sliced preview and the painting, so the AI can check its work |
| Export | G-code, 3MF, sliced 3MF, toolpaths as OBJ |
| Printers | List printers, status and temperatures, material slots, upload a file, start a print |

It also reads a slicing knowledge base (warping, stringing, overhangs, strength, speed vs quality).

## 6. What the AI cannot do

- **It cannot start a print by itself.** Starting a print always shows a Yes/No dialog in the
  slicer window. Only you can click **Yes**. If nobody answers within 120 seconds, it counts as No.
- The same Yes/No dialog appears before it deletes a preset, sets custom G-code, or opens a project
  with custom G-code.
- There are no pause, resume or stop tools. Use the printer or the slicer's Device tab for that.
- It cannot start a file that is already on an Elegoo printer. It uploads a new file and starts that.
- It only reads and writes files in your user folder. It cannot touch the slicer's settings folder,
  `AppData` (on a Mac `~/Library`) or hidden folders such as `.ssh`. It does not overwrite a file unless asked to.
- Any other dialog that opens while the AI works is answered No or Cancel, never Yes.

## 7. Privacy

- The connection is local. The slicer listens only on this computer, and only your user account
  can connect.
- The adapter proves itself with a random token in `%APPDATA%\ElegooSlicerAI\aislicer\mcp_token`
  (Mac: `~/Library/Application Support/ElegooSlicerAI/aislicer/mcp_token`).
  Only your account can read that file. Treat it like a password.
- The HTTP port is off by default (0). When on, it answers only on `127.0.0.1`, needs the token,
  and refuses calls from web pages.
- What the AI reads (model names, settings, preview images) goes to your AI app and its provider,
  like anything else you show it.
- This build sends no crash reports to Elegoo and does not check for Elegoo app updates. Printer
  passwords and access codes are kept out of its log.

## 8. Troubleshooting

**aislicer_status says the slicer is not reachable.**
- Start ElegooSlicer AI.
- Check that **AI agent connection (MCP)** is on, and restart the slicer after turning it on.
- The slicer and the AI app must run under the same user account.
- Then ask the AI to run aislicer_status again. The other tools are always listed, but only work once
  it is reachable.

**The tools show up twice.** Two servers point to the slicer.
- Claude Desktop: use the extension only. Remove any `"elegooslicer-ai"` entry under `mcpServers`
  in Claude Desktop's config (**Settings > Developer > Edit Config**), then restart it.
- Claude Code: run `claude mcp list`. Keep one entry and remove the others with
  `claude mcp remove <name>` (add `--scope project` or `--scope user` if it asks).
- Other apps: check their MCP settings for a second entry.

**The installer cannot replace `aislicer-mcp.exe` ("Error opening file for writing").** An AI app
is still running it. Close the AI apps (Claude Code, Codex, Cursor, VS Code, and the like), then
click **Retry**. Close them before you update or uninstall.

**macOS blocks the app at its first start.** It has no Apple certificate. Allow it once, as in step 3
of the [Mac install](../../README.md#macos).

**The print dialog did not appear.** Look for it in the slicer window; it may be behind other
windows. After 120 seconds it counts as No. The AI is told not to retry a No without asking you.

## 9. Uninstall

**Settings > Apps > ElegooSlicer AI > Uninstall.** It removes the `elegooslicer` entries the
installer added to your AI apps, then the program. Remove the Claude Desktop extension in Claude
Desktop under **Settings > Extensions**. Your settings in `%APPDATA%\ElegooSlicerAI` stay; delete
that folder by hand to remove them. The official ElegooSlicer is not affected. Details:
[install.md](install.md). On a Mac: see the [Mac install](../../README.md#macos).

## 10. For developers

ElegooSlicer AI changes only a few of Elegoo's files; they are listed in
[upstream-hooks.md](../plan/upstream-hooks.md). To bring in a new ElegooSlicer release, follow
[upstream-merge.md](../plan/upstream-merge.md) and check the result with
`python scripts/check_upstream_hooks.py`.
