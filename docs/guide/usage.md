# Using AISlicer with an AI agent

This guide assumes you have [installed](install.md) AISlicer and the `aislicer-mcp` adapter and
connected your agent.

- [Start a session](#start-a-session)
- [What to ask](#what-to-ask)
- [What the agent can do](#what-the-agent-can-do)
- [Slicing knowledge](#slicing-knowledge)
- [Printing](#printing)
- [Safety: what asks you first](#safety-what-asks-you-first)
- [Files the agent can use](#files-the-agent-can-use)
- [Undo](#undo)
- [Limits](#limits)
- [Troubleshooting](#troubleshooting)

---

## Start a session

1. **Start AISlicer with MCP switched on.** Turn on **Preferences → General → Features → AI agent connection (MCP)** once and restart AISlicer; it stays
   on. Starting AISlicer with the environment variable `AISLICER_MCP=1` also works, for that run.
2. **Start your agent** (Claude Code, Claude Desktop, ...). It starts the adapter and connects.
3. **Ask in plain language.** Keep the AISlicer window visible: every change appears there as the
   agent makes it, and you can click and edit in between, as usual.

With MCP off, AISlicer behaves exactly like OrcaSlicer, and no agent can connect.

## What to ask

Talk to the agent as you would to someone sitting at your slicer. Some examples:

**Preparing a model**
- *"Import `Documents\models\bracket.stl`, put it flat on its largest face and center it."*
- *"Scale the vase to 150 mm tall and make it 2 copies, arranged on the plate."*
- *"Cut the figure at 40 mm height and keep both parts."*
- *"Add a modifier box over the top 5 mm of the part and give it 100% infill there."*

**Settings**
- *"Use the 0.20 mm Standard profile, but with 4 walls and 25% gyroid infill."*
- *"What does 'Ironing' do, and should I use it on this part?"*
- *"Compare the 'Draft' and 'Fine' print profiles and tell me what differs."*

**Supports and painting**
- *"Turn on tree supports, but block them on the logo face."*
- *"Put the seam at the back of the model."*
- *"Paint the top 3 mm in filament 2."*

**Slicing and checking**
- *"Slice the plate and tell me the print time and how much filament it uses."*
- *"Show me the preview of layers 1 to 20 colored by speed."*
- *"Render the model from the front and from the top."*
- *"Export the G-code to `Documents\prints\bracket.gcode`, then try 0.28 mm layers, export that
  too, and compare the two."*

**Fixing problems**
- *"My last print had stringing between the towers. What settings should I change?"*
- *"The corners lift off the bed with this ABS part. Help me fix it."*

**Printing**
- *"Upload plate 1 to my Voron and start the print."* AISlicer asks you on screen before the
  print starts.

## What the agent can do

About 75 tools, in these groups. The [tool catalog](../plan/03-tool-catalog.md) lists every tool
with its inputs and outputs.

| Group | Examples |
|---|---|
| **Project** | new, open, save `.3mf` projects, read the full project state, undo and redo |
| **Model** | import STL/3MF/STEP/OBJ, delete, duplicate, move, rotate, scale, mirror, lay flat, auto-orient, arrange, split, merge, cut, export STL |
| **Parts** | add parts, negative volumes, modifiers, support blockers and enforcers; change their type; set layer-height ranges with their own settings; choose a part's filament |
| **Settings and presets** | search and explain any setting, read and change settings for a preset, object, part or height range, select, save, compare and delete presets, set filament count and colours |
| **Painting** | paint supports, seams, colours and fuzzy skin on areas chosen by overhang angle, height range, box, face direction, smart fill from a point, or the whole part; clear paint; paint statistics |
| **Plates** | add, delete, select and rename plates, move objects between them, plate settings (bed type, print sequence) |
| **Slicing** | slice one plate or all, progress, cancel, results (time, filament, cost, warnings), `slice.compare` for two G-code files |
| **Output** | export G-code, a sliced `.3mf`, toolpaths as OBJ |
| **Rendering** | pictures of the model, the sliced preview (any view type and layer range), and painted areas |
| **Printers** | list printers, test the connection, upload, start a print (always confirmed by you), upload status and cancel, CANVAS filament trays of an Elegoo CC2 |

Pictures from the rendering tools go straight to the agent, so it can check its own work: is
the model upright, did the supports land where you wanted, does the preview look right?

## Slicing knowledge

AISlicer gives the agent 21 short guides, adapted from
[orcaslicer-mcp](https://github.com/maxellis/orcaslicer-mcp). They are MCP *resources*:
`aislicer://knowledge` lists them, and each one is `aislicer://knowledge/<topic>`.

| Topic group | Guides |
|---|---|
| `failures/` | stringing, warping, elephant foot, first-layer adhesion, layer splitting, overhangs, ringing, seam defects, under-extrusion |
| `considerations/` | strength, surface quality, dimensional accuracy, small features, speed vs quality, large nozzles, material and environment |
| `physics/` | cooling, retraction, flow limits, how settings affect each other |
| `interview` | the questions to ask before tuning a print |

Agents that support resources read them when a question calls for them. In Claude Code you can
also attach one with `@aislicer:aislicer://knowledge/failures/stringing`.

## Printing

### Set up the printer yourself, in AISlicer

The agent can use printers but **never sets them up**. You enter the address, API key or access
code in AISlicer: click the connection (Wi-Fi) icon next to the printer preset in the sidebar.
The agent cannot read these values or change where prints go.

| Printer | Notes |
|---|---|
| Klipper with **Moonraker**, **OctoPrint**, **PrusaLink**, and the other print hosts OrcaSlicer supports | Upload. Starting the print right after the upload works where the host supports it (`printer.list` shows `can_start`). Starting a file that is already on the printer works with Moonraker. |
| **Elegoo Centauri Carbon 2** | Through your **Elegoo account** in the printer's default cloud mode (see [Elegoo account](#elegoo-account)), or over the local network in **LAN-only mode** (printer screen → network settings). Both upload and start, with automatic CANVAS tray matching. |
| Bambu Lab printers | Not supported by the agent tools |

### How a print starts

1. The agent slices the plate and uploads it, for example with `printer.upload` and
   `start: true`.
2. **AISlicer shows a dialog**: the printer, the file, the estimated time and the filament use.
   For a CC2 it also shows which CANVAS tray feeds each filament.
3. The print starts only if **you click Yes**. If you click No, or nobody answers, the file is
   uploaded but not started.

No setting or tool argument can skip this dialog.

### Elegoo account

AISlicer can print to a printer bound to your Elegoo account, as ElegooSlicer does, while the
printer stays in cloud mode. Bind the printer to your account in the Elegoo app first.

1. Click the connection (Wi-Fi) icon next to the CC2 printer preset. **Host Type**:
   *Elegoo account (cloud)*.
2. Click **Browse**. The first time, Elegoo's sign-in page opens: sign in there.
3. Pick your printer from the list. **Test** should succeed. Click **OK**.
4. Slice and press **Print**. Choose **Upload and Print** to start at once. With a CANVAS,
   AISlicer shows which tray feeds each filament and asks before it starts.

Good to know:

- **One session per account.** Signing in to AISlicer may sign out ElegooSlicer, and signing in
  to ElegooSlicer (or another AISlicer) signs out AISlicer. AISlicer then tells you, and you sign
  in again with **Login/Test** in the Connection dialog.
- AISlicer signs in on **ElegooSlicer's sign-in page**, so Elegoo sees it as ElegooSlicer.
- Your Elegoo tokens are kept only in `aislicer\elegoo_account.json` in AISlicer's settings
  folder, readable by your user only. **Log Out** in the Connection dialog removes them.
- The **region** setting (Preferences) picks Elegoo's China or global cloud. After changing
  it, sign in again.
- The agent can upload, check the trays and the printer's state (`printer.status`), and ask to
  start a print, which waits for your Yes. It cannot sign in, sign out or see your account.

## Safety: what asks you first

| The agent wants to... | What happens |
|---|---|
| Start a print | A dialog asks you, every time |
| Change start/end G-code, any other `*_gcode` setting, or post-processing scripts | A dialog shows the new value and asks you, every time |
| Open a project whose presets contain custom G-code | The agent must ask you to trust the project, and the settings are shown to you |
| Read printer addresses, API keys, passwords or access codes | It gets `"<set>"` or `"<empty>"`, never the value |
| Change which printer or host prints go to | Refused |
| Overwrite a file | Only when it explicitly asks to overwrite |
| Delete a preset | A dialog asks you |

Secrets also stay out of AISlicer's log files.

**Only your own user account can connect.** AISlicer listens on a local socket (Linux) or named
pipe (Windows) that other users and other computers cannot open. Every client also needs the
secret token in your AISlicer settings folder.

## Files the agent can use

The agent can import from and save to **your home folder** (`C:\Users\<you>` or `/home/<you>`)
and its subfolders, such as Documents, Downloads or Desktop, except:

- hidden folders (names starting with a dot, such as `.ssh`),
- `AppData` on Windows,
- AISlicer's own settings folder,
- network shares, devices and other special paths.

Paths outside your home folder (for example `C:\dev\...` or another drive) are refused with
`PERMISSION_DENIED`. Keep the models you want the agent to use in your home folder.

## Undo

Every agent action that changes the project is **one undo step** named after the tool, such as
`AI: model.cut`. Undo it as you would your own edits (Ctrl+Z, or the undo arrow and its history
list), or ask the agent to undo.

- Selecting another plate counts as a step too, so the project shows as modified afterwards.
- Changes to presets (print, filament, printer settings) are not undo steps, as in OrcaSlicer.
  Use the preset's "discard changes" instead.

## Limits

- **One AISlicer, one window.** The agent works in the AISlicer that is open. Closing it ends
  the session.
- **No text or emboss tools yet.** Add text in the GUI yourself.
- **Spiral vase mode** can be turned off by the agent, but not on: OrcaSlicer asks you about
  related settings when it is turned on, so do that in the GUI.
- **Not every dialog is covered.** Some rare upstream dialogs may still pop up and wait for you.
- **macOS** has not been built or tested.

## Troubleshooting

**The agent sees only one tool, `aislicer_status`.**
AISlicer was not running with MCP switched on when the agent started. Start it that way,
then ask the agent to call `aislicer_status`. It connects and loads all the tools.

**`aislicer_status` says it cannot connect.**
- Is AISlicer running with MCP switched on? Check **Preferences → General → Features → AI agent connection (MCP)**, and restart AISlicer after
  turning it on.
- Do AISlicer and the agent run as the **same user**? The adapter refuses an AISlicer that runs
  as another account, and AISlicer refuses clients from other accounts.
- Did you set `AISLICER_SOCKET` or `AISLICER_TOKEN_FILE`? Remove them to use the defaults.

**`PERMISSION_DENIED` when importing or exporting.**
The path is outside your home folder or in a hidden folder. Move the file into your home folder,
for example `Documents`.

**`CONFIRMATION_DECLINED`.**
You clicked No, or nobody answered the dialog in time. Ask again when you are at the screen.

**`BUSY`.**
AISlicer is still slicing, exporting or arranging, or several uploads are already running. The
agent can wait for the job (`slice.wait`) or cancel it (`slice.cancel`).

**The CC2 says it is in cloud mode.**
Print through your [Elegoo account](#elegoo-account), or turn on LAN-only mode on the
printer. See [Printing](#printing).

**"AISlicer was signed out of your Elegoo account".**
Your account signed in on another client, such as ElegooSlicer. Sign in again with
**Login/Test** in the printer's Connection dialog.

**Linux: AISlicer stops at "Switching language failed".**
Generate the locale: `sudo locale-gen en_US.UTF-8`.

**Something else.**
AISlicer's log is in the `log` folder of its settings folder (`%APPDATA%\ElegooSlicerAI\log` or
`~/.config/ElegooSlicerAI/log`). Secrets are masked in it, so you can share it in an issue.
