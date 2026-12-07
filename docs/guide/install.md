# Install ElegooSlicer AI on Windows

ElegooSlicer AI installs **next to** the official ElegooSlicer and does not change it: it has its own
program folder, Start menu entry, uninstall entry and settings.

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

**Language:** Preferences > General > Language; all the languages of ElegooSlicer are included.

**Files and links:** to open .3mf/.stl/.step files with ElegooSlicer AI, turn on the file associations
in its Preferences (they are separate from the official app's). `elegooslicer://` links from the
web keep opening the official ElegooSlicer while it is installed.

**Uninstall:** Settings > Apps > ElegooSlicer AI > Uninstall (or "Uninstall" in its Start menu folder).
It removes the program folder and its shortcuts; your settings in `%APPDATA%\ElegooSlicerAI` stay (delete
that folder by hand to remove them). The official ElegooSlicer is not affected.
