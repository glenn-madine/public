# CMLogView

A Windows log viewer for Microsoft Configuration Manager (ConfigMgr / SCCM / MECM) client logs. It replaces CMTrace with clearer formatting, tabs, filtering, live tailing and automatic error-code explanations.

| | |
|---|---|
| **Version** | 1.5 |
| **Author** | Glenn Madine |
| **Created** | December 11, 2026 |
| **Language** | C++17, Win32 API (no MFC, no ATL) |
| **Platform** | Windows 10 / Windows 11, x64 |
| **Source** | `CMLogView.cpp` (about 2,500 lines) and `CMLogView.rc` |

## Contents

1. Overview
2. Features
3. Requirements
4. Building
5. Running CMLogView
6. User guide
7. Keyboard shortcuts
8. Menus
9. Settings file
10. Supported log formats
11. Troubleshooting
12. Architecture
13. Function reference
14. Extending CMLogView
15. Known limitations
16. Version history

## 1. Overview

ConfigMgr writes its client logs to `C:\Windows\CCM\Logs`. Each line carries a message, a timestamp with a timezone offset, a component name, a severity and a thread ID. CMTrace shows these as a plain grid. CMLogView shows the same data with:

- ISO dates and times, with optional UTC conversion
- the time gap between lines, so stalls stand out
- error and warning tinting, plus a tint for lines that mention errors
- the full message in a detail pane, with XML indented and coloured
- every error code in the line explained in plain words
- tabs, merged timelines, filters and a live tail that never moves your place

The program is a single C++ source file with a resource file for the icon and version information. It needs nothing installed beyond Windows itself.

## 2. Features

**Viewing**

- Virtual list: opens multi-megabyte logs instantly and scrolls smoothly at any size.
- Columns: Line, Date / Time, Δ prev, Type, Component, Thread, Message, Source, and Log file (shown only when logs are merged).
- Severity tinting: errors red, warnings amber, verbose lines grey.
- Keyword tint: information lines that mention `error`, `fail`, `HRESULT=8…` or `0x8…` get a light tint (can be switched off).
- Milestones: AppEnforce `+++` lines (enforcement start and finish) are bold and coloured.
- Source column: the native `file.cpp:line` attribute, or the `(Class at Method)` suffix that .NET-based logs such as SCClient add to every message, moved out of the message text.
- Δ prev column: time since the previous visible line, in time order. Gaps of 5 seconds or more are flagged in orange. Sort this column to list the longest stalls first.

**Detail pane**

- The full message of the selected line, with a header showing type, time and timezone, component, thread, source, log file and line number.
- XML on one line is indented automatically; tags and attribute values are coloured.
- Search hits are highlighted.
- Every `0x…` code, `HRESULT=…` value and non-zero `exitcode` / `exit code` / `error code` in the line is listed with its meaning, from Windows, WMI, MSI, WinHTTP, WinINet and a small table of ConfigMgr codes.

**Working with logs**

- Tabs: each log opens in its own tab, and each tab keeps its own filters, sort order, scroll position, selection and detail-pane position.
- Merging: several logs can share one tab as a single timeline sorted by time. Logs without a timezone (such as SCClient.log) use the timezone of the other logs in the tab.
- Filters: text (with `!` to exclude), highlight-only mode, level, component, thread, and hidden components.
- Tail: on by default. Reads only the newly written part of the log, keeps your scroll position, selection and detail pane, and follows new lines only while the list is scrolled to the end, including while the window is minimized.
- Log rollover: when ConfigMgr renames a full log and starts a new one, the lines you already had stay in the tab under the renamed file, and the new file is added.
- Copying: selected rows as tab-separated text, or messages only.
- Remote logs: type a computer name in **Remote SCCM Logs**, test the connection, and open logs straight from `\\<computer>\C$\Windows\CCM\Logs`.

**Appearance**

- Light and dark themes. Dark covers the whole window: list, detail pane, toolbar, tab strip, status bar, title bar and right-click menus.
- Per-monitor DPI awareness: stays sharp when moved between displays with different scaling.
- Settings, window size and position, pane height, column widths and column order are remembered.

## 3. Requirements

**To run**

