# Clippi - Clipboard Buttons

**Version 1.2.4** | December 30, 2026 | Author: Glenn Madine

Clippi is a small Windows program that shows one button for each piece of text you paste often: chat replies, meeting request text, ticket notes, command lines. Click a button and the text is on the clipboard. It can ask for up to two values first, such as the software name.

Clippi only copies and pastes text. It never runs the commands it copies.

A second program, **Clippi Editor**, creates and edits the buttons.

Both are plain Win32 / C++17 programs with no external libraries.

## Contents

- [Files](#files)
- [Building](#building)
- [Installing and updating](#installing-and-updating)
- [Using Clippi](#using-clippi)
- [Using Clippi Editor](#using-clippi-editor)
- [Button file format](#button-file-format)
- [What goes on the clipboard](#what-goes-on-the-clipboard)
- [Where settings are stored](#where-settings-are-stored)
- [Troubleshooting](#troubleshooting)
- [Known limitations](#known-limitations)
- [Version history](#version-history)

## Files

| File | Purpose |
|---|---|
| `ClipBoardButtons.cpp` | Clippi, the main program |
| `ClippiEditor.cpp` | Clippi Editor |
| `ClippiCommon.h` | Shared code: JSON parser, file and text helpers, Base64, PNG size, dialog template |
| `ClippiRichText.h` | Shared code: RTF, HTML and plain-text conversion, picture helpers |
| `resource.h` | Version number, author, date and resource IDs for both programs |
| `ClipBoardButtons.rc`, `ClippiEditor.rc` | Icon and version information; Clippi's also embeds the default buttons |
| `ClipBoardButtonDefinitions.json` | Default buttons, built into Clippi |
| `Clippi.ico` | Icon for both programs |
| `ClipBoardButtons.exe.manifest`, `ClippiEditor.exe.manifest` | Application manifests: run as the current user, use the modern Windows controls |

To change the version, edit the numbers and strings in `resource.h`, then rebuild both programs.

## Building

### Visual Studio

Create two **Windows Desktop Application** projects (C++17, Unicode, Windows subsystem):

| Project | Add these files |
|---|---|
| `ClipBoardButtons` | `ClipBoardButtons.cpp`, `ClipBoardButtons.rc`, `ClippiCommon.h`, `ClippiRichText.h`, `resource.h` |
| `ClippiEditor` | `ClippiEditor.cpp`, `ClippiEditor.rc`, `ClippiCommon.h`, `ClippiRichText.h`, `resource.h` |

Keep `Clippi.ico` and `ClipBoardButtonDefinitions.json` in the same folder as the `.rc` files. The source code names the libraries it needs, so no linker settings have to be added.

### MinGW-w64

```sh
windres ClipBoardButtons.rc clippi_res.o
g++ -std=c++17 -O2 -municode -mwindows -static ClipBoardButtons.cpp clippi_res.o -o ClipBoardButtons.exe -lcomctl32 -lole32 -lwindowscodecs -luuid -lgdi32

windres ClippiEditor.rc editor_res.o
g++ -std=c++17 -O2 -municode -mwindows -static ClippiEditor.cpp editor_res.o -o ClippiEditor.exe -lcomctl32 -lcomdlg32 -lole32 -lwindowscodecs -luuid -lgdi32
```

## Installing and updating

1. Put `ClipBoardButtons.exe` and `ClippiEditor.exe` in the same folder.
2. Run `ClipBoardButtons.exe`.

On first run, Clippi creates the button file and fills it with the default buttons:

```text
%USERPROFILE%\Clippi_Storage\ClipBoardButtonDefinitions.json
```

An existing button file is never overwritten, so updating Clippi keeps your buttons. It also means that new default buttons don't appear on a PC that already has the file.

**When updating, replace both `.exe` files on every PC.** The title bar shows Clippi's version.

## Using Clippi

1. Choose a group on the left.
2. Click a button. If Clippi asks for a value, type it. The first value is required; the second can be left empty.
3. Paste with Ctrl+V in the other program, or click **Paste** in Clippi.

| Control | What it does |
|---|---|
| **Paste** (Alt+P) | Switches back to the window you used before Clippi and presses Ctrl+V there |
| **Edit Clips** (Alt+E) | Opens the button file in Clippi Editor, or in Notepad if the editor isn't in the same folder |
| **Always on top** (Alt+T) | Keeps Clippi above other windows |
| **Exit** (Alt+X) | Closes Clippi |
| **About** | Shows the version, author and date |
| F5 | Reloads the button file |
| Ctrl+Tab, Ctrl+Shift+Tab | Next or previous group (also Ctrl+PgDn, Ctrl+PgUp) |

Buttons reload by themselves after you save in the editor.

Drag the window's edges to make it larger. Clippi remembers its position, size, last group and the "Always on top" setting.

## Using Clippi Editor

The list on the left shows every button. **Add**, **Duplicate**, **Delete**, **Move Up** and **Move Down** manage the list. The right side shows the selected button:

| Field | Meaning |
|---|---|
| Button label | The text on the button in Clippi (required) |
| Group | The group it appears in; empty means "General" |
| Prompt title | If filled in, Clippi asks for this value and puts it where `%XXX%` is |
| Second prompt title | The same for `%YYY%`; the answer is optional |
| Text to paste | The text, shown the way it will paste |

Groups appear in Clippi in the order they first occur in the list.

**Formatting:** the toolbar has bold, italic, underline, strikeout, font, color, link, picture and clear format. Text pasted from Word, Outlook, Teams or a browser keeps its formatting, and a copied screenshot is added as a picture.

**Files:** **Insert from HTML/RTF file** adds a file's contents at the cursor. **Export RTF** and **Export HTML** save the current button's text.

| Shortcut | Action |
|---|---|
| Ctrl+S | Save |
| Ctrl+N | Add a button |
| Ctrl+B, Ctrl+I, Ctrl+U | Bold, italic, underline |
| Ctrl+L, Ctrl+E, Ctrl+R, Ctrl+J | Align left, center, right, justify |
| Ctrl+Shift+V | Paste as plain text |

Each save first copies the previous button file to `ClipBoardButtonDefinitions.json.bak`.

## Button file format

The button file is a JSON array with one object per button. Clippi Editor writes it for you, but it can also be edited by hand.

```json
[
    {
        "group": "Chat",
        "buttonText": "Ask user: Are you ready for remote",
        "pasteText": "Are you ready for me to remote into your PC and install %XXX%?\\n\\nPlease save your work first.",
        "inputBoxTitle": "Software Name"
    }
]
```

| Field | Meaning |
|---|---|
| `buttonText` | Button label |
| `pasteText` | Text to copy, with the markup below |
| `group` | Optional group name; "General" if missing |
| `inputBoxTitle` | Title of the first prompt; empty for no prompt |
| `inputBoxTitle2` | Optional title of the second prompt |
| `rawText` | Optional. `true` copies `\n` and `\t` in the text literally, for paths such as `\\server\tools\new` |

### Markup in `pasteText`

| Markup | Meaning |
|---|---|
| `\\n` | Line break (two backslashes in the JSON); use `\\n\\n` for a blank line |
| `\\t` | Tab |
| `%XXX%`, `%YYY%` | Replaced by the first and second prompt answers |
| `%RTF:<base64>%` | The formatted version of the text, written by Clippi Editor |
| `%IMG:<base64>%` | A PNG picture (older files) |
| `%HTML:<base64>%` | A ready-made HTML version (older files) |

With `"rawText": true`, write a line break as `\n` with one backslash. Any other backslash in JSON must be doubled, as usual: `C:\\Temp`.

Line breaks at the end of the text are not copied. The button file can be up to 32 MB.

## What goes on the clipboard

| Kind of button | Plain text | RTF | HTML |
|---|:---:|:---:|:---:|
| Plain, one line | Yes | | |
| Plain, more than one line | Yes | | Yes |
| Formatted, or with a picture | Yes | Yes | Yes |

The program you paste into picks the version it wants:

- **Plain text:** Notepad, command prompts and other text-only programs
- **RTF:** Word and Outlook
- **HTML:** Teams, browsers and web mail

Clippi builds the HTML from the RTF when you click the button, so pictures are stored only once.

## Where settings are stored

| What | Where |
|---|---|
| Buttons | `%USERPROFILE%\Clippi_Storage\ClipBoardButtonDefinitions.json` |
| Previous version of the buttons | The same path with `.bak` added |
| Window position and size | `HKCU\Software\ClipBoardButtons`, value `Window` |
| Last group | `HKCU\Software\ClipBoardButtons`, value `LastGroup` |
| Always on top | `HKCU\Software\ClipBoardButtons`, value `AlwaysOnTop` |

To uninstall, delete the two `.exe` files, the `Clippi_Storage` folder and the registry key.

## Troubleshooting

**Line breaks or blank lines are missing in Teams.** Check that the title bar says 1.2.4 or later, then click the button again before pasting. Text already on the clipboard came from the older version.

**The button file contains `\u0000`.** Clippi Editor versions before 1.2.4 added it on Windows 11. Clippi 1.2.4 ignores it. To clean the file, change any button in Clippi Editor 1.2.4 and save.

**Text pasted into Outlook or Word arrives in Calibri 11.** Choose **Keep Text Only** in the paste options to match the text around it.

**`%XXX%` isn't filled in when pasting formatted text.** Part of the placeholder has different formatting. Select all of it in the editor and format it the same way.

**Clippi reports a JSON error.** The message gives the line and column. Fix it there, or go back to the `.bak` file.

**Nothing happens when you click Paste.** Click in the target window first, then in Clippi. The status line shows where the text went.

To see exactly what a button put on the clipboard as plain text, run this in PowerShell:

```powershell
(Get-Clipboard -Raw) -replace "`r","<CR>" -replace "`n","<LF>" -replace "`v","<VT>"
```

Each line break should show as `<CR><LF>`.

## Known limitations

- Pictures in pasted HTML that are only a web address are not downloaded.
- HTML conversion is close but not exact. Merged table cells, line spacing and shading are lost.
- Clippi Editor can look blurry on a second monitor with a different scaling setting. Clippi itself adjusts to each monitor.

## Version history

### 1.2.4 (December 30, 2026)

- Fixed: blank lines were lost when pasting formatted buttons into Teams. They are now written as HTML that Teams keeps.
- Fixed: on Windows 11, Clippi Editor saved a hidden NUL character (`\u0000`) and stored plain text as formatted text.
- Buttons affected by that problem work as they are, and are cleaned up the next time the file is saved in Clippi Editor.

### 1.2.3 (December 30, 2026)

- Plain buttons with more than one line also put an HTML version on the clipboard, so Teams keeps the line breaks.
- Fixed: Shift+Enter in an unformatted button was saved as a vertical tab instead of a line break.

### 1.2.2 (December 23, 2026)

- The window can be resized, and its position and size are remembered.

### 1.2.0 and 1.2.1

- Clippi Editor shows and edits formatted text, with links, pictures and tables.
- Shared code moved into `ClippiCommon.h` and `ClippiRichText.h`.
- Pictures are stored once: Clippi builds the HTML version from the RTF.
- Added `rawText`, an optional second prompt and support for monitors with different scaling.
