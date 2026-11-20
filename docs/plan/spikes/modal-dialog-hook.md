# Spike: answering modal dialogs with wxModalDialogHook

Question (02-architecture.md §5): does the pinned wxWidgets 3.3 fork call `wxModalDialogHook` for
Orca's `MsgDialog`/`MessageDialog`, `DPIDialog`-derived dialogs and the GTK native message and file
dialogs, so one hook can answer every prompt an agent's call would otherwise block on?

## Result: yes, no fallback needed

Source level, in the fork AISlicer builds against (`deps/build/dep_wxWidgets-prefix/src/dep_wxWidgets`):

- `WX_HOOK_MODAL_DIALOG()` (which calls `wxModalDialogHook::CallEnter` and returns early with the
  hook's id) is the first statement of `ShowModal` in `src/gtk/dialog.cpp` (`wxDialog`),
  `src/gtk/msgdlg.cpp` (native `wxMessageDialog`), `src/gtk/filedlg.cpp` (native `wxFileDialog`),
  `src/gtk/dirdlg.cpp`, and the generic `msgdlgg.cpp`/`filedlgg.cpp`.
- Orca's dialogs all end in `wxDialog::ShowModal`: `DPIDialog::ShowModal` (`GUI_Utils.hpp:248`)
  pushes the dialog stack and calls it; `MsgDialog` and its subclasses (`MessageDialog`,
  `RichMessageDialog`, `ErrorDialog`, `WarningDialog`) do not override it except
  `RichMessageDialog::ShowModal`, which lays out its checkbox and calls `MsgDialog::ShowModal`.
  The few other overrides (`UnsavedChangesDialog`, `TextureImportDialog`, `FilamentMapDialog`,
  `MultiNozzleSyncDialog`) prepare and then call the base.

Runtime: `app.info` reports `dialogs.answered` and `dialogs.shown` (counted by the hook since MCP
started). The M1 end-to-end run asserts that `shown` does not change during the scenario.

## What the hook does

`src/aislicer/AutomationScope.cpp` registers one hook when the MCP service starts.

- Outside an agent call it returns `wxID_NONE` (the dialog is shown) and counts the dialog as shown.
- Inside an `AutomationScope` (every UI-thread tool body), and while a slicing or export job an agent
  started is still running, it describes the dialog and returns `PromptPolicy::decide`'s answer:
  - Native `wxMessageDialog`: message and buttons from `GetMessage()`/`GetMessageDialogStyle()`.
  - Orca `MsgDialog`: it keeps neither text nor style, so the hook reads the child windows: buttons by
    id (`wxID_YES/NO/OK/CANCEL`), text from `wxStaticText` and `wxHtmlWindow`.
  - File and directory dialogs: cancelled, reported as `prompt_unhandled` (tools take paths as arguments).
- The safe answer is never yes: No if offered, else Cancel, else OK (acknowledging a notice; with an
  error title or icon it is reported as `kind: "error"`). Each answer becomes a diagnostic in the tool
  result, or in the job's status for dialogs opened after the call returned (an error shown by the
  Plater's slice-completed handler).
- AISlicer's own confirmation dialog (named `aislicer_confirm`) is never answered by the hook. It
  declines itself after two minutes, because a claimed UI call has no timeout.

## Limits

- A rule table keyed by message text (for prompts whose right answer is not the safe default, such
  as "load as a single object") is not needed by the M1 tools and not built yet.
- Data-carrying dialogs (02 §5) are still avoided by the tools, not answered: the hook can only supply
  a return code.

## Verified

Under Xvfb against the real app: importing a 0.02 mm cube raises Orca's "Object too small" yes/no
prompt in `Plater::priv::load_files`; the hook answers No, the import returns the unscaled object, and
`app.info` reports `answered` up by one with `shown` unchanged. A `settings.set` of
`layer_change_gcode` with nobody at the screen returns `CONFIRMATION_DECLINED` after 120 s, leaves the
value unchanged, and the next calls answer normally through the adapter.