- Windows 10 or Windows 11, 64-bit.
- Dark right-click menus need Windows 10 version 1903 or later; on older versions they stay light.
- Per-monitor scaling needs Windows 10 version 1703 or later; older versions fall back to a single scaling setting.

**To build**

- Visual Studio 2022 with the *Desktop development with C++* workload (platform toolset v143). Visual Studio 2019 works after changing the toolset to v142.
- The Windows 10 or 11 SDK (installed with that workload).

## 4. Building

The project contains these files:

| File | Purpose |
|---|---|
| `CMLogView.cpp` | All program code |
| `CMLogView.rc` | Resources: the application icon (ID 1) and version information |
| `CMLogView.ico` | Application icon, 32×32 and 16×16 |
| `CMLogView.vcxproj` | Visual Studio project (Debug and Release, x64) |
| `build.bat` | Command-line build |
| `readme.md`, `readme.docx`, `readme.pdf` | This document |

**Visual Studio**

1. Open `CMLogView.vcxproj`.
2. Choose **Release** and **x64**.
3. Build (Ctrl+Shift+B). The program is written to `x64\Release\CMLogView.exe`.

**Command line**

1. Open an *x64 Native Tools Command Prompt for VS 2022*.
2. Change to the project folder and run `build.bat`.

The batch file compiles the resources with `rc` and the program with `cl`:

```
rc /nologo CMLogView.rc
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DUNICODE /D_UNICODE CMLogView.cpp CMLogView.res /link /SUBSYSTEM:WINDOWS comctl32.lib comdlg32.lib shell32.lib uxtheme.lib ws2_32.lib user32.lib gdi32.lib
```

Release builds link the C runtime statically (`/MT`), so `CMLogView.exe` runs on its own on any Windows 10 or 11 machine. Copy the single file wherever you want it.

**Libraries used**

All are part of Windows: `comctl32` (list view, tabs, status bar), `comdlg32` (Open dialog), `shell32` (drag and drop, Explorer), `uxtheme` (themes), `ws2_32` (connection test), `user32`, `gdi32`. The rich-edit control comes from `Msftedit.dll`. `dwmapi.dll` (dark title bar) and the undocumented menu-theme functions in `uxtheme.dll` are loaded at run time, so the program still starts where they are missing.

## 5. Running CMLogView

```
CMLogView.exe
CMLogView.exe C:\Windows\CCM\Logs\AppEnforce.log
CMLogView.exe AppEnforce.log AppDiscovery.log CAS.log
```

Every log named on the command line opens in its own tab. Relative paths are turned into full paths at once, so they keep working if the current folder changes later.

You can also open logs with **File > Open** (Ctrl+O) or by dragging them onto the window. To open a `.log` file in CMLogView by double-clicking, use Explorer's **Open with > Choose another app** and pick `CMLogView.exe`.

## 6. User guide

### 6.1 The window

From top to bottom:

- **Toolbar, first row**: the Filter box and *Highlight only* check box, the Level and Component drop-downs, the *Clear filters* button and the *Tail* check box.
- **Toolbar, second row**: the *Remote SCCM Logs* box, the *Test connection* and *Open* buttons, and the result of the last test.
- **Tab strip**: one tab per open log or merged group. Hover over a tab to see its full path or paths.
- **Log list**: one row per log line.
- **Divider**: drag it to change the height of the detail pane.
- **Detail pane**: the full selected line, with error codes explained.
- **Status bar**: rows shown and total, error and warning counts, active filters, and Tail and time-zone state.

### 6.2 Opening logs and tabs

| To do this | Use |
|---|---|
| Open logs, one tab each | Ctrl+O, drag and drop, or the command line |
| Open several logs as one merged tab | Ctrl+M, or hold Ctrl while dropping |
| Add logs to the current tab | Ctrl+Shift+O, or hold Shift while dropping |
| Switch tabs | Ctrl+Tab / Ctrl+Shift+Tab, or Ctrl+PgDn / Ctrl+PgUp |
| Close a tab | Ctrl+W, Ctrl+F4, or middle-click the tab |
| Reload, copy path, close others, close all | Right-click a tab |

Opening a log that already has its own tab switches to that tab and reloads it. Files that cannot be opened (missing files, folders) are listed in one message and no tab is created for them.

