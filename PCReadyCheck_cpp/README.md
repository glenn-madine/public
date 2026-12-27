# PC Ready Check 1.0.2

Checks whether PCs are ready for a manual software install. Read-only: it changes nothing on the PCs it checks.

## Build
Open `PCReadyCheck.vcxproj` in Visual Studio (C++17, x64), or run `build.bat` from an x64 Native Tools prompt.
The runtime is linked in, so the EXE needs no redistributable.

## Use
Run it under the admin account that has rights on the PCs. Paste names, optionally enter a software title, press F5.

    PCReadyCheck.exe PC1 PC2 /software "AutoCAD 2017"
    PCReadyCheck.exe /list pcs.txt /software "AutoCAD 2017" /report out.csv

`/report` runs without a window and writes `.csv` or plain text. Exit code: 0 all ready, 1 at least one isn't, 2 couldn't run.

## Status
| Status | Meaning |
|---|---|
| READY | Nothing found in the way |
| CHECK | Something to look at first, or something couldn't be read |
| NOT READY | Too little disk space, or DNS points to a different PC |
| NO ACCESS | Online, but this account or the network can't read it |
| OFFLINE | No reply to ping or on ports 445 and 135 |
| NOT IN DNS | The name has no DNS record |

## How it reads a PC
1. **WMI** (port 135 plus dynamic RPC ports): everything.
2. **Port 445**, if WMI fails: free space, services, uptime and recent users. Restart and software checks also need the Remote Registry service, which this program never starts. The uptime counter used here restarts every 49.7 days.

"Locked" is inferred from the sign-in screen running. Per-user software is only seen for users who are signed in.

## Settings
`%USERPROFILE%\PCReadyCheck\PCReadyCheck.json`. Edits are picked up when you return to the window.

- `minFreeGB` (20), `maxUptimeDays` (30), `watchMinutes` (5), `parallelChecks` (16)
- `remoteControlViewer`: path to `CmRcViewer.exe` if it isn't found automatically. Write `\\` for each `\`.
