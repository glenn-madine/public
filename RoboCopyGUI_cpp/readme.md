# RoboCopyGUI

A Windows desktop front-end for **Robocopy**, written in plain Win32 C++ (no MFC, no .NET).
RoboCopyGUI builds the robocopy command for you, shows it before it runs, streams robocopy's
output live, and adds safety checks that stop the most common data-destroying mistakes.

| | |
|---|---|
| **Version** | 1.6.3 |
| **Author** | Glenn Madine |
| **Language** | C++17, Win32 API |
| **Platform** | Windows 10 version 1703 or later, Windows 11, Windows Server 2019 or later (x64) |
| **Settings** | `%USERPROFILE%\RoboCopyGUI\RoboCopyGUI.json` |

---

## Contents

1. [Features](#features)
2. [Requirements](#requirements)
3. [Package contents](#package-contents)
4. [Building](#building)
5. [Using RoboCopyGUI](#using-robocopygui)
6. [How the destination is worked out](#how-the-destination-is-worked-out)
7. [Options and defaults](#options-and-defaults)
8. [Safety checks](#safety-checks)
9. [Testing a remote PC](#testing-a-remote-pc)
10. [Robocopy exit codes](#robocopy-exit-codes)
11. [Settings and profiles](#settings-and-profiles)
12. [Keyboard shortcuts](#keyboard-shortcuts)
13. [Troubleshooting](#troubleshooting)
14. [Code overview (for developers)](#code-overview-for-developers)
15. [Known limitations](#known-limitations)
16. [Version history](#version-history)

---

## Features

- **Point-and-click robocopy.** 24 common switches grouped as Copy, File selection,
  Reliability / performance and Logging, each with a tooltip explaining what it does.
- **Live command preview.** The exact robocopy command is shown as you change options, and
  **Copy Command** puts it on the clipboard for use in scripts or SCCM packages.
- **Live output.** Robocopy's output streams into the window while it runs, with a per-file
  progress bar, elapsed time, and a plain-English summary of the exit code at the end.
- **Remote destination.** Type a PC name or IP address and the destination becomes
  `\\PC\C$\...` automatically. A **Test** button checks the PC is reachable and writable first.
- **Base destination.** Set a fixed parent folder once (for example `\Temp\SomeFolder`) and
  type only the last part of the destination each time.
- **Source history.** The 25 most recent source folders are kept in a drop-down.
- **Safety checks.** Refuses jobs that would copy a folder into itself, delete the source with
  /MIR, or run against relative paths; confirms anything that deletes files.
- **Themes.** System (follows Windows), Light or Dark.
- **Remembers everything.** Window position and size, theme, options and history are saved to a
  JSON file in your profile folder. Jobs can also be saved and loaded as profiles.
- **Modern Windows behaviour.** Sharp at any display scaling (per-monitor DPI aware), runs
  without a UAC prompt, works with drag-and-drop even when running as administrator.

---

## Requirements

**To run**

- Windows 10 version 1703 (Creators Update) or later, Windows 11, or Windows Server 2019 or later.
  The app uses DPI functions that don't exist on older versions, so it won't start on
  Windows 7, 8.1 or Server 2016.
- `robocopy.exe`, which is built into all of these Windows versions (`C:\Windows\System32`).
- Dark mode for scrollbars and tooltips needs Windows 10 version 1903 or later; on 1703–1809
  the Dark theme still works but those parts stay light.
- Administrator rights only for what robocopy itself needs them for: /B and /ZB (backup mode),
  and writing to admin shares such as `\\PC\C$` (admin rights on the *remote* PC).

**To build**

- Visual Studio 2019 or 2022 with the **Desktop development with C++** workload
  (any version with C++17 and a Windows 10 SDK works), **or**
- CMake 3.16 or later with the same compiler.

No third-party libraries are needed.

---

## Package contents

| File | Purpose |
|---|---|
| `RoboCopyGUI.cpp` | The entire application (about 3,000 lines). |
| `RoboCopyGUI_version.h` | Version number and product strings. Edit this to change the version; both the app and the exe's file properties pick it up. |
| `RoboCopyGUI.rc` | Resource script: icon, application manifest and version information. |
| `RoboCopyGUI.manifest` | Application manifest: modern controls, `asInvoker`, DPI awareness, supported Windows versions, long paths. |
| `RoboCopyGUI.ico` | Application icon. |
| `build.cmd` | One-step command-line build with the Visual Studio compiler. |
| `CMakeLists.txt` | CMake build. |

Keep all seven files in the same folder.

---

## Building

### Option 1: build.cmd (simplest)

1. Open **x64 Native Tools Command Prompt for VS** from the Start menu.
2. Change to the folder containing the files.
3. Run `build.cmd`.

This compiles the resources, then the program, and produces `RoboCopyGUI.exe`. The program is
statically linked to the C++ runtime (`/MT`), so the exe runs on any supported PC without
installing the Visual C++ Redistributable.

### Option 2: CMake

```bat
cmake -S . -B build -A x64
cmake --build build --config Release
```

The exe is written to `build\Release\RoboCopyGUI.exe`. Visual Studio can also open the folder
directly (**File → Open → Folder**) and build it from the CMake file.

### Option 3: a Visual Studio project

1. Create an **Empty Project** (C++) and add `RoboCopyGUI.cpp` and `RoboCopyGUI.rc`.
2. Project properties, **All Configurations**, **x64**:
   - **Linker → System → SubSystem:** Windows (`/SUBSYSTEM:WINDOWS`)
   - **Linker → Manifest File → Generate Manifest:** **No**
   - **C/C++ → Language → C++ Language Standard:** ISO C++17 or later
   - **Advanced → Character Set:** Use Unicode Character Set
3. Build.

> **Important:** the manifest is embedded from `RoboCopyGUI.rc`. If *Generate Manifest* is left on,
> the linker adds a second one and the build fails with
> `CVT1100: duplicate resource. type:MANIFEST, name:1`. `build.cmd` and `CMakeLists.txt` already
> handle this with `/MANIFEST:NO`.

The libraries the program needs (`comctl32`, `ws2_32`, `mpr` and others) are linked
automatically by `#pragma comment(lib, ...)` lines in the source.

### Changing the version

Edit the four numbers in `RoboCopyGUI_version.h`:

```c
#define APP_VER_MAJOR 1
#define APP_VER_MINOR 6
#define APP_VER_PATCH 3
#define APP_VER_BUILD 0
```

The About box and the exe's **Properties → Details** tab (File version, Product version) both
update on the next build. SCCM/Intune file-version detection rules read the same value.
The author, description and copyright strings are in the same file.

---

## Using RoboCopyGUI

The window is laid out top to bottom in the order you'll normally fill it in.

### Folders

| Field | What to enter |
|---|---|
| **Source** | The folder to copy from. The drop-down lists recently used sources; with the list open, **Shift+Del** removes the highlighted entry. |
| **Remote destination** | *Optional.* A PC name or IP address (for example `MYComputer` or `10.1.2.3`). The grey text beside it shows what it resolves to. **Test** checks the PC before you run (see [Testing a remote PC](#testing-a-remote-pc)). Not saved between sessions. |
| **Base destination** | *Optional.* A parent folder that Destination is placed under (for example `C:\Temp\` or, with a remote PC, `\Temp\SomeFolder`). Saved between sessions. |
| **Destination** | The folder to copy to. With a Base destination this can be just a folder name (`MyDocs`). **Open** opens the final destination folder in File Explorer. |

You can also **drag folders from File Explorer** onto the Source, Base destination or
Destination rows. Dropping a *file* on Source sets Source to its folder and Files to that file
name; dropping a log file on the Log file row sets the log path.

### File filters

| Field | Robocopy switch | Notes |
|---|---|---|
| **Files** | (file list) | Names or wildcards to copy, space-separated. Default `*.*`. |
| **Exclude files** | `/XF` | Names or wildcards to skip. Quote names that contain spaces: `*.tmp "Thumbs.db"` |
| **Exclude dirs** | `/XD` | Folder names or full paths to skip: `node_modules "$RECYCLE.BIN"` |

### Option groups

Tick the switches you want. Hover over any checkbox for an explanation. A few rules are applied
for you:

- **/MIR** turns off /S, /E and /PURGE (it includes them). Unticking /MIR puts back whatever
  they were before.
- **/S** and **/E** are mutually exclusive, as are **/MOV** and **/MOVE**, and **/Z**, **/ZB** and **/B**.

The **Reliability / performance** group also holds the number fields:

| Field | Switch | Allowed values |
|---|---|---|
| **/MT Threads** | `/MT:n` | 1–128 (tick the box to enable) |
| **/R Retries** | `/R:n` | 0–1,000,000 |
| **/W Wait (sec)** | `/W:n` | 0–86,400 |

`/R` and `/W` are always passed, because robocopy's own defaults are 1,000,000 retries with
30 seconds between them, which can make a single locked file stall a job for weeks.

### Log file and extra switches

- **Log file** writes robocopy's output to a file (`/LOG:`). Tick **Append** to add to an existing
  log (`/LOG+:`). Keep **/TEE** ticked to also see the output in the window.
- **Extra switches** are passed to robocopy exactly as typed, for anything not on the form
  (for example `/DCOPY:DAT /IPG:50 /MAXAGE:7 /XA:SH`).

### Running a job

| Button | Action |
|---|---|
| **Run (F5)** | Checks the job (see [Safety checks](#safety-checks)), then starts robocopy. |
| **Stop (Esc)** | Stops robocopy immediately. Esc asks for confirmation first. |
| **Copy Command** | Copies the full robocopy command to the clipboard. |
| **Load Profile... / Save Profile...** | Load or save all options as a `.json` profile. |
| **Clear Output** | Clears the output pane. |
| **Theme** | System, Light or Dark. |
| **About** (or F1) | Version, author, build details and robocopy version. |

While a job runs:

- Output appears live. The view follows new output only while you're at the bottom; scroll up to
  read and it stays put.
- The progress bar shows progress of the current file. (With /MT, robocopy doesn't report
  percentages, so the bar stays still.)
- The status bar shows the elapsed time. If robocopy is quiet for 10 seconds or more it says so,
  which is normal while robocopy retries a locked file or sets folder timestamps at the end.
- At the end, a summary line shows the exit code, what it means, and the total time.

---

## How the destination is worked out

The robocopy destination is built from three fields:

> **Remote destination** + **Base destination** + **Destination**

| Remote | Base destination | Destination | Robocopy destination |
|---|---|---|---|
| *(empty)* | *(empty)* | `D:\Backup` | `D:\Backup` |
| *(empty)* | `C:\Temp\` | `MyDocs` | `C:\Temp\MyDocs` |
| `MYComputer` | `\Temp\SomeFolder` | *(empty)* | `\\MYComputer\C$\Temp\SomeFolder` |
| `MYComputer` | `\Temp\SomeFolder` | `MyDocs` | `\\MYComputer\C$\Temp\SomeFolder\MyDocs` |
| `MYComputer` | *(empty)* | `MyDocs` | `\\MYComputer\C$\MyDocs` |
| `PC01` | `D:\Data` | `Sub` | `\\PC01\D$\Data\Sub` |
| `PC01` | *(anything)* | `\\nas\share\x` | `\\nas\share\x` |

Rules:

- A **remote PC** becomes its `C$` admin share. A drive letter in Base destination or Destination
  uses that drive's admin share instead (`D:\Data` → `\\PC\D$\Data`). Typing a share as well
  (`PC01\Share$`) uses that share.
- A **full network path** (`\\server\share\...`) in Destination is always used as-is.
- With no remote PC, a **full drive path** in Destination (`D:\Data`) ignores the Base destination.
- A single leading backslash (`\Sub\Dir`) is treated as relative to the base.
- Destination may be empty when a Base destination is set.

The final destination is always visible in the command preview, and beside the Remote
destination field when a remote PC is entered.

---

## Options and defaults

On first run (or with a fresh settings file) the command is:

```
robocopy "<source>" "<destination>" /E /XO /TEE /MT:3 /R:3 /W:5
```

| Group | Switch | Meaning | Default |
|---|---|---|---|
| Copy | `/S` | Copy subfolders, but not empty ones | |
| | `/E` | Copy subfolders, including empty ones | On |
| | `/MIR` | Mirror: /E plus /PURGE. **Deletes** extra destination files | |
| | `/PURGE` | **Delete** destination files no longer in the source | |
| | `/MOV` | Move files (**delete** from source after copying) | |
| | `/MOVE` | Move files and folders (**delete** from source) | |
| | `/COPY:` | What to copy: DAT (default), DATS, COPYALL, DA, D | DAT |
| File selection | `/XO` | Skip source files older than the destination copy | On |
| | `/XC` | Skip changed files (same time, different size) | |
| | `/XN` | Skip source files newer than the destination copy | |
| | `/XX` | Skip extra files (and protect them from /PURGE) | |
| | `/XL` | Skip "lonely" files: only update files that already exist | |
| | `/XJ` | Skip junction points | |
| | `/FFT` | Assume FAT file times (2-second precision); for NAS targets | |
| Reliability / performance | `/Z` | Restartable mode | |
| | `/ZB` | Restartable, falling back to backup mode | |
| | `/B` | Backup mode (needs administrator rights) | |
| | `/SL` | Copy symbolic links as links | |
| | `/MT:n` | Multi-threaded copy | On, 3 threads |
| | `/R:n` | Retries | 3 |
| | `/W:n` | Wait between retries (seconds) | 5 |
| Logging / output | `/L` | List only (dry run): copies and deletes nothing | |
| | `/V` | Verbose output | |
| | `/NP` | No progress percentages | |
| | `/NFL` | No file list | |
| | `/NDL` | No folder list | |
| | `/NJS` | No job summary | |
| | `/TEE` | Show output in the window as well as the log file | On |

---

## Safety checks

When you click **Run**, the job is checked in this order. A failed check explains the problem and
nothing runs.

1. **Source and destination are filled in.**
2. **Full paths only.** Source, final destination and log file must be full paths (`C:\...` or
   `\\server\share\...`). A relative path such as `MyDocs` would be created under whatever folder
   the program happened to start in, which can be `C:\Windows\System32`. Environment variables
   (`%USERPROFILE%`) are not expanded by robocopy and are rejected too.
3. **Numbers in range** for /MT, /R and /W. An empty /R or /W is rejected rather than falling back
   to robocopy's very long defaults.
4. **No overlapping folders:**

   | Situation | Example | Refused when |
   |---|---|---|
   | Same folder | `C:\Data` → `c:\data\` | Always |
   | Destination inside the source | `C:\Data` → `C:\Data\Backup` | /S, /E or /MIR is on (robocopy would copy the destination into itself repeatedly). Allowed if the destination is excluded with `/XD` by name or full path. |
   | Source inside the destination | `C:\Backup\Data` → `C:\Backup` | /MIR or /PURGE is on (the purge would delete the source folder). |

   Local folders are compared after Windows resolves them, so junctions, symbolic links, `subst`
   drives and short 8.3 names are recognised. Mapped network drives are translated to their
   `\\server\share` path.
5. **Not the root of a remote share.** A destination of just `\\PC\C$` is refused.
6. **Confirmation before deleting.** /MIR, /PURGE, /MOV and /MOVE ask before running (unless /L is
   ticked), naming the folder that will lose files.

Run is also unavailable while a remote **Test** is in progress.

---

## Testing a remote PC

Enter a PC name or IP address in **Remote destination** and click **Test**. The test runs in the
background and writes a report to the output pane:

```
--- Test remote destination: MYComputer ---
  Name lookup:  OK - 10.1.2.3 (12 ms)
  SMB (445):    OK - 10.1.2.3 accepted a connection (4 ms)
  Share:        OK - \\MYComputer\C$ (31 ms)
  Destination:  OK - \\MYComputer\C$\Temp\SomeFolder does not exist yet; robocopy will create it
  Write test:   OK - can create files in \\MYComputer\C$\Temp
  Result:       READY - the destination is reachable and writable
```

| Step | What it checks |
|---|---|
| Name lookup | The name resolves in DNS. |
| SMB (445) | The PC accepts a connection on TCP port 445 (Windows file sharing). This is more reliable than ping, which is often blocked. Waits up to 3 seconds. |
| Share | You can open the admin share (`\\PC\C$`). |
| Destination | Whether the destination folder already exists. |
| Write test | You can create files there: a hidden temporary file is created and deleted immediately. The destination folder itself is not created. |

Common failures and what they mean:

| Message | Likely cause |
|---|---|
| Name lookup failed | Misspelt name, or not in DNS. Try the IP address. |
| SMB (445): no response within 3 s | PC is off, or a firewall blocks File and Printer Sharing. |
| Share: Access is denied (error 5) | You need local admin rights on the remote PC. With a local (non-domain) account, Windows also blocks admin shares over the network. |
| Share: network name cannot be found (error 67) | Admin shares (`C$`) are disabled on that PC. |
| Share: logon failure (error 1326) | Your credentials were rejected. |
| Share: multiple connections... (error 1219) | You're already connected to that PC with other credentials; remove them with `net use \\PC /delete`. |

---

## Robocopy exit codes

Robocopy's exit code is a set of flags that can be combined. RoboCopyGUI spells them out in the
summary line.

| Code | Meaning | Result |
|---|---|---|
| 0 | Nothing copied: source and destination already in sync | OK |
| 1 | Files were copied | OK |
| 2 | Extra files or folders found in the destination | OK |
| 4 | Mismatched files or folders found | OK |
| 8 | Some files or folders could **not** be copied | **Failed** |
| 16 | Serious error: nothing copied (bad path, access denied, invalid switch) | **Failed** |

Values combine: for example 3 = files copied (1) + extras found (2). Anything **8 or above** is a failure.
A job stopped with **Stop** is reported as "Stopped by user".

---

## Settings and profiles

### Settings file

All settings are kept in:

```
%USERPROFILE%\RoboCopyGUI\RoboCopyGUI.json
```

The folder and a default file are created on first run. Example:

```json
{
  "version": 1,
  "theme": "Dark",
  "window": { "x": 440, "y": 110, "width": 1040, "height": 860, "maximized": false },
  "options": {
    "source": "C:\\Data",
    "baseDestination": "\\Temp\\SomeFolder",
    "destination": "MyDocs",
    "files": "*.*",
    "excludeFiles": "",
    "excludeDirs": "",
    "copyMode": 0,
    "mtEnabled": true,
    "mtThreads": "3",
    "retries": "3",
    "waitSeconds": "5",
    "logFile": "",
    "logAppend": false,
    "extraSwitches": "",
    "switches": { "S": false, "E": true, "MIR": false, "XO": true, "TEE": true }
  },
  "sourceHistory": [ "C:\\Data", "D:\\Projects" ]
}
```

(`switches` holds all 24 switches; a few are shown here.)

| Saved | Not saved |
|---|---|
| Window position, size and maximized state | **Remote destination** (starts empty every session) |
| Theme | Output pane contents |
| All options, paths and switches, including **Base destination** | |
| Source history (25 most recent) | |

**When it's saved:** when you close the window, when Windows shuts down or you log off, when you
click Run, when you change the theme, and when you leave the Base destination or Destination box.

**If something goes wrong with the file:**

- If it isn't valid JSON (for example after a bad hand edit), it's renamed to
  `RoboCopyGUI.json.bad` and the app starts with defaults.
- If it exists but can't be opened (locked by antivirus or another program), the app retries for
  about a second, then starts with defaults **and does not save** that session, so your real
  settings are never overwritten. The status bar says when this happens.
- Missing or wrongly typed entries fall back to their defaults, so an older or hand-edited file is safe.

To reset everything, close the app and delete the file.

### Profiles

**Save Profile...** writes the current options (not the window, theme or history) to a `.json`
file of your choice. **Load Profile...** applies one. A profile has the same `options` section as
the settings file, so `RoboCopyGUI.json` itself can also be loaded as a profile. Files without an
`options` section are rejected and nothing changes.

---

## Keyboard shortcuts

| Key | Action |
|---|---|
| **F5** | Run |
| **Esc** | Stop the running job (asks first). With a drop-down open, Esc just closes it. |
| **F1** | About |
| **Shift+Del** | With the Source drop-down open: remove the highlighted history entry |
| **Alt + underlined letter** | Press a button (Run, Stop, Copy Command, Load, Save, Clear Output, Test) |
| **Tab / Shift+Tab** | Move between fields |

---

## Troubleshooting

| Symptom | What to check |
|---|---|
| Job ends with exit code 16 and "Access is denied" | /B or /ZB needs the app to run as administrator. Writing to `\\PC\C$` needs admin rights on that PC. |
| Exit code 8 | Some files couldn't be copied, usually because they're in use or access is denied. Scroll the output for `ERROR` lines. |
| Status bar says "no output for N s" | Normal while robocopy retries a locked file (up to /R × /W seconds per file) or sets folder timestamps after a large /MIR. |
| Progress bar doesn't move | /MT is on (robocopy reports no percentages with /MT), or /NP is ticked. |
| Nothing appears in the output pane with a log file | Tick **/TEE**. |
| Build fails with `CVT1100: duplicate resource` | Visual Studio project: set **Generate Manifest** to **No** (see [Building](#building)). |
| Build fails with `C2062: type 'char' unexpected` | A variable named `small`, `near` or `far` was added; the Windows SDK defines these as macros. Rename it. |
| Settings not remembered | Check the status bar at startup for a message about the settings file, and that `%USERPROFILE%\RoboCopyGUI` is writable. |

---

## Code overview (for developers)

Everything is in `RoboCopyGUI.cpp`, organised into sections marked by `// -----` banner comments.
It uses only the Win32 API, the C++17 standard library and Windows system libraries.

### Source sections

| Section | Contents |
|---|---|
| Header and includes | Feature summary, build command, version macros from `RoboCopyGUI_version.h`, library pragmas. |
| Control IDs | `IDC_*` constants for every control. Checkbox IDs are `IDC_CHK_BASE + index`. |
| Checkbox switch table | `g_checks[]`: switch text, label, tooltip, group and default for all 24 switches. Adding a switch is one line here plus an entry in the `ChkIdx` enum. `g_copyModes[]` lists the /COPY choices. |
| Persisted settings table | `g_persist[]`: every non-checkbox field saved to JSON, with its key and default. |
| App state | The `App` struct (`g`) holding window handles, fonts, theme colours, run state and settings. |
| Small helpers | Text, checkbox and status-bar helpers; `QuotePath` (handles the trailing-backslash quoting trap). |
| Path handling | `IsFullPath`, `RemoteRoot`, `MapToRemote`, `EffectiveBase`, `EffectiveDest`, `CombineDest`, `RelativeTo`: the destination rules described above. |
| Command line construction | `BuildArgs` builds the robocopy arguments; `UpdatePreview` refreshes the preview and remote hint. |
| Minimal JSON | `JVal`, `JParser`, `JWrite`: a small self-contained JSON reader/writer (UTF-8 files, UTF-16 in memory). |
| Options ↔ JSON | `CollectOptions` / `ApplyOptions` move values between the controls and JSON. |
| Settings file | `InitSettings` (load or create on startup), `SaveAppSettings`, `LoadProfile`, `SaveProfile`, source history. |
| Theming | Light/Dark/System colours, `ApplyTheme`, per-control theme selection (`ThemeChildProc`), dark title bar. |
| Output handling | `AppendOutput`, `ProcessOutput`, `IsProgressSegment`: line splitting and progress parsing. |
| Process control | `ReaderProc` (pipe reader thread), `StartRobocopy` (validation and launch), `StopRobocopy`, `PollRun`, `FinishRun`. |
| Overlap check | `CanonicalPath`, `IsSameOrUnder`, `DestExcludedByXD`, `CheckOverlap`. |
| UI construction and layout | `CreateControls`, `CreateFonts`, `Layout` (DPI-scaled positions). |
| Commands | Open destination, Copy Command, About box, drag-drop, remote Test (`TestProc`), `OnCommand`. |
| Window procedure | `WndProc`: creation, sizing, DPI changes, colours, timers, completion and shutdown. |
| Entry point | `wWinMain`: error mode, settings, job object, window class, message loop with F1/F5/Esc handling. |

### How a job runs

```
UI thread                                 Reader thread             robocopy.exe
---------                                 -------------             ------------
StartRobocopy
  validate -> CheckOverlap -> confirm
  CreatePipe, CreateProcess (suspended) ----------------------------> (created)
  assign to kill-on-close Job object
  start ReaderProc -----------------------> ReadFile(pipe) <-------- writes output
  SetTimer(100 ms)                          decode OEM/UTF-8 text
                                            append to shared buffer
every 100 ms: PollRun                       (under a critical section)
  DrainOutput -> ProcessOutput -> AppendOutput
  process exited AND reader finished? ----> FinishRun (exit code, summary)
```

Design points:

- **Nothing is posted per chunk of output.** The reader thread appends to a shared buffer and the
  UI drains it on a 100 ms timer. An earlier version posted a message per chunk; on large jobs the
  queue hit Windows' 10,000-message limit and the end of the output and the completion notice were
  lost, leaving the app stuck on "Running".
- **Completion is detected from the handles**, not from a message: the timer checks that both the
  process and the reader thread have finished. If robocopy has exited but the pipe never closes,
  the read is cancelled after 3 seconds and the job is finished after 6.
- **Each job has a generation number.** Output from a reader thread left over from an earlier job
  is discarded.
- **Multi-byte characters** split across two reads are held back and joined with the next read
  (East Asian code pages and UTF-8).
- **The Job object** has kill-on-close set, so robocopy is ended if RoboCopyGUI exits or crashes.
- **Stop** uses `TerminateProcess`. The remote Test runs on its own thread and reports back with
  a single posted message.

### Theming

Colours come from the `App` struct and are applied through `WM_CTLCOLOR*` messages. In Dark mode,
buttons, edits, combo boxes, scrollbars and tooltips use the Windows `DarkMode_Explorer` /
`DarkMode_CFD` themes. Checkboxes and group boxes switch to classic drawing, because the themed
versions ignore custom text colours. The status bar is owner-drawn. Dark scrollbars use
undocumented `uxtheme.dll` exports (the same ones Explorer, Notepad++ and Windows Terminal use);
they're loaded by ordinal and every call is optional.

### Adding a new checkbox switch

1. Add an entry to the `ChkIdx` enum in the right group position.
2. Add a matching line to `g_checks[]` (switch, label, tooltip, group number, default).
3. If a group now has more than 7 rows, raise `rowsPerGroup` in `Layout`.

It's saved, loaded, previewed and passed to robocopy automatically.

### Windows SDK pitfalls

- `small`, `near`, `far` and `hyper` are macros in the Windows SDK headers; don't use them as
  variable names.
- `winsock2.h` must be included before `windows.h`.
- Keep the linker from generating its own manifest (`/MANIFEST:NO`).

---

## Known limitations

- **Network paths in the overlap check** are compared as text, so the same server written two ways
  (name and IP address, short and full domain name) isn't recognised as the same place.
  A disconnected mapped drive is also compared by its letter only.
- **Progress bar with /MT:** robocopy reports no percentages in multi-threaded mode, so the bar stays still.
- **Stop is abrupt.** It ends robocopy immediately, which can leave a partly written file. Use /Z for
  jobs where that matters.
- **Two copies of the app** share one settings file; whichever closes last wins.
- **The About box** is a standard Windows dialog and stays light in Dark mode.
- **Non-English text** in robocopy's output depends on the console code page; the copy itself is unaffected.

---

## Version history

| Version | Changes |
|---|---|
| 1.6.3 | Window fits the screen at high display scaling; no freeze when a mapped drive's server is offline; no "insert disk" pop-ups; drag-drop works when running as administrator; Files filter reset when the source folder changes; Load Profile rejects non-profile files; a locked settings file is never overwritten. |
| 1.6.2 | Overlap check: refuses same-folder jobs, a destination inside the source, and a source inside a /MIR or /PURGE destination. |
| 1.6.1 | Run blocked during a remote Test; Browse for Destination starts on the remote PC; UTF-8 output decoding fixed. |
| 1.6.0 | Version resource (Properties → Details), full application manifest, remote **Test** button. |
| 1.5.3 | Custom application icon. |
| 1.5.2 | Fixed jobs occasionally hanging at the end and losing the summary (output handling rewritten). Status bar shows elapsed time and quiet periods. |
| 1.5.1 | Esc asks before stopping and no longer interferes with drop-downs; full paths required; /MIR restores /S, /E and /PURGE; output pane keeps your scroll position; number validation; shutdown-safe settings. |
| 1.5.0 | **Remote destination** (PC name or IP → `\\PC\C$`). |
| 1.4.0 | **Base destination**. |
| 1.3.0 | Open destination button, Source history, About box. |
| Earlier | Initial release; then Light/Dark/System themes, JSON settings file, saved window size, and the current defaults (/E /XO /MT:3 /R:3 /W:5 /TEE). |

---

*RoboCopyGUI. Copyright © 2026 Glenn Madine.*