When a tab first holds more than one log, it is sorted by time so the logs interleave. A sort you pick on a merged tab is kept when you add more logs.

### 6.3 Reading a line

Select a row to see it in the detail pane. The header shows:

- the type (Error, Warning, Info or Verbose), coloured
- the time and its timezone, for example `(UTC-05:00)`; for logs that carry no timezone the zone is marked as assumed
- component, thread (decimal and hex), source, log file name and line number

Below the header is the full message. One-line XML is broken into indented lines. If the line contains error codes, a **Codes found in this line** section lists each code and its meaning.

### 6.4 Filtering and finding

- **Filter box** (Ctrl+F): shows only rows whose message, component or source contains the text. Matching is not case-sensitive and starts 250 ms after you stop typing.
- **Exclude**: start the text with `!` to hide matching rows instead, for example `!HRESULT`.
- **Highlight only**: tick it to tint matching rows without hiding the others.
- **Level**: All levels, Hide verbose, Warnings + errors, or Errors only.
- **Component**: show one component.
- **Right-click a row** to show only its thread, show only its component, or hide its component.
- **Clear filters** (Ctrl+L) removes all of them.

Each tab keeps its own filters.

### 6.5 Navigating

- **F8 / Shift+F8**: next or previous warning or error.
- **F9**: next `+++` milestone (AppEnforce enforcement start and finish).
- **Click a column header** to sort. Click again to reverse. Click **Line** twice to return to file order.
- **Δ prev**: the first click sorts the longest gaps to the top.

### 6.6 Tail (live view)

Tail is on by default and is remembered in the settings. Turn it on or off with the *Tail* check box or Ctrl+T.

- Once a second, CMLogView checks whether the log has grown and reads only the new part.
- A line that ConfigMgr is still writing is picked up on the next check.
- If the list is scrolled to the end, it follows new lines. If you have scrolled up to read, it stays where you are.
- Your selected rows and the detail pane's scroll position are kept.
- While the window is minimized, following is remembered; when you restore the window the list shows the newest line again.
- A background tab whose log grows shows a dot (●) in its tab, and catches up when you switch to it.

### 6.7 Log rollover

When a ConfigMgr log reaches its maximum size, ConfigMgr renames it (for example `AppEnforce.log` becomes `AppEnforce-20261213-003000.log`) and starts a new `AppEnforce.log`. CMLogView recognises this because the renamed file keeps its Windows file ID. The lines already loaded stay in the tab, labelled with the renamed file, and the new log is added to the same tab, which switches to time order.

### 6.8 Copying

- **Ctrl+C**: selected rows as tab-separated text: time, type, component, thread, message and source.
- **Ctrl+Shift+C**: messages only.
- **Ctrl+A**: select all rows. With Tail on, new lines are added to the selection until you click a row or use the keyboard.
- Text selected in the detail pane or the filter box is copied as usual with Ctrl+C.

### 6.9 Time display

Times are shown as `YYYY-MM-DD HH:MM:SS.mmm` in the time zone the log was written in. **View > Show times in UTC** (Ctrl+U) converts them using each line's timezone offset. Sorting, merging and the Δ prev column always use UTC internally, so logs from different zones line up correctly.

### 6.10 Remote computers

The second toolbar row opens logs from another computer's ConfigMgr client over its `C$` admin share.

