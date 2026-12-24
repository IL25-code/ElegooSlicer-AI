# Connect Claude (and other AI apps) to ElegooSlicer AI

ElegooSlicer AI has an MCP server built in. An AI app connects to it through the small adapter
`aislicer-mcp.exe`, which the installer puts next to the slicer, in
`C:\Program Files\ElegooSlicerAI\` (installing: [install.md](install.md); the whole path from install to
printing: [README.md](README.md)). On a Mac it is inside the app:
`/Applications/ElegooSlicer AI.app/Contents/MacOS/aislicer-mcp`.

**First, in ElegooSlicer AI:** Preferences → General → Features → turn on **AI agent connection
(MCP)**, then restart the slicer. Only your own user account can connect.

| App | How it connects | Section |
|---|---|---|
| Claude Desktop | Desktop extension (`.mcpb`), one double-click | [Claude Desktop](#claude-desktop) |
| Claude Code | Command | [Claude Code](#claude-code) |
| Codex, Antigravity, Gemini CLI, Cursor, VS Code | The installer's Connect AI apps page, or `aislicer-mcp.exe --register <app>` | [install.md](install.md#connect-ai-apps-installer-page) |
| Claude Code, Cursor, any app that takes a URL | Local URL with a token | [By URL](#by-url) |

---

## Claude Desktop

This extension is for Windows. On a Mac: [Claude Desktop on a Mac](#claude-desktop-on-a-mac).

The extension `ElegooSlicer-AI.mcpb` carries its own copy of the adapter, so updating the slicer
never touches the copy Claude Desktop runs. It is in `C:\Program Files\ElegooSlicerAI\` once the
installer has run, or in `build\connector\` after `tools\connector\pack.ps1` in a source build.

**Install (or update):**

1. In Claude Desktop: **Settings** → **Extensions** (newer versions: **Settings** → **Desktop app**,
   then **Manage** next to Extensions) → **Advanced settings** → section **Extension Developer** →
   **Install Extension…**
2. Choose `ElegooSlicer-AI.mcpb` and confirm with **Install**. Double-clicking the file may open the
   same dialog, depending on the Claude Desktop version.
3. To update, install the newer `.mcpb` the same way: it replaces the installed version (same
   extension id, `local.mcpb.il25-code.elegooslicer-ai`). Extensions installed from a file do not
   update by themselves.

**Turn it off or on:** **Settings** → **Extensions**, click **ElegooSlicer AI** and use its switch.
Off, Claude does not see the slicer's tools; nothing changes in the slicer. **Uninstall** is on the
same page.

**Only once:** if you added the slicer by hand before (an `"elegooslicer-ai"` entry under `mcpServers` in Claude
Desktop's config, **Settings** → **Developer** → **Edit Config**), remove that entry and restart Claude Desktop, or the tools are loaded twice.

There is nothing to fill in: the extension finds the running slicer by itself. Every Claude account
you use in Claude Desktop gets the same instructions from the server (check the connection first,
how the Yes dialogs work, the slicing knowledge base), so nothing depends on chat memory. If it does
not connect, Claude Desktop's `mcp.log` and `mcp-server-ElegooSlicer AI.log` (in its logs folder)
say why.

> **Why not "Add custom connector" with a URL?** Connectors added by URL in Claude Desktop and
> claude.ai are called from Anthropic's servers, so they need a public HTTPS address. The slicer
> only listens on this computer, so use the extension.

## Claude Desktop on a Mac

In Claude Desktop open **Settings** → **Developer** → **Edit Config**, add this to
`claude_desktop_config.json`, and restart Claude Desktop:

```json
{
  "mcpServers": {
    "elegooslicer": {
      "command": "/Applications/ElegooSlicer AI.app/Contents/MacOS/aislicer-mcp"
    }
  }
}
```

## Claude Code

The installer's Connect AI apps page does this for you. By hand:

```powershell
claude mcp add --scope user elegooslicer -- "C:\Program Files\ElegooSlicerAI\aislicer-mcp.exe"
```

On a Mac:

```bash
claude mcp add --scope user elegooslicer -- "/Applications/ElegooSlicer AI.app/Contents/MacOS/aislicer-mcp"
```

`--scope user` makes it available in every folder; without it, only in the current one.

## By URL

For apps that only take a URL. Off by default.

1. In ElegooSlicer AI: Preferences → General → Features → **MCP HTTP port**: enter a port, for
   example `8765` (0 = off). Restart the slicer.
2. Read your access token (a random key, stored in a file only your user can read):

   ```powershell
   Get-Content "$env:APPDATA\ElegooSlicerAI\aislicer\mcp_token"
   ```

   On a Mac: `cat ~/Library/Application\ Support/ElegooSlicerAI/aislicer/mcp_token`

3. Add the server with the URL and the token:

   ```powershell
   claude mcp add --transport http elegooslicer http://127.0.0.1:8765/mcp --header "Authorization: Bearer <token>"
   ```

   Other apps (Cursor's `~/.cursor/mcp.json`, and the like):

   ```json
   {
     "mcpServers": {
       "elegooslicer": {
         "url": "http://127.0.0.1:8765/mcp",
         "headers": { "Authorization": "Bearer <token>" }
       }
     }
   }
   ```

The port only answers on `127.0.0.1` (this computer), refuses requests without the token, and
refuses calls from web pages (any request with an `Origin` header). Treat the token like a
password. If the port is taken by another program, the slicer says so at startup: choose another
port.

---

## Check the connection

Ask Claude: *"Run aislicer_status."* It answers whether the slicer is reachable. If it isn't:

- ElegooSlicer AI isn't running, or **AI agent connection (MCP)** is off (it applies after a
  restart).
- Then start the slicer and ask again. The other tools are always listed, but only work once it is
  reachable; until then they answer that the slicer has to be started.

Then try: *"Import Documents\test.stl, slice it and tell me the print time."* Starting a print
always shows a Yes/No dialog in the slicer window first.
