# FolderSize

FolderSize shows a folder tree with the size of every folder and subfolder. It is a native Win32 C++ program for 64-bit Windows 10 (version 1607) or later, with no external libraries.

Version 1.2.2. Author: Glenn Madine.

![FolderSize showing a drive with two folders expanded](screenshot.png)

**Contents**

- [Using FolderSize](#using-foldersize)
- [Command line](#command-line)
- [How sizes are counted](#how-sizes-are-counted)
- [Building](#building)
- [How the code works](#how-the-code-works)
- [Changing the code](#changing-the-code)
- [Known limitations](#known-limitations)
- [Version history](#version-history)

## Using FolderSize

1. Type a folder path, or use **Browse** or **Drives**. You can also drop a folder on the window.
2. Select **Scan**, or press Enter in the path box. Sizes fill in while the scan runs, and the button becomes **Stop**.
3. Expand folders to see what takes up the space. Select a column heading to sort, and again to reverse the order.

### Columns

| Column | Meaning |
|---|---|
| Folder | The folder name, followed by a status in brackets if something needs attention |
| Size | Total length of all files in the folder and everything below it |
| % of parent | The folder's share of the folder above it |
| Size on disk | Space the files take up on the drive |
| Files, Folders | Number of files and subfolders at every level below |
| Newest file | Latest modified date of any file in the folder or below it |

The gray **[Files in this folder]** row covers files that sit directly in a folder that also has subfolders. You can hide these rows in **Options**.

### Status labels

| Label | Meaning |
|---|---|
| partial | Something below this folder was not scanned or could not be read, so the real size is larger |
| not scanned | The scan was stopped before it got here |
| access denied | You don't have permission to read this folder |
| not found | The folder was deleted or moved after its parent was scanned |
| could not be read, error N | Windows returned another error, with its number |
| link, not followed | A junction, symbolic link or mounted folder |

### Keyboard

| Key | Action |
|---|---|
| Right | Expand the folder, or move to its first row |
| Left | Collapse the folder, or move to its parent |
| Enter or double-click | Expand or collapse |
| `*` | Expand everything below |
| `+` and `-` on the number pad | Expand and collapse |
| F5 | Rescan only the selected folder |
| Ctrl+C | Copy the folder's path |
| Letters | Jump to a visible folder whose name starts with them |

### Right-click menu

Expand or collapse, expand all below, open in File Explorer, open a Command Prompt or PowerShell in the folder, copy the path, and rescan.

**Command Prompt here** is disabled for `\\server\share` folders, because `cmd.exe` can't use one as its current folder. PowerShell can.

### Options menu

| Item | What it does |
|---|---|
| Theme | Light or Dark |
| Units | Auto, KB, MB or GB (1 KB is 1,024 bytes) |
| Show "[Files in this folder]" rows | Shows or hides those rows |
| Collapse all | Closes every folder below the top one |
| Restart as administrator | Reopens the program elevated, which lets it read most protected folders |

**Restart as administrator** is disabled for mapped drives, because an elevated program normally can't see them.

### Settings

Settings are saved in `%USERPROFILE%\FolderSize\FolderSize.json`. The folder and file are created on first run.

| Key | Values | Default |
|---|---|---|
| `theme` | `Light`, `Dark` | The Windows app theme |
| `windowWidth`, `windowHeight` | Size at 100% scaling | 1100, 700 |
| `maximized` | `true`, `false` | `false` |
| `units` | `Auto`, `KB`, `MB`, `GB` | `Auto` |
| `showFilesRow` | `true`, `false` | `true` |
| `lastPath` | Folder shown at startup | `C:\` |

## Command line

Open the window and scan a folder:

```
FolderSize.exe "D:\Data"
```

Scan without a window and save the result:

```
FolderSize.exe "D:\Data" /export "C:\Reports\sizes.csv"
```

A file name ending in `.txt` gives an indented tree. Any other name gives CSV. An existing file is replaced.

| Exit code | Meaning |
|---|---|
| 0 | Done |
| 1 | The folder can't be scanned |
| 2 | The file can't be written |
| 3 | Wrong arguments: no folder, no file name, or a path with spaces that isn't in quotes |
| 4 | Done, but some folders could not be read |

With code 4 the file is still written, and its Status column shows which folders are affected. If SCCM runs the export, add 4 as a success code.

In a batch file, use `start /wait` so that the script waits for the result:

```
start /wait "" "C:\Tools\FolderSize.exe" "D:\Data" /export "C:\Reports\sizes.csv"
echo Exit code: %ERRORLEVEL%
```

### CSV columns

Path, Level (0 is the scanned folder), Size (bytes), Size on disk (bytes), % of parent, Files, Folders, Newest file, Status.

The file is UTF-8 and lists every folder, expanded or not. The numbers are empty for folders that were not scanned or could not be read. Links are listed with zeros.

## How sizes are counted

- **Size on disk** is the space Windows reports as allocated. It is usually smaller than Size for compressed or cloud-only files. If a server or file system doesn't report it, FolderSize estimates it by rounding each file up to 4 KB.
- **Links are not followed.** Junctions, symbolic links and mounted folders are listed but add nothing, so data isn't counted twice through them.
- **Hard links are counted once per name.** `C:\Windows` therefore looks larger than it is, mostly because of WinSxS.
- **Open files can lag.** Windows updates folder listings late for files that are still being written, such as live logs.
- **Alternate data streams** are not counted.

## Building

**Visual Studio:** open `FolderSize.vcxproj` and build **Release | x64**. You need the "Desktop development with C++" workload.

**Command line:** run `build.bat` from an "x64 Native Tools Command Prompt for VS".

Both link the C++ runtime into the program, so `FolderSize.exe` runs on its own.

| File | Purpose |
|---|---|
| `FolderSize.cpp` | All of the program code |
| `version.h` | Version number and author, shared by the code and the resources |
| `FolderSize.rc` | Icon, manifest and file properties |
| `FolderSize.manifest` | Modern controls, sharp display on every monitor, long path support |
| `FolderSize.ico` | Program icon |
| `FolderSize.vcxproj`, `build.bat` | The two ways to build |
| `readme.md`, `readme.pdf`, `screenshot.png` | This document |

## How the code works

`FolderSize.cpp` is divided into six numbered sections:

| Section | Contents | Main functions |
|---|---|---|
| 1. Helpers and settings | Number and date formatting, text conversion, JSON settings | `FormatSize`, `LoadSettings`, `SaveSettings` |
| 2. Folder tree | The tree in memory | `Node`, `Totals`, `NodePath`, `StatusText` |
| 3. Scanner | Reads folders on several threads | `StartScan`, `ScanWorker`, `ListFolder`, `StopScan` |
| 4. Row model | Turns the expanded part of the tree into a flat list | `AppendRows`, `NodeLess`, `RowText` |
| 5. Export | Writes CSV and text files | `ExportTree` |
| 6. User interface | Window, drawing, menus, keyboard and startup | `MainProc`, `Rebuild`, `DrawRow`, `wWinMain` |

### From scan to screen

```
Scan button
   |
ScanFromPathBox    checks the path and creates the root Node
   |
StartScan          queues the root and starts 4 to 16 threads
   |
ScanWorker         each thread, until the queue is empty:
   |                 1. take a folder from the queue
   |                 2. ListFolder reads it
   |                 3. add its subfolders to the tree and the queue
   |                 4. add its totals to every folder above it
   |
Rebuild            on the window's thread, every 300 ms or more:
   |                 sort, flatten into g_rows, repaint
   |
WM_SCANDONE        sent by the last thread; final Rebuild
```

### The tree

Each folder is a `Node`. It holds its name, its parent and its subfolders. Only the root stores a full path; `NodePath` builds the others when they are needed. Files are not stored one by one, only added up.

A node has two sets of `Totals`:

- `own` covers the files directly in the folder.
- `total` covers the folder and everything below it.

`total` also counts folders with errors and folders not yet scanned. If either count is above zero, `StatusText` reports the folder as partial.

### Scanning

`ListFolder` opens the folder and calls `GetFileInformationByHandleEx`, which returns names, sizes and allocated sizes in 64 KB batches. This avoids a separate call for each file. If the file system doesn't support it, the function falls back to `FindFirstFileExW`.

Paths are passed to Windows in the `\\?\` form (see `LongPath`), so folders deeper than 260 characters work.

`AddEntry` decides whether a folder is a link. It checks the reparse tag rather than only the reparse attribute, because OneDrive folders have the attribute too and must be scanned normally.

If a scan is stopped while a folder is being read, that folder's result is thrown away and it stays "not scanned". This keeps half-read folders out of the totals.

### Threads and locking

- `g_scan.lock` protects the tree, the queue and the totals. Threads hold it only to take a folder or to add results, never while reading from disk.
- `Rebuild` copies everything it needs into `g_rows` while holding the lock. Drawing uses only those copies and folder names, which never change once added.
- `g_scan.running` belongs to the window's thread. Code that deletes nodes or starts a scan must check that it is false.
- The last thread to finish posts `WM_SCANDONE`. No tree memory is freed before then.

### The list

The window uses a virtual list view, which asks for rows as it needs them. This is why very large trees stay usable: only the rows on screen are drawn. `DrawRow` paints the indentation, arrows, icons and bars.

Each node remembers when its subfolders were last sorted (`sortStamp`). `g_stamp` goes up when sizes or the sort order change, so expanding a folder doesn't sort the whole tree again.

### Rescanning one folder

`RescanNode` subtracts the folder's old totals from every folder above it, clears it, and scans it again. The newest file date can't be subtracted, so it is worked out again from the remaining folders.

### Startup and security

- `CommandLineArgs` splits the command line itself. The standard Windows rules treat the `\"` in `"D:\Data\"` as an escaped quote and would lose the arguments after it.
- When elevated, `EnableBackupPrivilege` lets the scan read folders that deny access even to administrators.
- `OpenPrompt` starts `cmd.exe` and PowerShell by full path, so a file with the same name in a scanned folder can't run instead.

## Changing the code

**Release a new version:** change both `APP_VERSION` and `APP_VERSION_RC` in `version.h`. The build date in the About box is set by the compiler.

**Change the colors:** edit `kLight` and `kDark` in section 6.

**Add a column:** make these changes, and the header, sorting and layout will pick it up.

1. Add an entry to `enum Col` and the matching line to `kCols`.
2. If it needs new data, add a field to `Totals`, include it in `Totals::Add`, and fill it in `AddEntry`.
3. Subtract the new field in `RescanNode`.
4. Return its text in `RowText` and its sort value in `CompareTotals`.
5. Add it to `ExportTree` if it belongs in the CSV.

**Add a right-click command:** add an ID to the `IDM_` list, a menu item in `RowMenu`, and a case in `RowCommand`.

**Add a setting:** add a field to `Settings`, then read it in `LoadSettings` and write it in `SaveSettings`.

## Known limitations

- An unreachable network path can freeze the window until Windows gives up. **Stop** may also take a while to respond.
- Dropping a folder on the window doesn't work when FolderSize runs as administrator, because Windows blocks it.
- **Drives** and **Browse** look available during a scan but do nothing until it ends.
- The Folder column goes back to its automatic width when the window is resized.
- **Expand all below** could crash on folders nested thousands of levels deep.
- If an export fails partway, for example because the disk is full, the incomplete file is left behind.
- The program is not signed, so SmartScreen or company policy may block it.

## Version history

| Version | Changes |
|---|---|
| 1.2.2 | Folders above an unreadable folder are marked partial, and unreadable folders no longer show 0 bytes. Added exit code 4. Restart as administrator is disabled for mapped drives, and Command Prompt here for network paths. |
| 1.2.1 | Stopped scans stay marked as partial. Double-clicking Scan no longer stops the scan. Fixed `/export` with a folder ending in a backslash. Added exit code 3. |
| 1.2.0 | Added PowerShell Prompt here. Both prompts start by full path. |
| 1.1.0 | Added the About link. |
| 1.0.0 | First version. |