1. Type the computer name, fully qualified name or IP address in **Remote SCCM Logs**, for example `PC01` or `pc01.ynext.corp`. Leading `\\` and trailing `\` are removed automatically.
2. Click **Test connection**, or press Enter in the box.
3. When the test passes, the result shows **Connected** in green with the folder path, and **Open** becomes available.
4. Click **Open**. The Open dialog starts in `\\<computer>\C$\Windows\CCM\Logs`. Each log you pick opens in its own tab, labelled with the computer name, for example `AppEnforce.log - PC01`.

The test runs in the background, so the window keeps working while it waits. It checks three things, in order, and reports the first problem in red:

| Check | Failure message |
|---|---|
| The name resolves | Computer name not found |
| Port 445 (file sharing) answers within 3 seconds | No answer on port 445: the computer is offline, or a firewall blocks it |
| The folder can be read | Access denied (administrator rights are needed for `C$`), the `C$` share is not available, or `C:\Windows\CCM\Logs` was not found (the ConfigMgr client may not be installed) |

Changing the computer name clears the result and turns **Open** off again until the new name is tested. The last name is remembered in the settings file. The test uses your own Windows account, so it needs administrator rights on the remote computer.

Remote logs behave like local ones: Tail, rollover detection, filters and merging all work over the network.

### 6.11 Appearance

- **Dark theme** (Ctrl+D) covers the whole window. The menu bar itself stays light, because Windows has no setting for it.
- **Keyword tint** can be switched off under **View**.
- Column widths and order (drag the headers) are remembered.

## 7. Keyboard shortcuts

| Keys | Action |
|---|---|
| Ctrl+O | Open logs, each in its own tab |
| Ctrl+M | Open logs merged into one tab |
| Ctrl+Shift+O | Add logs to the current tab |
| F5 | Reload the current tab from disk |
| Ctrl+W, Ctrl+F4 | Close the current tab |
| Ctrl+Tab, Ctrl+PgDn | Next tab |
| Ctrl+Shift+Tab, Ctrl+PgUp | Previous tab |
| Ctrl+F | Go to the filter box |
| Ctrl+L | Clear all filters |
| F8 | Next warning or error |
| Shift+F8 | Previous warning or error |
| F9 | Next `+++` milestone |
| Ctrl+C | Copy selected rows |
| Ctrl+Shift+C | Copy messages only |
| Ctrl+A | Select all rows |
| Ctrl+T | Tail on / off |
| Ctrl+U | UTC / log-local times |
| Ctrl+D | Dark theme on / off |

## 8. Menus

| Menu | Items |
|---|---|
| File | Open (each log in its own tab), Open merged into one tab, Add log to current tab, Close tab, Close other tabs, Close all tabs, Reload, Exit |
| Edit | Copy rows, Copy message only, Select all, Filter / find, Next warning/error, Previous warning/error, Next +++ milestone, Clear all filters |
| View | Next tab, Previous tab, Tail, Show times in UTC, Tint keyword rows, Dark theme, Open settings folder |
| Help | Keyboard & tips, About CMLogView |
| Right-click a row | Copy rows, Copy message only, Show only thread *n*, Show only component, Hide component, Clear all filters |
| Right-click a tab | Reload, Copy full path, Close, Close other tabs, Close all tabs |

## 9. Settings file

Settings are stored in `%USERPROFILE%\CMLogView\CMLogView.json`. On first start the folder and a default file are created. **View > Open settings folder** opens the folder in Explorer.

| Key | Default | Meaning |
|---|---|---|
| `version` | `2` | File format. Version 2 stores sizes at 100% scaling |
| `darkTheme` | `false` | Dark theme |
| `tail` | `true` | Tail when the program starts |
| `utcTimes` | `false` | Show times in UTC |
| `tintKeywordRows` | `true` | Tint lines that mention errors |
| `remoteComputer` | `""` | Last name typed in *Remote SCCM Logs* |
| `windowX`, `windowY` | `-1` | Last window position. `-1` lets Windows choose |
| `windowWidth`, `windowHeight` | `1400`, `850` | Last normal (not maximized) window size, in pixels |
| `maximized` | `false` | Whether the window was maximized |
| `detailPaneHeight` | `0` | Detail pane height at 100% scaling. `0` uses the default |
| `columnWidths` | `[]` | Widths of Line through Source, at 100% scaling |
| `columnOrder` | `[]` | Display order of all nine columns |

**When settings are saved**

- Dark theme, Tail, UTC and keyword tint are saved as soon as they change.
- Window size and position, pane height, column widths and column order are saved when the program closes, and when Windows logs off or shuts down.

**Safety**

- The file is written to a temporary file first and then swapped in, so a crash cannot leave it half-written.
- Any value that is missing or cannot be read falls back to its default. Deleting the file resets everything.
- If the saved window position is no longer on any monitor, the saved size is kept and Windows chooses the position.
- Files written by version 1.2 (`"version": 1`) are read as plain pixels and converted when next saved.

## 10. Supported log formats

**CCM format** (most ConfigMgr client logs):

```
<![LOG[message]LOG]!><time="17:33:40.132+300" date="10-13-2026" component="AppEnforce" context="" type="1" thread="7156" file="appprovider.cpp:2094">
```

- `time` is local time with a fraction of up to 7 digits and a timezone bias in minutes (`+300` means UTC-5). Some logs, such as SCClient.log, have no bias.
- `type`: 0 verbose, 1 information, 2 warning, 3 error.
- Messages can span several lines.
- Only this format is read incrementally during Tail.

**Simple format** (older and some server logs):

```
message $$<Component><10-13-2026 17:33:40.132+300><thread=7156 (0x1BF4)>
```

The type is guessed from the text: `error` makes a line an error, `warn` a warning.

**Plain text**: any other file, one row per line, with the same error and warning guess.

**Encodings**: UTF-8 with or without a byte-order mark, UTF-16 LE with a byte-order mark, and the ANSI code page as a fallback.

## 11. Troubleshooting

| Symptom | Cause and fix |
|---|---|
| "These could not be opened" | The file does not exist, is a folder, or access is denied. Run as administrator for logs in protected folders. |
| A tab shows no rows | Check the status bar for active filters and press Ctrl+L. |
| Tail does not move to new lines | The list follows only while scrolled to the end. Press Ctrl+End, or scroll to the bottom. |
| Times look 4 or 5 hours off | Ctrl+U switches between UTC and the log's local time. |
| Old lines disappeared after F5 | F5 re-reads files from disk. A rolled-over file that was deleted can no longer be read. |
| Menus are light in dark theme | Dark menus need Windows 10 version 1903 or later; the menu bar always stays light. |
| Settings not kept | Check that `%USERPROFILE%\CMLogView` is writable. |
| Remote test says "Access denied" | Your account is not an administrator on that computer. Sign in with an account that is, or use `runas /netonly` to start CMLogView with one. |
| Remote test says "No answer on port 445" | The computer is off, asleep, off the network, or Windows Firewall blocks File and Printer Sharing. |
| Remote Tail is slow to update | Each refresh reads over the network; on a slow link, reading a very large log the first time takes longer. |

## 12. Architecture

### 12.1 Source layout

`CMLogView.cpp` is divided into sections, each starting with a `// ----` banner:

