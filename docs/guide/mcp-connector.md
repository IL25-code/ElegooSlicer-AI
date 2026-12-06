# Connect Claude (and other AI apps) to ElegooSlicer AI

ElegooSlicer AI has an MCP server built in. An AI app connects to it through the small adapter
`aislicer-mcp.exe`, which the installer puts next to the slicer, in
`C:\Program Files\ElegooSlicer AI\`.

**First, in ElegooSlicer AI:** Preferences → General → Features → turn on **AI agent connection
(MCP)**, then restart the slicer. Only your own Windows user account can connect.

| App | How it connects | Section |
|---|---|---|
| Claude Desktop | Desktop extension (`.mcpb`), one double-click | [Claude Desktop](#claude-desktop) |
| Claude Code | Command | [Claude Code](#claude-code) |
| Claude Code, Cursor, any app that takes a URL | Local URL with a token | [By URL](#by-url) |

---

## Claude Desktop

1. Open the Start menu and click **Add ElegooSlicer AI to Claude Desktop**. Or double-click
   `ElegooSlicer-AI.mcpb` in `C:\Program Files\ElegooSlicer AI\`.
2. Claude Desktop opens and asks you to install the extension. Click **Install**.
3. The extension appears in Claude Desktop's settings, under **Extensions**, where you can turn it
   off or remove it.

There is nothing to fill in: the extension finds the running slicer by itself. Every Claude account
you use in Claude Desktop gets the same instructions from the server (check the connection first,
how the Yes dialogs work, the slicing knowledge base), so nothing depends on chat memory.

> **Why not "Add custom connector" with a URL?** Connectors added by URL in Claude Desktop and
> claude.ai are called from Anthropic's servers, so they need a public HTTPS address. The slicer
> only listens on this computer, so use the extension.

## Claude Code

```powershell
claude mcp add elegooslicer -- "C:\Program Files\ElegooSlicer AI\aislicer-mcp.exe"
```

## By URL

For apps that only take a URL. Off by default.

1. In ElegooSlicer AI: Preferences → General → Features → **MCP HTTP port**: enter a port, for
   example `8765` (0 = off). Restart the slicer.
2. Read your access token (a random key, stored in a file only your user can read):

   ```powershell
   Get-Content "$env:APPDATA\ElegooSlicerAI\aislicer\mcp_token"
   ```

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
- Then start the slicer and ask again: the other tools appear once it is reachable.

Then try: *"Import Documents\test.stl, slice it and tell me the print time."* Starting a print
always shows a Yes/No dialog in the slicer window first.
