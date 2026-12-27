# MECM Client Doctor 1.0.0

Examines the MECM (SCCM/ConfigMgr) client on a PC, explains what it finds, and offers fixes from gentlest to strongest.

- **Examining is read-only.**
- **Every fix asks first**, checks that it's still the same PC, and is written to `History.log`.
- Fixes are off while client setup, a repair, a task sequence or a Windows upgrade is running.

## Build
Open `MECMClientDoctor.vcxproj` in Visual Studio (C++17, x64), or run `build.bat` from an x64 Native Tools prompt.
The runtime is linked in, so the EXE needs no redistributable.

## Use
Run it under the admin account that has rights on the PCs. Type a PC name and press F5, or start it with `MECMClientDoctor.exe PC1`.

## Fixes
| Fix | What it does |
|---|---|
| Start the client service | Starts CcmExec, WMI and Remote Control if stopped. Re-enables CcmExec and WMI if disabled |
| End provisioning mode | Calls the client's own `SetClientProvisioningMode(false)` |
| Refresh policy | Triggers policy request and evaluation, heartbeat and deployment check |
| Restart the client service | Stops and starts CcmExec |
| Run the client health check | Runs `ccmeval.exe`, which may repair the client itself |
| Check the WMI repository | `winmgmt /verifyrepository`, changes nothing |
| Salvage the WMI repository | `winmgmt /salvagerepository`, only offered if the check finds damage |
| Repair the client | Runs `ccmrepair.exe` |
| Reinstall the client | Runs your `reinstallCommand`. Off until you set it |

It never resets the WMI repository (`/resetrepository`), because that can break other software.

## Settings
`%USERPROFILE%\MECMClientDoctor\MECMClientDoctor.json`. Edits are picked up when you return to the window. Write `\\` for each `\`.

- `reinstallCommand`: ask your MECM team for the right command. It runs on the PC. `{SITE}` becomes the PC's site code. Example:
  `C:\\Windows\\ccmsetup\\ccmsetup.exe /mp:mp01.corp.com /forceinstall SMSSITECODE={SITE}`
- `psexecPath`: used for repairs when WMI itself is broken. Found by itself if PsExec is next to this program or on the PATH.
- `logViewer`: for example your CMLogView.exe. Otherwise CMLogView or CMTrace next to this program, then CMTrace from the client, then Notepad.
- `logDays` (3), `minFreeGB` (5)

## Good to know
- Repairs are started through WMI or PsExec. Security software may block or report either one.
- Some errors in the client's logs are normal on a healthy PC. They don't affect the verdict.
- `History.log` is in the same folder as the settings: time, PC, account, fix, result.