| Section | Contents |
|---|---|
| IDs | Control, menu-command and timer IDs; column indexes |
| data | `Entry` (one log line), `FileInfo` (one file), `Theme` (colours), the light and dark themes |
| globals | Window handles, fonts, the `Doc` structure (one per tab), shared state |
| helpers | Text helpers, `Fmt`, date conversion, time formatting |
| file reading / decoding | Byte-range reads, file IDs, UTF-8 / UTF-16 / ANSI decoding |
| parsing | CCM, simple and plain parsers; `LoadFile` |
| error-code lookup | `LookupCode`, `FindCodes` |
| view building | Filtering, sorting, gaps, status bar, component list |
| tabs | Loading, incremental append, rollover, reload, tab switching, opening files |
| detail pane | XML pretty-printing, RTF building, `ShowDetail` |
| list view | Columns, cell text, custom drawing, copy, jumps, clearing filters |
| theme / layout | Dark mode, layout, menus, accelerators, Tail timer, tab painting |
| settings | JSON reading and writing |
| window procedure | Child creation, DPI handling, `OnCreate`, `WndProc` |
| entry point | `wWinMain` |

### 12.2 Data model

- **`Entry`**: one parsed log line: message, component, source, a lower-cased search copy, the local time in microseconds since 1970, timezone bias, type, thread, file index, line number, and the milestone and keyword flags.
- **`FileInfo`**: one log file: path, last seen size and write time, encoding, format, how many bytes have been parsed, the next line number, and the Windows file ID used to detect rollovers.
- **`Doc`**: everything in one tab: its files and entries; the *view* (indexes of the entries that pass the filters, in display order); each row's gap; the filter settings; the sort; and the saved scroll position, selection and detail-pane position.
- **`D`**: a pointer to the active tab's `Doc`. All list, filter and detail code works on `D`. Background work, such as loading a hidden tab, temporarily points `D` at another `Doc`.

