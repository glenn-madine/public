# PC Toolkit 1.6.0

One program in place of six: PC Ready Check, Stage and Verify, MECM Client Doctor, CMLogView, FolderSize and Package Inspector.
Each is a page in the same window, and so is a list of software media. Run it under the admin account that has rights on the PCs.

## Build
Open `PCToolkit.vcxproj` in Visual Studio (C++17, x64), or run `build.bat` from an x64 Native Tools prompt.
The runtime is linked in, so the EXE needs no redistributable.

## Pages
| Page | Keys | What it does |
|---|---|---|
| Ready check | Ctrl+1, F5 checks | Is this PC ready for a manual install? Read-only |
| Stage & verify | Ctrl+2, F5 copies | Copies installers to PCs, verifies, unzips, cleans up |
| Client doctor | Ctrl+3, F5 examines | Examines the MECM client. Every fix asks first and is recorded |
| Logs | Ctrl+4, F5 reloads | ConfigMgr log viewer with tabs, filters and tail |
| Folder sizes | Ctrl+5, F5 scans | Folder tree with sizes, CSV or text export. The strip at the bottom shows the size, used and free space of the drive |
| Software Media | Ctrl+6, Enter launches, Ctrl+N adds, F2 updates | The shares and web pages that hold installation media. Click a heading to sort |
| Package Inspector | Ctrl+7, Ctrl+O opens, F5 reads again, Ctrl+S saves | What is in an MSI or EXE, its silent commands and SCCM detection rules. Compares packages, applies transforms, and records what an install changes on this PC. It never runs or changes the package |

Ctrl+D switches light and dark. **Exit** asks first if files are still copying or a client fix is running. A dot on a tab means something is running there, and it carries on while you use another page.

## Working together
- Right-click a PC (or press **This PC** on Client doctor) to check it, stage files to it, examine its client, open its logs, see folder sizes on C$, or start Remote Control or Remote Desktop.
- Double-click a log error in Client doctor to open that log on the Logs page.
- Right-click a folder in Folder sizes to use it as the source on the Stage page.
- **File or folder to copy** drops down to show recent sources, newest first. One is added once it has actually been read, so typing mistakes stay out. With the list open, Delete takes the highlighted one off.
- The folder box on **Folder sizes** works the same way, and choosing one from its list scans it.
- Sending PCs to the Stage page only fills in the names. Copying starts when you press Stage.

## Command line
    PCToolkit.exe PC1 PC2 [/list pcs.txt] [/software "AutoCAD 2017"]
    PCToolkit.exe PC1 PC2 [/software "title"] /report out.csv|out.txt
    PCToolkit.exe /stage "\\server\share\AutoCAD_2017.ZIP" PC1 PC2
    PCToolkit.exe /doctor PC1
    PCToolkit.exe C:\Windows\CCM\Logs\AppEnforce.log
    PCToolkit.exe /media
    PCToolkit.exe setup.exe
    PCToolkit.exe app.msi [/transform fix.mst] [/compare other.msi] [/report out.txt]
    PCToolkit.exe /snapshot before.pisnap
    PCToolkit.exe /diff before.pisnap after.pisnap /report out.txt
    PCToolkit.exe C:\Data [/export out.csv|out.txt]

`/ready`, `/logs`, `/folders` and `/inspect` choose the page when the words alone aren't clear.
`/report`, `/export`, `/snapshot` and `/diff` run without a window.
- `/report` exit codes for PCs: 0 all ready, 1 at least one isn't, 2 couldn't run.
- `/report`, `/snapshot` and `/diff` exit codes for packages: 0 done, 1 a package or snapshot couldn't be read, 2 wrong arguments, 3 the output couldn't be written.
- `/export` exit codes: 0 done, 1 folder can't be scanned, 2 file can't be written, 3 wrong arguments, 4 some folders couldn't be read.

## Settings and records
Everything is in `%USERPROFILE%\PCToolkit`: `PCToolkit.json`, `SoftwareMedia.csv` (the Software Media list), `Staged.log` (what was put on which PC) and `History.log` (client fixes).

Press **Settings** to change them. Values are checked as you save and take effect at once. **Use defaults** resets only the section you're looking at, and nothing changes until you press Save.

You can still edit the JSON yourself with **Edit the file...** in that window. Edits are picked up when you return. Write `\\` for each `\`. If the file has a mistake, saving from the Settings window replaces it and keeps a copy as `PCToolkit-old.json`.

`SoftwareMedia.csv` has two columns, Description and Location, and can be edited in Excel. Save it as CSV and close it there, then go back to the page. Any further columns are dropped when the program next saves the list. To give someone the same list, copy the file to their `PCToolkit` folder.

The "before" snapshot of Package Inspector is kept in `Snapshots`. One taken with the separate program is used until you take a new one.

The first run brings over the settings of the six separate programs. `Staged.log` and `History.log` are copied the first time you open their page. The old files are never changed, and the records aren't kept in step afterward, so don't stage with both the old and the new program.

| Setting | Default | |
|---|---|---|
| `remoteControlViewer`, `psexecPath` | blank | Blank finds them automatically. PsExec needs its license accepted once on your account: run it once yourself |
| `ready.minFreeGB`, `ready.maxUptimeDays` | 20, 30 | When a PC counts as not ready, or worth a look |
| `ready.watchMinutes`, `ready.parallelChecks` | 5, 16 | |
| `stage.destFolder` | `C:\\TEMP` | On each PC |
| `stage.parallelPCs`, `stage.filesAtOnce` | 3, 8 | |
| `stage.limitMBps` | 0 | For everything together, 0 = no limit |
| `stage.recentCount` | 15 | Sources in the drop-down on the Stage page, 0 = none |
| `folders.recentCount` | 15 | Folders in the drop-down on the Folder sizes page, 0 = none |
| `stage.keepFreeGB` | 5 | Space that must stay free |
| `doctor.reinstallCommand` | blank | The reinstall fix is off until this is set. `{SITE}` becomes the site code |
| `doctor.minFreeGB`, `doctor.logDays` | 5, 3 | |

## Source
| File | |
|---|---|
| `common.h`, `common.cpp` | Text, files, settings, PC names, network check, WMI, remote registry, services |
| `ui.cpp` | Theme, fonts, buttons, lists, dialogs, the PC menu |
| `package.h`, `package.cpp` | Reading MSI and EXE packages, comparing them, snapshots of this PC |
| `cmlog.h`, `cmlog.cpp` | Reading ConfigMgr logs and explaining error codes |
| `settings.cpp` | The Settings window |
| `main.cpp` | Window, tabs, status line, command line, closing |
| `ready.cpp`, `stage.cpp`, `doctor.cpp`, `logs.cpp`, `folders.cpp`, `media.cpp`, `inspector.cpp` | One page each |

To add a page: write its `.cpp` with a `Page`, then add it to the list in `common.h` and to `Run` in `main.cpp`.