### 12.3 The list

The log list is a virtual (owner-data) list view. It never stores text. When Windows needs a cell it sends `LVN_GETDISPINFO`, and `GetCellText` formats that cell from `D->entries[D->view[row]]`. Colours, bold milestones and tints are applied per row and per column in `OnCustomDraw` (`NM_CUSTOMDRAW`). Selection is kept by Windows per row number, so code that changes the view clears the selection first and re-selects by log line (file index and line number).

### 12.4 Loading and parsing

`LoadDocData` reads every file of a tab with `LoadFile`:

1. `ReadBytes` reads the file with full sharing, so ConfigMgr can keep writing, and records its size, write time and file ID.
2. The encoding is chosen from the byte-order mark; UTF-8 that fails to decode switches the file to ANSI.
3. `DetectFormat` picks the parser.
4. `ParseCcm` finds each `<![LOG[ … ]LOG]!>` record and its attribute block. It stops at the first incomplete record and returns how far it got.
5. `FinishEntry` splits off a .NET source suffix, marks milestones, builds the lower-cased search copy and sets the keyword flag.
6. The bytes consumed and the next line number are stored for incremental reading.

### 12.5 Tail

`TailTick` runs once a second. For each tab, `DocFilesChanged` compares the file's size and write time with the last values seen.

- **Active tab**: `ReloadAll(true, true)` calls `AppendDocData`, which reads only from the stored byte offset, parses the new records, and appends them. If nothing new is complete, the screen is not touched.
- **Background tab**: marked *stale* and given a dot; it catches up the same way when shown.
- **Rollover**: if the file ID at the path has changed, `FindRolledOverFile` searches the folder for the old ID. The loaded lines are moved to a new `FileInfo` for the renamed file and the new file is read from the start.
- **Full reload**: used when a file shrank, is not in CCM format, or when you press F5.

`ReloadAll` records the selected lines, focused line, detail-pane scroll and whether the list was following the end, then re-applies them after the reload without scrolling the list.

### 12.6 Filtering, sorting and gaps

`ApplyFilter` rebuilds the view:

1. Every entry is tested by `PassesFilter` (level, component, hidden components, thread, text).
2. Gaps are calculated in time order. When the list is sorted by time the same sort is reused; when the file is already in time order a one-pass check avoids a second sort.
3. The view is sorted by the chosen column with a stable sort; ties fall back to file and line.
4. The list's row count is updated and the previous line is re-selected.

Text filtering waits 250 ms after the last keystroke (`TMR_FILTER`).

### 12.7 Detail pane

`ShowDetail` builds the text (header, message, codes section) and an attribute for every character (colour, highlight, bold). `BuildRtf` turns these into one RTF document in a single pass, which is loaded with one `EM_SETTEXTEX` call. Selection changes in the list wait 30 ms (`TMR_DETAIL`) before drawing, so holding an arrow key draws only once you stop.

### 12.8 Error codes

`FindCodes` collects 8-digit `0x` values, `HRESULT=` values, and non-zero decimal values after `exitcode:`, `exit code`, `exitcode =` and `error code`. `LookupCode` checks a built-in ConfigMgr and WMI table, then Windows system messages, then the message tables of `wmiutils.dll`, `winhttp.dll`, `wininet.dll`, `msi.dll`, `ntdll.dll` and `wuaueng.dll`, loaded as data files from System32 only.

### 12.9 Tabs

The tab control holds only labels. `SwitchToTab` saves the current tab's state (`SaveDocUi`), points `D` at the new tab and restores its filters, list position, selection and detail pane (`RestoreDocUi`). Any filter text still waiting to be applied is applied to the tab being left first.

### 12.10 Themes and DPI

- `ApplyTheme` sets list and detail colours, dark window themes for the edit box, drop-downs and button, classic drawing for check boxes and the status bar (so their colours can be set), the dark title bar, and dark menus.
- `WndProc` answers `WM_CTLCOLOR…` messages with theme colours, draws the status bar text in `WM_DRAWITEM`, and the tab strip is painted by `TabSubclassProc` in dark mode.
- The process is per-monitor DPI aware (v2). `WM_DPICHANGED` recreates the fonts, rescales the columns and detail pane, and resizes the window to Windows' suggested rectangle.

### 12.11 Remote computers

`StartRemoteTest` cleans the typed name (`CleanComputerName`), gives the test a new request number and starts `RemoteTestThread` on a worker thread. The thread:

1. resolves the name and tries a TCP connection to port 445 with a 3-second timeout (`ProbeSmbPort`), so an offline computer fails quickly instead of waiting for the SMB timeout;
2. reads the attributes of `\\<computer>\C$\Windows\CCM\Logs` and lists `*.log` in it;
3. turns the Windows error code into a plain-language message.

The result is posted back to the window as `WM_APP_REMOTE_DONE`. `OnRemoteTestDone` ignores results whose request number is no longer current (the name was changed meanwhile), stores the folder and enables **Open**. **Open** calls `DoOpenDialog` with that folder as its starting folder. The result label is coloured in `WM_CTLCOLORSTATIC`.

### 12.12 Settings

`LoadSettings` runs before the window is created; it creates the folder and default file if needed and reads values with a small flat JSON reader (`JsonGet`, `JsonBool`, `JsonInt`). `SaveSettings` captures the current state and `WriteSettingsFile` writes it through a temporary file.

## 13. Function reference

**Helpers**

| Function | Purpose |
|---|---|
| `S` | Scales a 96-DPI pixel value to the current DPI |
| `ToLower`, `Trim`, `FileNameOf` | Text helpers |
| `Fmt` | printf-style formatting into a string of any length |
| `GetText` | Full text of a control |
| `ParseDateTime` | Parses date, time and bias into microseconds |
| `DisplayTime`, `SortTime` | Time for display (local or UTC) and for sorting (UTC) |
| `FormatTime`, `FormatDelta`, `TypeName` | Display formatting |

**Reading and parsing**

| Function | Purpose |
|---|---|
| `ReadBytes` | Reads a byte range with full sharing; returns size, time and file ID |
| `Utf8IncompleteTail` | Length of an unfinished UTF-8 character at the end of a buffer |
| `DecodeBytes` | Decodes UTF-8, UTF-16 or ANSI; leaves out a cut-off character |
| `BytesOf` | Bytes used by the first *n* decoded characters |
| `ParseCcm`, `ParseSimple`, `ParsePlain` | Format parsers |
| `ParseAttrs`, `NormalizeNewlines`, `FinishEntry` | Record helpers |
| `DetectFormat`, `LoadFile` | Format detection and full read of one file |

**Tabs and loading**

| Function | Purpose |
|---|---|
| `LoadDocData` | Full read of every file in a tab |
| `AppendDocData` | Incremental read; handles rollovers |
| `FindRolledOverFile` | Finds a renamed log by its file ID |
| `ReloadAll` | Reloads the active tab and keeps the user's place |
| `UpdateFollowing` | Records whether the list is scrolled to the end |
| `SaveDocUi`, `RestoreDocUi`, `SwitchToTab` | Tab switching |
| `AddDocTab`, `CloseTab`, `CloseOtherTabs` | Tab management |
| `CheckPaths`, `OpenFiles`, `DoOpenDialog`, `FinishLoad` | Opening files |
| `TailTick`, `DocFilesChanged`, `SetTail` | Tail |

**View and list**

| Function | Purpose |
|---|---|
| `PassesFilter`, `IsHighlighted` | Filter tests |
| `LessBy` | Sort comparison for each column |
| `ApplyFilter` | Builds the view, gaps and sort |
| `RefilterAndShowDetail`, `ApplyFilterText`, `ClearFilters` | Filter changes |
| `RebuildComponentCombo`, `UpdateStatus`, `UpdateTitle`, `UpdateSortArrows` | UI updates |
| `GetCellText`, `OnCustomDraw` | List drawing |
| `SelectRow`, `JumpProblem`, `CopySelection` | Selection, navigation, copy |

**Detail pane and codes**

| Function | Purpose |
|---|---|
| `ShowDetail` | Builds and shows the detail pane |
| `BuildRtf` | Turns text and attributes into RTF |
| `PrettyXmlIfOneLine` | Indents one-line XML |
| `FindCodes`, `LookupCode`, `FormatMsgFrom` | Error codes |

**Window, theme and settings**

| Function | Purpose |
|---|---|
| `OnCreate`, `WndProc`, `wWinMain` | Window creation, messages, entry point |
| `Layout`, `SplitterRect` | Positions of all controls |
| `BuildMenu`, `BuildAccel` | Menus and shortcuts |
| `ApplyTheme`, `SetDarkMenus`, `WindowsBuildAtLeast`, `TabSubclassProc` | Themes |
| `WindowDpi`, `CreateAndApplyFonts` | DPI and fonts |
| `CleanComputerName`, `RemoteLogsPath` | Remote computer name and log folder path |
| `StartRemoteTest`, `RemoteTestThread`, `ProbeSmbPort` | Background connection test |
| `OnRemoteTestDone`, `SetRemoteState` | Test result, Open button, result label |
| `LoadSettings`, `SaveSettings`, `WriteSettingsFile`, `SettingsDir`, `SettingsPath` | Settings |
| `JsonGet`, `JsonBool`, `JsonInt` | JSON reading |

## 14. Extending CMLogView

**Add an error-code description**: add a line to the `table` array in `LookupCode`, for example `{ 0x87D00607, L"ConfigMgr: …" },`.

**Add a column**:

1. Add an index to the `COL_…` enum just before `COL_FILE`. The Log file column must stay the last column, because saved widths cover only the columns before it.
2. Add `AddColumn` in `OnCreate`, in the same position.
3. Return its text in `GetCellText` and add a comparison to `LessBy`.
4. A saved `columnOrder` no longer has the right length and is ignored once; it is saved again correctly on exit.

**Add a log format**: write a parser that appends `Entry` records to `D->entries` and calls `FinishEntry`, then recognise it in `DetectFormat` and call it from `LoadFile`. Formats other than CCM are fully re-read during Tail.

**Add a setting**: add a field to `Settings`, read it in `LoadSettings`, write it in `WriteSettingsFile`, and fill it in `SaveSettings`.

**Add a shortcut**: add an `ACCEL` entry in `BuildAccel`, a menu item in `BuildMenu`, and a `case` in the `WM_COMMAND` handler.

## 15. Known limitations

- The menu bar stays light in dark theme.
- The list shows up to about 260 characters of a message per cell; the detail pane always shows the full message.
- Simple-format and plain-text logs are fully re-read on each Tail refresh.
- Filters, open tabs and the last opened files are not saved between sessions.
- The detail pane's error-code meanings come from Windows' own message tables, so a small decimal exit code from a script may be shown with its Windows error meaning even when the script meant something else.
- Very large Shift+click selections (tens of thousands of rows) are re-applied row by row on each Tail refresh.
- Remote logs are reached only through the `C$` admin share, with your own Windows account; other credentials need `runas /netonly`.
- IPv6 addresses cannot be used in **Remote SCCM Logs**; use the computer name.

## 16. Version history

| Version | Date | Changes |
|---|---|---|
| 1.0 | Dec 11, 2026 | First release: CCM, simple and plain formats; colours; detail pane; filters; merging; Tail; dark theme |
| 1.1 | Dec 11, 2026 | Tabs, one log per tab; application icon; version information |
| 1.2 | Dec 11, 2026 | Settings file; Tail on by default; window size remembered; author and date in About |
| 1.3 | Dec 12, 2026 | Fixes: selection after filtering, tab-switch filters, copy line endings, Tail scroll jumps, per-tab position, relative paths, empty tabs, gap sorting, half-written lines, divider limits |
| 1.3.1 | Dec 13, 2026 | Tail keeps following while minimized; one selected row no longer becomes "select all" |
| 1.3.2 | Dec 13, 2026 | Adding a log keeps the tab's sort; tab switching keeps selection and detail position; fewer sorts per filter |
| 1.4 | Dec 13, 2026 | Incremental Tail; log rollover; one-pass detail pane with no tag limit; debounced detail drawing; full dark theme; per-monitor DPI; column order saved; no text length limits |
| 1.5 | Dec 13, 2026 | Remote SCCM Logs: computer name box, background connection test, Open button for `\\<computer>\C$\Windows\CCM\Logs`; computer name shown on remote tabs |
