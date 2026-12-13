// RoboCopyGUI.cpp - Win32 GUI front-end for Robocopy
//
// Single-file, no MFC/ATL, no .rc required.
// Build (x64 Native Tools Command Prompt for VS):
//   cl /nologo /std:c++17 /EHsc /O2 /W4 /DUNICODE /D_UNICODE RoboCopyGUI.cpp /link /SUBSYSTEM:WINDOWS
//
// Features
//   - Source / destination / file filters with folder pickers and drag-drop
//   - Checkbox switches grouped by Copy / Selection / Reliability / Logging, with tooltips
//   - /COPY mode, /MT threads (on by default), /R retries, /W wait, /XF, /XD, /LOG(+), extra switches
//   - Live command-line preview, Copy Command to clipboard
//   - Runs robocopy.exe with redirected output, streaming into the log pane
//   - Per-file progress bar parsed from robocopy's % output (not shown when /MT is used)
//   - Stop button (robocopy lives in a kill-on-close Job object)
//   - Exit-code decoding (bitmask 0..16)
//   - Themes: System / Light / Dark (dark title bar, controls, scrollbars, tooltips)
//   - Settings in %USERPROFILE%\RoboCopyGUI\RoboCopyGUI.json: window position/size,
//     maximized state, theme and all options. Folder + default file created on first run.
//   - Save/Load profiles (.json)
//   - Per-monitor DPI aware (V2), resizable layout
//   - Optional Remote Destination: PC name/IP -> \\PC\C$ (drive paths map to \\PC\X$)
//   - Optional Base Destination: target = Base + Destination (absolute Destination is used as-is)
//   - Source history (MRU drop-down, Shift+Del removes an entry), Open destination button
//   - About box (F1): author, version, build date, compiler, robocopy version
//   - Test button: checks a Remote destination PC (DNS, SMB port 445, admin share, write access)
//   - Version resource + application manifest (RoboCopyGUI.rc / .manifest / _version.h)
//   - F5 = Run, Esc = Stop (asks first), F1 = About
//
// Files: RoboCopyGUI.cpp, RoboCopyGUI_version.h, RoboCopyGUI.rc, RoboCopyGUI.manifest, RoboCopyGUI.ico

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "RoboCopyGUI_version.h"   // version numbers + product strings (shared with the .rc)
#define APP_WIDE2(x) L##x
#define APP_WIDE(x)  APP_WIDE2(x)
#define APP_NAME    APP_WIDE(APP_NAME_A)
#define APP_VERSION APP_WIDE(APP_VER_STRING)
#define APP_AUTHOR  APP_WIDE(APP_AUTHOR_A)
#define IDI_APPICON 101            // must match RoboCopyGUI.rc
#include <winsock2.h>              // before windows.h
#include <ws2tcpip.h>
#include <windows.h>
#include <winnetwk.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <string>
#include <vector>
#include <cwchar>
#include <cwctype>
#include <cmath>
#include <algorithm>
#include <memory>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "mpr.lib")           // WNetGetConnection (mapped drive -> \\server\share)
// The application manifest (Common Controls v6, asInvoker, DPI awareness, supported OS)
// is embedded from RoboCopyGUI.manifest via RoboCopyGUI.rc; link with /MANIFEST:NO.

// ---------------------------------------------------------------------------
// Control IDs
// ---------------------------------------------------------------------------
enum : int {
    IDC_LBL_SRC = 100, IDC_SRC, IDC_BROWSE_SRC,
    IDC_LBL_REMOTE, IDC_REMOTE, IDC_TEST_REMOTE, IDC_REMOTE_HINT,
    IDC_LBL_BASE, IDC_BASE, IDC_BROWSE_BASE,
    IDC_LBL_DST, IDC_DST, IDC_BROWSE_DST, IDC_OPEN_DST,
    IDC_LBL_FILES, IDC_FILES, IDC_LBL_XF, IDC_XF, IDC_LBL_XD, IDC_XD,
    IDC_GRP0, IDC_GRP1, IDC_GRP2, IDC_GRP3,
    IDC_LBL_COPY, IDC_COPY,
    IDC_MT_CHK, IDC_MT, IDC_LBL_R, IDC_R, IDC_LBL_W, IDC_W,
    IDC_LBL_LOG, IDC_LOG, IDC_BROWSE_LOG, IDC_LOGAPPEND,
    IDC_LBL_EXTRA, IDC_EXTRA,
    IDC_LBL_CMD, IDC_CMD,
    IDC_RUN, IDC_STOP, IDC_COPYCMD, IDC_LOADPROF, IDC_SAVEPROF, IDC_CLEAR,
    IDC_LBL_THEME, IDC_THEME, IDC_ABOUT,
    IDC_PROGRESS, IDC_OUTPUT, IDC_STATUS,
    IDC_CHK_BASE = 300
};

constexpr UINT WM_APP_DONE   = WM_APP + 2;   // wake-up hint from the reader thread (no payload)
constexpr UINT WM_APP_TEST   = WM_APP + 3;   // remote test finished: wParam = 1 if ready, lParam = std::wstring* report
constexpr UINT_PTR RUN_TIMER = 1;            // drains output + watches the process while running
constexpr UINT RUN_TIMER_MS  = 100;

// ---------------------------------------------------------------------------
// Checkbox switch table
// ---------------------------------------------------------------------------
enum ChkIdx {
    C_S, C_E, C_MIR, C_PURGE, C_MOV, C_MOVE,               // group 0: Copy
    C_XO, C_XC, C_XN, C_XX, C_XL, C_XJ, C_FFT,              // group 1: Selection
    C_Z, C_ZB, C_B, C_SL,                                   // group 2: Reliability
    C_L, C_V, C_NP, C_NFL, C_NDL, C_NJS, C_TEE,             // group 3: Logging
    C_COUNT
};

struct CheckOpt {
    const wchar_t* sw;
    const wchar_t* label;
    const wchar_t* tip;
    int  group;
    bool def;
};

static const CheckOpt g_checks[C_COUNT] = {
    { L"/S",     L"/S   Subdirs (non-empty)",     L"Copy subdirectories, but not empty ones.", 0, false },
    { L"/E",     L"/E   Subdirs (incl. empty)",   L"Copy subdirectories, including empty ones.", 0, true },
    { L"/MIR",   L"/MIR   Mirror tree",           L"Mirror a directory tree (equivalent to /E + /PURGE).\r\nWARNING: deletes destination files and folders that no longer exist in the source.", 0, false },
    { L"/PURGE", L"/PURGE   Delete dest extras",  L"Delete destination files/folders that no longer exist in the source.", 0, false },
    { L"/MOV",   L"/MOV   Move files",            L"Move files (delete from source after copying).", 0, false },
    { L"/MOVE",  L"/MOVE   Move files + dirs",    L"Move files AND directories (delete from source after copying).", 0, false },

    { L"/XO",    L"/XO   Exclude older",          L"Exclude source files that are older than the destination copy.", 1, true },
    { L"/XC",    L"/XC   Exclude changed",        L"Exclude changed files (same timestamp, different size).", 1, false },
    { L"/XN",    L"/XN   Exclude newer",          L"Exclude source files that are newer than the destination copy.", 1, false },
    { L"/XX",    L"/XX   Exclude extra",          L"Exclude extra files/dirs (present in destination but not source).\r\nSuppresses *EXTRA reporting and protects them from /PURGE.", 1, false },
    { L"/XL",    L"/XL   Exclude lonely",         L"Exclude lonely files/dirs (present in source but not destination),\r\ni.e. only update files that already exist.", 1, false },
    { L"/XJ",    L"/XJ   Exclude junctions",      L"Exclude junction points. Avoids loops in user profiles\r\n(e.g. 'Application Data' -> AppData\\Roaming).", 1, false },
    { L"/FFT",   L"/FFT   FAT times (2 s)",       L"Assume FAT file times (2-second granularity).\r\nUseful for NAS / Samba / Linux targets that keep re-copying.", 1, false },

    { L"/Z",     L"/Z   Restartable mode",        L"Copy in restartable mode: survives network drops, but slower.", 2, false },
    { L"/ZB",    L"/ZB   Restartable + backup",   L"Use restartable mode; if access is denied, fall back to backup mode.", 2, false },
    { L"/B",     L"/B   Backup mode",             L"Copy in backup mode (bypasses ACLs). Requires elevation /\r\nBackup Operators privilege.", 2, false },
    { L"/SL",    L"/SL   Copy symlinks as links", L"Copy symbolic links themselves rather than their targets.", 2, false },

    { L"/L",     L"/L   List only (dry run)",     L"List only: don't copy, timestamp or delete anything.\r\nIdeal for previewing a /MIR or /PURGE.", 3, false },
    { L"/V",     L"/V   Verbose",                 L"Verbose output, including skipped files.", 3, false },
    { L"/NP",    L"/NP   No progress %",          L"Don't show percentage copied (also disables the progress bar).", 3, false },
    { L"/NFL",   L"/NFL   No file list",          L"Don't log individual file names.", 3, false },
    { L"/NDL",   L"/NDL   No directory list",     L"Don't log individual directory names.", 3, false },
    { L"/NJS",   L"/NJS   No job summary",        L"Don't print the job summary at the end.", 3, false },
    { L"/TEE",   L"/TEE   Output + log file",     L"Write to the console (this window) as well as the log file.\r\nWithout it, a /LOG run shows nothing here.", 3, true },
};

struct CopyMode { const wchar_t* label; const wchar_t* sw; };
static const CopyMode g_copyModes[] = {
    { L"DAT (default)",          L"" },
    { L"DATS (+ security/ACLs)", L"/COPY:DATS" },
    { L"COPYALL (DATSOU)",       L"/COPYALL" },
    { L"DA (data + attributes)", L"/COPY:DA" },
    { L"D (data only)",          L"/COPY:D" },
};

// Persisted settings that aren't in g_checks (JSON "options" object)
struct PersistItem { int id; const wchar_t* key; int kind; const wchar_t* def; }; // kind 0=string 1=bool 2=number(combo)
static const PersistItem g_persist[] = {
    { IDC_SRC,       L"source",        0, L"" },
    { IDC_BASE,      L"baseDestination", 0, L"" },
    { IDC_DST,       L"destination",   0, L"" },
    { IDC_FILES,     L"files",         0, L"*.*" },
    { IDC_XF,        L"excludeFiles",  0, L"" },
    { IDC_XD,        L"excludeDirs",   0, L"" },
    { IDC_COPY,      L"copyMode",      2, L"0" },
    { IDC_MT_CHK,    L"mtEnabled",     1, L"1" },
    { IDC_MT,        L"mtThreads",     0, L"3" },
    { IDC_R,         L"retries",       0, L"3" },
    { IDC_W,         L"waitSeconds",   0, L"5" },
    { IDC_LOG,       L"logFile",       0, L"" },
    { IDC_LOGAPPEND, L"logAppend",     1, L"0" },
    { IDC_EXTRA,     L"extraSwitches", 0, L"" },
};

static const wchar_t* const g_themeNames[] = { L"System", L"Light", L"Dark" };
enum { THEME_SYSTEM = 0, THEME_LIGHT = 1, THEME_DARK = 2 };

// ---------------------------------------------------------------------------
// App state
// ---------------------------------------------------------------------------
struct App {
    HINSTANCE hInst = nullptr;
    HWND      hwnd = nullptr;
    HWND      hTip = nullptr;
    HFONT     font = nullptr;
    HFONT     mono = nullptr;
    HFONT     fontLink = nullptr;   // underlined, for the About link
    HICON     hIcon = nullptr;        // large app icon (class icon, About box)
    HICON     hIconSmDpi = nullptr;   // small icon re-rendered after a DPI change
    UINT      dpi = 96;

    // Theme
    bool      dark = false;
    HBRUSH    brBg = nullptr, brEdit = nullptr, brOut = nullptr;
    COLORREF  clrBg = 0, clrText = 0, clrGray = 0, clrEditBg = 0, clrOutBg = 0, clrOutText = 0;

    // Settings
    std::wstring cfgDir, cfgPath;
    int       theme = THEME_SYSTEM;
    RECT      normalRect = {};    // last restored (non-maximized) window rect, screen coords
    bool      maximized = false;
    std::wstring statusText = L"Ready";
    std::wstring startupNote;

    HANDLE    hJob = nullptr;
    HANDLE    hProcess = nullptr;
    HANDLE    hReader = nullptr;
    bool      running = false;
    bool      closing = false;
    bool      testing = false;        // remote Test running in the background
    bool      settingsUnreadable = false;  // RoboCopyGUI.json couldn't be opened: never overwrite it
    std::wstring filesFromDrop;       // Files value set by dropping a file on Source (reset when the folder changes)
    ULONGLONG lastOutputTick = 0;     // last time robocopy produced output
    ULONGLONG exitSeenTick = 0;       // when the process was first seen to have exited
    ULONGLONG lastStatusTick = 0;        // set once final settings are written; blocks later saves
    bool      preMirValid = false;    // /S, /E, /PURGE states remembered while /MIR is on
    bool      preMir[3] = { false, true, false };
    bool      stopRequested = false;
    ULONGLONG startTick = 0;

    std::wstring lineBuf;     // partial output line
    wchar_t      prevCh = 0;
} g;

struct ReaderCtx { HANDLE hRead; HWND hwnd; LONG gen; };

// Output hand-off between the reader thread and the UI thread. The reader appends to
// a buffer; the UI drains it on a timer. Nothing is ever posted per chunk, so a busy
// UI can't overflow the message queue (10,000-message limit) and lose output or the
// end-of-job notification.
static CRITICAL_SECTION g_outLock;
static std::wstring     g_outPending;   // guarded by g_outLock
static LONG             g_runGen = 0;   // guarded by g_outLock; stale readers are ignored

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
static int S(int v) { return MulDiv(v, (int)g.dpi, 96); }
static HWND Ctl(int id) { return GetDlgItem(g.hwnd, id); }
static int ChkId(int idx) { return IDC_CHK_BASE + idx; }

static std::wstring GetText(int id) {
    HWND h = Ctl(id);
    int n = GetWindowTextLengthW(h);
    std::wstring s(n, L'\0');
    if (n) GetWindowTextW(h, &s[0], n + 1);
    return s;
}
static void SetText(int id, const std::wstring& s) { SetWindowTextW(Ctl(id), s.c_str()); }

static std::wstring Trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}
static bool IsChecked(int id) { return Button_GetCheck(Ctl(id)) == BST_CHECKED; }
static void SetChecked(int id, bool on) { Button_SetCheck(Ctl(id), on ? BST_CHECKED : BST_UNCHECKED); }
static bool IsDigits(const std::wstring& s) {
    if (s.empty()) return false;
    for (wchar_t c : s) if (!iswdigit(c)) return false;
    return true;
}

static void SetStatus(const std::wstring& s) {
    g.statusText = s;   // drawn in WM_DRAWITEM so it follows the theme
    SendMessageW(Ctl(IDC_STATUS), SB_SETTEXTW, 0 | SBT_OWNERDRAW, 0);
    InvalidateRect(Ctl(IDC_STATUS), nullptr, TRUE);
}

// Quote a path for robocopy. A trailing backslash before the closing quote would
// escape it ("C:\" -> C:"), so strip trailing slashes, and for a drive root
// double the backslash ("C:\\" -> C:\).
static std::wstring QuotePath(std::wstring p) {
    p = Trim(p);
    if (p.size() >= 2 && p.front() == L'"' && p.back() == L'"') p = p.substr(1, p.size() - 2);
    while (p.size() > 1 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    if (p.size() == 2 && p[1] == L':') p += L"\\";      // drive root
    if (!p.empty() && p.back() == L'\\') p += L"\\";     // escape before closing quote
    return L"\"" + p + L"\"";
}

static std::wstring StripQuotes(std::wstring p) {
    p = Trim(p);
    if (p.size() >= 2 && p.front() == L'"' && p.back() == L'"') p = Trim(p.substr(1, p.size() - 2));
    return p;
}

// Drive paths ("C:\x") and UNC/device paths ("\\server\share", "\\?\...") are absolute.
// A single leading slash ("\Sub") is treated as relative to the base.
static bool IsAbsolutePath(const std::wstring& p) {
    if (p.size() >= 2 && p[1] == L':') return true;
    return p.size() >= 2 && (p[0] == L'\\' || p[0] == L'/') && (p[1] == L'\\' || p[1] == L'/');
}

// Base + Destination. Empty base -> Destination as typed. An absolute Destination
// ignores the base (joining "C:\Temp" + "D:\Data" would make an invalid path).
static std::wstring CombineDest(const std::wstring& baseRaw, const std::wstring& dstRaw) {
    std::wstring base = StripQuotes(baseRaw), dst = StripQuotes(dstRaw);
    if (base.empty() || IsAbsolutePath(dst)) return dst;
    while (base.size() > 1 && (base.back() == L'\\' || base.back() == L'/')) base.pop_back();
    if (base.size() == 2 && base[1] == L':') base += L'\\';            // "C:" -> "C:\"
    while (dst.size() >= 2 && dst[0] == L'.' && (dst[1] == L'\\' || dst[1] == L'/')) dst.erase(0, 2);
    while (!dst.empty() && (dst[0] == L'\\' || dst[0] == L'/')) dst.erase(0, 1);
    if (dst.empty()) return base;
    return base.back() == L'\\' ? base + dst : base + L"\\" + dst;
}

// ---------------------------------------------------------------------------
// Remote destination: "PCName" / "10.1.2.3" -> \\PCName\C$
// ---------------------------------------------------------------------------
static bool IsUncPath(const std::wstring& p) {
    return p.size() >= 2 && (p[0] == L'\\' || p[0] == L'/') && (p[1] == L'\\' || p[1] == L'/');
}
static bool IsDrivePath(const std::wstring& p) {
    return p.size() >= 2 && p[1] == L':' && iswalpha(p[0]);
}

// Fully qualified: "C:\...", "C:" (drive root) or UNC "\\server\share...".
// Relative ("MyDocs"), drive-relative ("C:foo") and rooted ("\foo") paths are not:
// robocopy would resolve them against its current directory.
static bool IsFullPath(const std::wstring& raw) {
    std::wstring p = StripQuotes(raw);
    if (IsUncPath(p)) return p.size() > 2;
    if (!IsDrivePath(p)) return false;
    return p.size() == 2 || p[2] == L'\\' || p[2] == L'/';
}

// Host part only ("MYComputer"), with any leading "\\" and trailing "\" removed.
// If the user typed a share too ("PC\D$" or "\\PC\D$"), hostOnly is false.
static std::wstring RemoteSpec(bool* hostOnly = nullptr) {
    std::wstring r = StripQuotes(GetText(IDC_REMOTE));
    while (!r.empty() && (r.front() == L'\\' || r.front() == L'/')) r.erase(0, 1);
    while (!r.empty() && (r.back() == L'\\' || r.back() == L'/')) r.pop_back();
    if (hostOnly) *hostOnly = r.find_first_of(L"\\/") == std::wstring::npos;
    return r;
}

// "\\PCName\C$" (or "\\PC\share" if a share was typed). Empty when not set.
static std::wstring RemoteRoot() {
    bool hostOnly = true;
    std::wstring r = RemoteSpec(&hostOnly);
    if (r.empty()) return L"";
    return hostOnly ? L"\\\\" + r + L"\\C$" : L"\\\\" + r;
}

// Put a local-style path on the remote machine:
//   "\Temp\X" or "Temp\X" -> \\PC\C$\Temp\X      "D:\Data" -> \\PC\D$\Data      UNC -> unchanged
static std::wstring MapToRemote(const std::wstring& raw) {
    std::wstring root = RemoteRoot();
    std::wstring p = StripQuotes(raw);
    if (root.empty() || IsUncPath(p)) return p;
    if (IsDrivePath(p)) {
        bool hostOnly = true;
        std::wstring host = RemoteSpec(&hostOnly);
        std::wstring rest = p.substr(2);
        if (hostOnly) root = L"\\\\" + host + L"\\" + std::wstring(1, (wchar_t)towupper(p[0])) + L"$";
        p = rest;
    }
    while (!p.empty() && (p[0] == L'\\' || p[0] == L'/')) p.erase(0, 1);
    return p.empty() ? root : root + L"\\" + p;
}

// Folder that Destination is relative to: Remote root + Base destination (either may be empty).
static std::wstring EffectiveBase() {
    std::wstring base = StripQuotes(GetText(IDC_BASE));
    if (RemoteRoot().empty()) return base;
    return MapToRemote(base);          // empty base -> just \\PC\C$
}

// Final robocopy target: Remote root + Base destination + Destination.
static std::wstring EffectiveDest() {
    std::wstring dst = StripQuotes(GetText(IDC_DST));
    if (RemoteRoot().empty()) return CombineDest(GetText(IDC_BASE), dst);
    if (IsUncPath(dst)) return dst;                 // explicit UNC always wins
    if (IsDrivePath(dst)) return MapToRemote(dst);  // D:\Data -> \\PC\D$\Data
    return CombineDest(EffectiveBase(), dst);
}

static bool BaseInUse() {
    return !EffectiveBase().empty() && !IsAbsolutePath(StripQuotes(GetText(IDC_DST)));
}

// If 'full' lies under 'prefix', return the relative remainder (for Browse/drop).
static bool RelativeTo(const std::wstring& prefixRaw, const std::wstring& full, std::wstring& rel) {
    std::wstring base = StripQuotes(prefixRaw);
    while (base.size() > 1 && (base.back() == L'\\' || base.back() == L'/')) base.pop_back();
    if (base.empty() || full.size() <= base.size() + 1) return false;
    if (_wcsnicmp(full.c_str(), base.c_str(), base.size()) != 0) return false;
    if (full[base.size()] != L'\\' && base.back() != L'\\') return false;
    rel = full.substr(base.size());
    while (!rel.empty() && rel[0] == L'\\') rel.erase(0, 1);
    return !rel.empty();
}
static bool RelativeToBase(const std::wstring& full, std::wstring& rel) {
    return RelativeTo(EffectiveBase(), full, rel);
}

// ---------------------------------------------------------------------------
// Command line construction
// ---------------------------------------------------------------------------
static std::wstring BuildArgs() {
    std::wstring a = QuotePath(GetText(IDC_SRC)) + L" " + QuotePath(EffectiveDest());

    std::wstring files = Trim(GetText(IDC_FILES));
    if (!files.empty() && files != L"*.*") a += L" " + files;

    for (int i = 0; i < C_COUNT; ++i)
        if (IsChecked(ChkId(i)))   // S/E/PURGE are auto-unchecked when /MIR is on
            a += std::wstring(L" ") + g_checks[i].sw;

    int cm = ComboBox_GetCurSel(Ctl(IDC_COPY));
    if (cm > 0 && cm < (int)(sizeof(g_copyModes) / sizeof(g_copyModes[0])))
        a += std::wstring(L" ") + g_copyModes[cm].sw;

    if (IsChecked(IDC_MT_CHK)) {
        std::wstring mt = Trim(GetText(IDC_MT));
        a += L" /MT" + (IsDigits(mt) ? L":" + mt : std::wstring());
    }
    std::wstring r = Trim(GetText(IDC_R)), w = Trim(GetText(IDC_W));
    if (IsDigits(r)) a += L" /R:" + r;
    if (IsDigits(w)) a += L" /W:" + w;

    std::wstring xf = Trim(GetText(IDC_XF)), xd = Trim(GetText(IDC_XD));
    if (!xf.empty()) a += L" /XF " + xf;
    if (!xd.empty()) a += L" /XD " + xd;

    std::wstring log = Trim(GetText(IDC_LOG));
    if (!log.empty())
        a += (IsChecked(IDC_LOGAPPEND) ? L" /LOG+:" : L" /LOG:") + QuotePath(log);

    std::wstring extra = Trim(GetText(IDC_EXTRA));
    if (!extra.empty()) a += L" " + extra;
    return a;
}

static void UpdatePreview() {
    SetText(IDC_CMD, L"robocopy " + BuildArgs());
    std::wstring root = RemoteRoot();
    SetText(IDC_REMOTE_HINT, root.empty() ? std::wstring() : L"\u2192  " + root + L"     (destination: " + EffectiveDest() + L")");
}

static void UpdateEnableStates() {
    bool mir = IsChecked(ChkId(C_MIR));
    for (int i : { C_S, C_E, C_PURGE }) {
        if (mir) SetChecked(ChkId(i), false);
        EnableWindow(Ctl(ChkId(i)), !mir && !g.running);
    }
    EnableWindow(Ctl(IDC_MT), IsChecked(IDC_MT_CHK) && !g.running);
    EnableWindow(Ctl(IDC_LOGAPPEND), !Trim(GetText(IDC_LOG)).empty() && !g.running);
}

// The Source folder changed (drop, Browse, history pick or typing). If Files still holds
// the single file name that a file drop put there, it belonged to the old folder:
// reset it so the new folder isn't silently filtered to that one name.
static void OnSourceFolderChanged() {
    if (g.filesFromDrop.empty()) return;
    if (Trim(GetText(IDC_FILES)) == g.filesFromDrop) SetText(IDC_FILES, L"*.*");
    g.filesFromDrop.clear();
}

// ---------------------------------------------------------------------------
// Minimal JSON (UTF-8 file <-> UTF-16 in memory)
// ---------------------------------------------------------------------------
struct JVal {
    enum Type { Null, Bool, Num, Str, Arr, Obj } t = Null;
    bool b = false;
    double n = 0;
    std::wstring s;
    std::vector<std::wstring> keys;   // Obj only
    std::vector<JVal> items;          // Arr elements, or Obj values (parallel to keys)

    static JVal MakeBool(bool v) { JVal j; j.t = Bool; j.b = v; return j; }
    static JVal MakeNum(double v) { JVal j; j.t = Num; j.n = v; return j; }
    static JVal MakeStr(const std::wstring& v) { JVal j; j.t = Str; j.s = v; return j; }
    static JVal MakeObj() { JVal j; j.t = Obj; return j; }

    const JVal* Get(const std::wstring& k) const {
        if (t != Obj) return nullptr;
        for (size_t i = 0; i < keys.size(); ++i) if (keys[i] == k) return &items[i];
        return nullptr;
    }
    void Set(const std::wstring& k, JVal v) {
        t = Obj;
        for (size_t i = 0; i < keys.size(); ++i) if (keys[i] == k) { items[i] = std::move(v); return; }
        keys.push_back(k);
        items.push_back(std::move(v));
    }
};

static bool JBool(const JVal* o, const wchar_t* k, bool def) {
    const JVal* v = o ? o->Get(k) : nullptr;
    return (v && v->t == JVal::Bool) ? v->b : def;
}
static double JNum(const JVal* o, const wchar_t* k, double def) {
    const JVal* v = o ? o->Get(k) : nullptr;
    return (v && v->t == JVal::Num) ? v->n : def;
}
static std::wstring JStr(const JVal* o, const wchar_t* k, const std::wstring& def) {
    const JVal* v = o ? o->Get(k) : nullptr;
    return (v && v->t == JVal::Str) ? v->s : def;
}

class JParser {
public:
    explicit JParser(const std::wstring& src) : s(src) {}
    bool Parse(JVal& out) {
        Ws();
        if (!Value(out, 0)) return false;
        Ws();
        return i == s.size();
    }
private:
    const std::wstring& s;
    size_t i = 0;

    void Ws() { while (i < s.size() && (s[i] == L' ' || s[i] == L'\t' || s[i] == L'\r' || s[i] == L'\n')) ++i; }
    bool Lit(const wchar_t* w) {
        size_t n = wcslen(w);
        if (s.compare(i, n, w) == 0) { i += n; return true; }
        return false;
    }
    bool Value(JVal& v, int depth) {
        if (depth > 64 || i >= s.size()) return false;
        wchar_t c = s[i];
        if (c == L'{') return Object(v, depth);
        if (c == L'[') return Array(v, depth);
        if (c == L'"') { v.t = JVal::Str; return String(v.s); }
        if (Lit(L"true"))  { v.t = JVal::Bool; v.b = true;  return true; }
        if (Lit(L"false")) { v.t = JVal::Bool; v.b = false; return true; }
        if (Lit(L"null"))  { v.t = JVal::Null; return true; }
        return Number(v);
    }
    bool Number(JVal& v) {
        if (i >= s.size() || !(s[i] == L'-' || iswdigit(s[i]))) return false;
        const wchar_t* start = s.c_str() + i;
        wchar_t* end = nullptr;
        double d = wcstod(start, &end);
        if (end == start) return false;
        i += (size_t)(end - start);
        v.t = JVal::Num;
        v.n = d;
        return true;
    }
    bool Hex4(unsigned& u) {
        if (i + 4 > s.size()) return false;
        u = 0;
        for (int k = 0; k < 4; ++k) {
            wchar_t h = s[i++];
            u <<= 4;
            if (h >= L'0' && h <= L'9') u |= (unsigned)(h - L'0');
            else if (h >= L'a' && h <= L'f') u |= (unsigned)(h - L'a' + 10);
            else if (h >= L'A' && h <= L'F') u |= (unsigned)(h - L'A' + 10);
            else return false;
        }
        return true;
    }
    bool String(std::wstring& out) {
        ++i;    // opening quote
        out.clear();
        while (i < s.size()) {
            wchar_t c = s[i++];
            if (c == L'"') return true;
            if (c != L'\\') { out += c; continue; }
            if (i >= s.size()) return false;
            wchar_t e = s[i++];
            switch (e) {
            case L'"':  out += L'"';  break;
            case L'\\': out += L'\\'; break;
            case L'/':  out += L'/';  break;
            case L'b':  out += L'\b'; break;
            case L'f':  out += L'\f'; break;
            case L'n':  out += L'\n'; break;
            case L'r':  out += L'\r'; break;
            case L't':  out += L'\t'; break;
            case L'u': { unsigned u; if (!Hex4(u)) return false; out += (wchar_t)u; break; } // UTF-16 units pass through
            default: return false;
            }
        }
        return false;
    }
    bool Object(JVal& v, int depth) {
        ++i;
        v.t = JVal::Obj;
        Ws();
        if (i < s.size() && s[i] == L'}') { ++i; return true; }
        for (;;) {
            Ws();
            if (i >= s.size() || s[i] != L'"') return false;
            std::wstring key;
            if (!String(key)) return false;
            Ws();
            if (i >= s.size() || s[i] != L':') return false;
            ++i;
            Ws();
            JVal child;
            if (!Value(child, depth + 1)) return false;
            v.keys.push_back(std::move(key));
            v.items.push_back(std::move(child));
            Ws();
            if (i < s.size() && s[i] == L',') { ++i; continue; }
            if (i < s.size() && s[i] == L'}') { ++i; return true; }
            return false;
        }
    }
    bool Array(JVal& v, int depth) {
        ++i;
        v.t = JVal::Arr;
        Ws();
        if (i < s.size() && s[i] == L']') { ++i; return true; }
        for (;;) {
            Ws();
            JVal child;
            if (!Value(child, depth + 1)) return false;
            v.items.push_back(std::move(child));
            Ws();
            if (i < s.size() && s[i] == L',') { ++i; continue; }
            if (i < s.size() && s[i] == L']') { ++i; return true; }
            return false;
        }
    }
};

static void JEscape(std::wstring& o, const std::wstring& str) {
    o += L'"';
    for (wchar_t c : str) {
        switch (c) {
        case L'"':  o += L"\\\""; break;
        case L'\\': o += L"\\\\"; break;
        case L'\n': o += L"\\n";  break;
        case L'\r': o += L"\\r";  break;
        case L'\t': o += L"\\t";  break;
        default:
            if (c < 0x20) { wchar_t b[8]; swprintf_s(b, L"\\u%04x", (unsigned)c); o += b; }
            else o += c;
        }
    }
    o += L'"';
}

static void JWrite(std::wstring& o, const JVal& v, int ind) {
    std::wstring pad(ind + 2, L' '), padEnd(ind, L' ');
    switch (v.t) {
    case JVal::Null: o += L"null"; break;
    case JVal::Bool: o += v.b ? L"true" : L"false"; break;
    case JVal::Num: {
        wchar_t b[64];
        if (std::isfinite(v.n) && v.n == std::floor(v.n) && std::fabs(v.n) < 1e15)
            swprintf_s(b, L"%lld", (long long)v.n);
        else
            swprintf_s(b, L"%.17g", std::isfinite(v.n) ? v.n : 0.0);
        o += b;
        break;
    }
    case JVal::Str: JEscape(o, v.s); break;
    case JVal::Arr:
        if (v.items.empty()) { o += L"[]"; break; }
        o += L"[\n";
        for (size_t k = 0; k < v.items.size(); ++k) {
            o += pad;
            JWrite(o, v.items[k], ind + 2);
            o += (k + 1 < v.items.size()) ? L",\n" : L"\n";
        }
        o += padEnd + L"]";
        break;
    case JVal::Obj:
        if (v.keys.empty()) { o += L"{}"; break; }
        o += L"{\n";
        for (size_t k = 0; k < v.keys.size(); ++k) {
            o += pad;
            JEscape(o, v.keys[k]);
            o += L": ";
            JWrite(o, v.items[k], ind + 2);
            o += (k + 1 < v.keys.size()) ? L",\n" : L"\n";
        }
        o += padEnd + L"}";
        break;
    }
}

static bool ReadUtf8File(const std::wstring& path, std::wstring& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz = {};
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart < 16 * 1024 * 1024;
    std::string buf;
    if (ok) {
        buf.resize((size_t)sz.QuadPart);
        DWORD rd = 0;
        ok = buf.empty() || (ReadFile(h, &buf[0], (DWORD)buf.size(), &rd, nullptr) && rd == buf.size());
    }
    CloseHandle(h);
    if (!ok) return false;
    size_t off = (buf.size() >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB &&
                  (unsigned char)buf[2] == 0xBF) ? 3 : 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, buf.data() + off, (int)(buf.size() - off), nullptr, 0);
    out.assign(n, L'\0');
    if (n) MultiByteToWideChar(CP_UTF8, 0, buf.data() + off, (int)(buf.size() - off), &out[0], n);
    return true;
}

// Write via temp file + rename so a crash never leaves a half-written settings file.
static bool WriteUtf8File(const std::wstring& path, const std::wstring& text) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string buf(n, '\0');
    if (n) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &buf[0], n, nullptr, nullptr);
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = buf.empty() || (WriteFile(h, buf.data(), (DWORD)buf.size(), &wr, nullptr) && wr == buf.size());
    CloseHandle(h);
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

enum class JsonLoad { Ok, Unreadable, Invalid };

// Unreadable = the file couldn't be opened/read (missing, locked, no access).
// Invalid    = it was read but isn't a JSON object.
static JsonLoad LoadJsonFileEx(const std::wstring& path, JVal& root) {
    std::wstring text;
    if (!ReadUtf8File(path, text)) return JsonLoad::Unreadable;
    JParser p(text);
    return (p.Parse(root) && root.t == JVal::Obj) ? JsonLoad::Ok : JsonLoad::Invalid;
}


static bool SaveJsonFile(const std::wstring& path, const JVal& root) {
    std::wstring text;
    JWrite(text, root, 0);
    text += L"\r\n";
    return WriteUtf8File(path, text);
}

// ---------------------------------------------------------------------------
// Options <-> JSON
// ---------------------------------------------------------------------------
static int CopyModeCount() { return (int)(sizeof(g_copyModes) / sizeof(g_copyModes[0])); }

static JVal DefaultOptionsJson() {
    JVal o = JVal::MakeObj();
    for (const auto& p : g_persist) {
        if (p.kind == 0) o.Set(p.key, JVal::MakeStr(p.def));
        else if (p.kind == 1) o.Set(p.key, JVal::MakeBool(wcscmp(p.def, L"1") == 0));
        else o.Set(p.key, JVal::MakeNum(_wtoi(p.def)));
    }
    JVal sw = JVal::MakeObj();
    for (int i = 0; i < C_COUNT; ++i) sw.Set(g_checks[i].sw + 1, JVal::MakeBool(g_checks[i].def));
    o.Set(L"switches", std::move(sw));
    return o;
}

static JVal CollectOptions() {
    JVal o = JVal::MakeObj();
    for (const auto& p : g_persist) {
        if (p.kind == 0) o.Set(p.key, JVal::MakeStr(GetText(p.id)));
        else if (p.kind == 1) o.Set(p.key, JVal::MakeBool(IsChecked(p.id)));
        else o.Set(p.key, JVal::MakeNum(ComboBox_GetCurSel(Ctl(p.id))));
    }
    JVal sw = JVal::MakeObj();
    for (int i = 0; i < C_COUNT; ++i) sw.Set(g_checks[i].sw + 1, JVal::MakeBool(IsChecked(ChkId(i))));
    o.Set(L"switches", std::move(sw));
    return o;
}

// Missing or wrongly-typed keys fall back to defaults, so old/hand-edited files are safe.
static void ApplyOptions(const JVal* o) {
    g.preMirValid = false;      // remembered /S /E /PURGE states belong to the old settings
    g.filesFromDrop.clear();    // Files now comes from the loaded settings
    const JVal* sw = o ? o->Get(L"switches") : nullptr;
    for (int i = 0; i < C_COUNT; ++i) {
        EnableWindow(Ctl(ChkId(i)), TRUE);
        SetChecked(ChkId(i), JBool(sw, g_checks[i].sw + 1, g_checks[i].def));
    }
    for (const auto& p : g_persist) {
        if (p.kind == 0) {
            SetText(p.id, JStr(o, p.key, p.def));
        } else if (p.kind == 1) {
            SetChecked(p.id, JBool(o, p.key, wcscmp(p.def, L"1") == 0));
        } else {
            int idx = (int)JNum(o, p.key, _wtoi(p.def));
            if (idx < 0 || idx >= CopyModeCount()) idx = 0;
            ComboBox_SetCurSel(Ctl(p.id), idx);
        }
    }
    UpdateEnableStates();
    UpdatePreview();
}

// ---------------------------------------------------------------------------
// App settings file: %USERPROFILE%\RoboCopyGUI\RoboCopyGUI.json
// ---------------------------------------------------------------------------
static std::wstring SettingsDir() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    std::wstring profile;
    if (n > 0 && n < sizeof(buf) / sizeof(buf[0])) {
        profile = buf;
    } else {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &p))) { profile = p; CoTaskMemFree(p); }
    }
    while (!profile.empty() && profile.back() == L'\\') profile.pop_back();
    return profile + L"\\RoboCopyGUI";
}

static RECT DefaultWindowRect() {
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    UINT dpi = GetDpiForSystem();
    int w = std::min(MulDiv(1040, (int)dpi, 96), (int)(work.right - work.left));
    int h = std::min(MulDiv(860, (int)dpi, 96), (int)(work.bottom - work.top));
    int x = work.left + ((work.right - work.left) - w) / 2;
    int y = work.top + ((work.bottom - work.top) - h) / 2;
    return RECT{ x, y, x + w, y + h };
}

static int ThemeFromName(const std::wstring& name) {
    for (int i = 0; i < 3; ++i) if (_wcsicmp(name.c_str(), g_themeNames[i]) == 0) return i;
    return THEME_SYSTEM;
}

// ---------------------------------------------------------------------------
// Source history (MRU list in the Source combo box)
// ---------------------------------------------------------------------------
constexpr int kMaxHistory = 25;
static std::vector<std::wstring> g_loadedHistory;   // source MRU read at startup

static std::vector<std::wstring> GetSourceHistory() {
    if (!g.hwnd || !Ctl(IDC_SRC)) return g_loadedHistory;
    std::vector<std::wstring> v;
    HWND cb = Ctl(IDC_SRC);
    int n = ComboBox_GetCount(cb);
    for (int i = 0; i < n; ++i) {
        int len = ComboBox_GetLBTextLen(cb, i);
        if (len <= 0) continue;
        std::wstring t(len, L'\0');
        SendMessageW(cb, CB_GETLBTEXT, i, (LPARAM)&t[0]);
        v.push_back(t);
    }
    return v;
}

static void AddSourceHistory(const std::wstring& raw) {
    std::wstring path = Trim(raw);
    if (path.empty()) return;
    HWND cb = Ctl(IDC_SRC);
    std::wstring current = GetText(IDC_SRC);
    int idx = (int)SendMessageW(cb, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)path.c_str()); // case-insensitive
    if (idx != CB_ERR) ComboBox_DeleteString(cb, idx);
    ComboBox_InsertString(cb, 0, path.c_str());
    while (ComboBox_GetCount(cb) > kMaxHistory) ComboBox_DeleteString(cb, ComboBox_GetCount(cb) - 1);
    SetWindowTextW(cb, current.c_str());   // list edits must not disturb the typed text
}

static JVal BuildSettingsJson(const JVal& options) {
    JVal root = JVal::MakeObj();
    root.Set(L"version", JVal::MakeNum(1));
    root.Set(L"theme", JVal::MakeStr(g_themeNames[g.theme]));
    JVal w = JVal::MakeObj();
    w.Set(L"x", JVal::MakeNum(g.normalRect.left));
    w.Set(L"y", JVal::MakeNum(g.normalRect.top));
    w.Set(L"width", JVal::MakeNum(g.normalRect.right - g.normalRect.left));
    w.Set(L"height", JVal::MakeNum(g.normalRect.bottom - g.normalRect.top));
    w.Set(L"maximized", JVal::MakeBool(g.maximized));
    root.Set(L"window", std::move(w));
    root.Set(L"options", options);
    JVal hist;
    hist.t = JVal::Arr;
    for (const auto& h : GetSourceHistory()) hist.items.push_back(JVal::MakeStr(h));
    root.Set(L"sourceHistory", std::move(hist));
    return root;
}

static JVal g_loadedOptions;   // options read at startup, applied in WM_CREATE

// Called before the window exists: creates the folder/default file if needed and
// loads theme + window placement + options.
static void InitSettings() {
    g.cfgDir = SettingsDir();
    g.cfgPath = g.cfgDir + L"\\RoboCopyGUI.json";
    CreateDirectoryW(g.cfgDir.c_str(), nullptr);   // no-op if it already exists

    g.theme = THEME_SYSTEM;
    g.normalRect = DefaultWindowRect();
    g.maximized = false;
    g_loadedOptions = DefaultOptionsJson();

    JVal root;
    bool exists = GetFileAttributesW(g.cfgPath.c_str()) != INVALID_FILE_ATTRIBUTES;
    JsonLoad st = JsonLoad::Unreadable;
    if (exists) {
        // A file that exists but can't be opened is usually locked for a moment
        // (antivirus, backup, another RoboCopyGUI saving). Retry briefly.
        for (int attempt = 0; attempt < 5; ++attempt) {
            st = LoadJsonFileEx(g.cfgPath, root);
            if (st != JsonLoad::Unreadable) break;
            Sleep(200);
        }
        if (st == JsonLoad::Unreadable) {
            // Still unreadable: use defaults for this session but leave the file alone,
            // and don't save over it later (that would replace good settings with defaults).
            g.settingsUnreadable = true;
            g.startupNote = L"Could not read " + g.cfgPath +
                            L" (in use or no access) - using defaults; settings will not be saved this session.";
            return;
        }
    }
    if (exists && st == JsonLoad::Ok) {
        g.theme = ThemeFromName(JStr(&root, L"theme", L"System"));
        if (const JVal* w = root.Get(L"window")) {
            int x = (int)JNum(w, L"x", g.normalRect.left);
            int y = (int)JNum(w, L"y", g.normalRect.top);
            int cx = (int)JNum(w, L"width", g.normalRect.right - g.normalRect.left);
            int cy = (int)JNum(w, L"height", g.normalRect.bottom - g.normalRect.top);
            RECT r = { x, y, x + cx, y + cy };
            // Only accept a rect that is a sensible size and still on a connected monitor.
            if (cx >= 400 && cy >= 300 && MonitorFromRect(&r, MONITOR_DEFAULTTONULL))
                g.normalRect = r;
            g.maximized = JBool(w, L"maximized", false);
        }
        if (const JVal* o = root.Get(L"options"); o && o->t == JVal::Obj)
            g_loadedOptions = *o;
        if (const JVal* h = root.Get(L"sourceHistory"); h && h->t == JVal::Arr)
            for (const auto& item : h->items)
                if (item.t == JVal::Str && !Trim(item.s).empty() && (int)g_loadedHistory.size() < kMaxHistory)
                    g_loadedHistory.push_back(item.s);
        return;
    }
    if (exists) {
        // Read fine but not valid JSON: keep a copy for the user and start fresh.
        std::wstring bad = g.cfgPath + L".bad";
        MoveFileExW(g.cfgPath.c_str(), bad.c_str(), MOVEFILE_REPLACE_EXISTING);
        g.startupNote = L"Settings file was invalid - saved as RoboCopyGUI.json.bad and reset to defaults.";
    }
    if (!SaveJsonFile(g.cfgPath, BuildSettingsJson(g_loadedOptions)) && g.startupNote.empty())
        g.startupNote = L"Could not create " + g.cfgPath;
}

static void SaveAppSettings() {
    // Never save once the final save has happened: during teardown the controls may be
    // gone and would be read back as empty, wiping Base destination etc.
    if (!g.hwnd || g.closing || g.settingsUnreadable || !IsWindow(g.hwnd) || !Ctl(IDC_BASE) || !Ctl(IDC_DST)) return;
    g.maximized = IsZoomed(g.hwnd) != FALSE;
    if (!IsZoomed(g.hwnd) && !IsIconic(g.hwnd)) GetWindowRect(g.hwnd, &g.normalRect);
    SaveJsonFile(g.cfgPath, BuildSettingsJson(CollectOptions()));
}

static bool SaveProfile(const std::wstring& path) {
    JVal root = JVal::MakeObj();
    root.Set(L"version", JVal::MakeNum(1));
    root.Set(L"type", JVal::MakeStr(L"RoboCopyGUI profile"));
    root.Set(L"options", CollectOptions());
    return SaveJsonFile(path, root);
}

enum class ProfileLoad { Ok, Unreadable, NotJson, NotProfile };

// Accepts a saved profile ("type": "RoboCopyGUI profile") or a RoboCopyGUI.json settings
// file (both have an "options" object). Anything else is rejected rather than applied,
// because applying an unrelated JSON object would silently reset every field to defaults.
static ProfileLoad LoadProfile(const std::wstring& path) {
    JVal root;
    JsonLoad st = LoadJsonFileEx(path, root);
    if (st == JsonLoad::Unreadable) return ProfileLoad::Unreadable;
    if (st == JsonLoad::Invalid) return ProfileLoad::NotJson;
    const JVal* o = root.Get(L"options");
    if (!o || o->t != JVal::Obj) return ProfileLoad::NotProfile;
    ApplyOptions(o);
    return ProfileLoad::Ok;
}

// ---------------------------------------------------------------------------
// Theming (Light / Dark / follow System)
// ---------------------------------------------------------------------------
// Undocumented-but-stable uxtheme exports used by Explorer, Notepad++, Terminal, etc.
// to get dark scrollbars/tooltips. All optional; if missing we still theme via WM_CTLCOLOR*.
enum PreferredAppMode { PAM_Default, PAM_AllowDark, PAM_ForceDark, PAM_ForceLight };
using fnSetPreferredAppMode = int (WINAPI*)(int);
using fnAllowDarkModeForWindow = BOOL (WINAPI*)(HWND, BOOL);
using fnFlushMenuThemes = void (WINAPI*)();
using fnRefreshImmersiveColorPolicyState = void (WINAPI*)();
static fnSetPreferredAppMode pSetPreferredAppMode = nullptr;
static fnAllowDarkModeForWindow pAllowDarkModeForWindow = nullptr;
static fnFlushMenuThemes pFlushMenuThemes = nullptr;
static fnRefreshImmersiveColorPolicyState pRefreshImmersiveColorPolicyState = nullptr;

template <typename T> static T ProcAddr(HMODULE m, int ordinal) {
    return reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(m, MAKEINTRESOURCEA(ordinal))));
}

static void InitDarkModeApis() {
    using fnRtlGetNtVersionNumbers = void (WINAPI*)(LPDWORD, LPDWORD, LPDWORD);
    DWORD major = 0, minor = 0, build = 0;
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        auto rtl = reinterpret_cast<fnRtlGetNtVersionNumbers>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetNtVersionNumbers")));
        if (rtl) { rtl(&major, &minor, &build); build &= ~0xF0000000u; }
    }
    if (major < 10 || build < 18362) return;          // Windows 10 1903+
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    pRefreshImmersiveColorPolicyState = ProcAddr<fnRefreshImmersiveColorPolicyState>(ux, 104);
    pAllowDarkModeForWindow = ProcAddr<fnAllowDarkModeForWindow>(ux, 133);
    pSetPreferredAppMode = ProcAddr<fnSetPreferredAppMode>(ux, 135);
    pFlushMenuThemes = ProcAddr<fnFlushMenuThemes>(ux, 136);
}

static bool SystemUsesDarkTheme() {
    DWORD v = 1, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS)
        return v == 0;
    return false;
}

static BOOL CALLBACK ThemeChildProc(HWND h, LPARAM) {
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    const bool d = g.dark;
    if (pAllowDarkModeForWindow) pAllowDarkModeForWindow(h, d);

    if (_wcsicmp(cls, L"Button") == 0) {
        LONG type = GetWindowLongW(h, GWL_STYLE) & BS_TYPEMASK;
        if (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON)
            SetWindowTheme(h, d ? L"DarkMode_Explorer" : nullptr, nullptr);
        else // checkboxes & group boxes: themed versions ignore text colour, so go classic in dark mode
            SetWindowTheme(h, d ? L"" : nullptr, d ? L"" : nullptr);
    } else if (_wcsicmp(cls, L"Edit") == 0) {
        bool multi = (GetWindowLongW(h, GWL_STYLE) & ES_MULTILINE) != 0;
        SetWindowTheme(h, d ? (multi ? L"DarkMode_Explorer" : L"DarkMode_CFD") : nullptr, nullptr);
    } else if (_wcsicmp(cls, WC_COMBOBOXW) == 0) {
        SetWindowTheme(h, d ? L"DarkMode_CFD" : nullptr, nullptr);
        COMBOBOXINFO cbi = { sizeof(cbi) };
        if (GetComboBoxInfo(h, &cbi)) {
            if (cbi.hwndList) {
                if (pAllowDarkModeForWindow) pAllowDarkModeForWindow(cbi.hwndList, d);
                SetWindowTheme(cbi.hwndList, d ? L"DarkMode_Explorer" : nullptr, nullptr);
            }
            if (cbi.hwndItem && cbi.hwndItem != h) {     // editable combo (Source history)
                if (pAllowDarkModeForWindow) pAllowDarkModeForWindow(cbi.hwndItem, d);
                SetWindowTheme(cbi.hwndItem, d ? L"DarkMode_CFD" : nullptr, nullptr);
            }
        }
    } else if (_wcsicmp(cls, PROGRESS_CLASSW) == 0 || _wcsicmp(cls, STATUSCLASSNAMEW) == 0) {
        SetWindowTheme(h, d ? L"" : nullptr, d ? L"" : nullptr);
    }
    SendMessageW(h, WM_THEMECHANGED, 0, 0);
    return TRUE;
}

static void SetBrush(HBRUSH& br, COLORREF c) {
    if (br) DeleteObject(br);
    br = CreateSolidBrush(c);
}

static void ApplyTheme() {
    if (pRefreshImmersiveColorPolicyState) pRefreshImmersiveColorPolicyState();
    g.dark = g.theme == THEME_DARK || (g.theme == THEME_SYSTEM && SystemUsesDarkTheme());

    if (g.dark) {
        g.clrBg      = RGB(32, 32, 32);
        g.clrText    = RGB(232, 232, 232);
        g.clrGray    = RGB(128, 128, 128);
        g.clrEditBg  = RGB(45, 45, 45);
        g.clrOutBg   = RGB(22, 22, 22);
        g.clrOutText = RGB(214, 214, 214);
    } else {
        g.clrBg      = GetSysColor(COLOR_BTNFACE);
        g.clrText    = GetSysColor(COLOR_BTNTEXT);
        g.clrGray    = GetSysColor(COLOR_GRAYTEXT);
        g.clrEditBg  = GetSysColor(COLOR_WINDOW);
        g.clrOutBg   = GetSysColor(COLOR_WINDOW);
        g.clrOutText = GetSysColor(COLOR_WINDOWTEXT);
    }
    SetBrush(g.brBg, g.clrBg);
    SetBrush(g.brEdit, g.clrEditBg);
    SetBrush(g.brOut, g.clrOutBg);

    if (pSetPreferredAppMode) pSetPreferredAppMode(g.dark ? PAM_ForceDark : PAM_ForceLight);
    if (pFlushMenuThemes) pFlushMenuThemes();
    if (pAllowDarkModeForWindow) pAllowDarkModeForWindow(g.hwnd, g.dark);

    BOOL darkTitle = g.dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(g.hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &darkTitle, sizeof(darkTitle))))
        DwmSetWindowAttribute(g.hwnd, 19 /*pre-20H1 value*/, &darkTitle, sizeof(darkTitle));

    EnumChildWindows(g.hwnd, ThemeChildProc, 0);
    if (g.hTip) {
        if (pAllowDarkModeForWindow) pAllowDarkModeForWindow(g.hTip, g.dark);
        SetWindowTheme(g.hTip, g.dark ? L"DarkMode_Explorer" : nullptr, nullptr);
    }

    HWND hp = Ctl(IDC_PROGRESS);
    SendMessageW(hp, PBM_SETBARCOLOR, 0, g.dark ? (LPARAM)RGB(0, 120, 215) : (LPARAM)CLR_DEFAULT);
    SendMessageW(hp, PBM_SETBKCOLOR, 0, g.dark ? (LPARAM)g.clrEditBg : (LPARAM)CLR_DEFAULT);
    SendMessageW(Ctl(IDC_STATUS), SB_SETBKCOLOR, 0, g.dark ? (LPARAM)g.clrBg : (LPARAM)CLR_DEFAULT);

    // Nudge DWM to repaint the caption, then repaint everything.
    SetWindowPos(g.hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    RedrawWindow(g.hwnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
}

// ---------------------------------------------------------------------------
// Pickers
// ---------------------------------------------------------------------------
static bool PickFolder(std::wstring& path) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    std::wstring cur = Trim(path);
    if (!cur.empty()) {
        IShellItem* si = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(cur.c_str(), nullptr, IID_PPV_ARGS(&si)))) {
            dlg->SetFolder(si);
            si->Release();
        }
    }
    bool ok = false;
    if (SUCCEEDED(dlg->Show(g.hwnd))) {
        IShellItem* res = nullptr;
        if (SUCCEEDED(dlg->GetResult(&res))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(res->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                path = p;
                CoTaskMemFree(p);
                ok = true;
            }
            res->Release();
        }
    }
    dlg->Release();
    return ok;
}

static bool PickFile(bool save, const wchar_t* filter, const wchar_t* defExt, std::wstring& path) {
    wchar_t buf[MAX_PATH * 4] = {};
    wcsncpy_s(buf, path.c_str(), _TRUNCATE);
    OPENFILENAMEW ofn = { sizeof(ofn) };
    ofn.hwndOwner = g.hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR |
                (save ? OFN_OVERWRITEPROMPT : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST));
    BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    if (ok) path = buf;
    return ok != FALSE;
}

// ---------------------------------------------------------------------------
// Output handling
// ---------------------------------------------------------------------------
// Appends text. Follows the end only if the view was already at the bottom; if the
// user has scrolled up to read, their scroll position and selection are kept.
static void AppendOutput(const std::wstring& text) {
    HWND h = Ctl(IDC_OUTPUT);
    SCROLLINFO si = { sizeof(si), SIF_ALL };
    bool atBottom = true;
    if (GetScrollInfo(h, SB_VERT, &si) && si.nMax > (int)si.nPage)
        atBottom = si.nPos + (int)si.nPage >= si.nMax;

    DWORD selStart = 0, selEnd = 0;
    SendMessageW(h, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    int firstLine = (int)SendMessageW(h, EM_GETFIRSTVISIBLELINE, 0, 0);
    if (!atBottom) SendMessageW(h, WM_SETREDRAW, FALSE, 0);

    int len = GetWindowTextLengthW(h);
    if (len > 8 * 1024 * 1024) {             // keep the edit control responsive
        int cut = len / 2;
        int cutLines = (int)SendMessageW(h, EM_LINEFROMCHAR, cut, 0);
        SendMessageW(h, EM_SETSEL, 0, cut);
        static const wchar_t marker[] = L"[... earlier output trimmed ...]\r\n";
        SendMessageW(h, EM_REPLACESEL, FALSE, (LPARAM)marker);
        int delta = cut - (int)(sizeof(marker) / sizeof(marker[0]) - 1);
        firstLine = std::max(0, firstLine - cutLines + 1);
        selStart = (DWORD)std::max(0, (int)selStart - delta);
        selEnd = (DWORD)std::max(0, (int)selEnd - delta);
        len = GetWindowTextLengthW(h);
    }
    SendMessageW(h, EM_SETSEL, len, len);
    SendMessageW(h, EM_REPLACESEL, FALSE, (LPARAM)text.c_str());

    if (!atBottom) {
        SendMessageW(h, EM_SETSEL, selStart, selEnd);
        int nowFirst = (int)SendMessageW(h, EM_GETFIRSTVISIBLELINE, 0, 0);
        SendMessageW(h, EM_LINESCROLL, 0, firstLine - nowFirst);
        SendMessageW(h, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(h, nullptr, TRUE);
    }
}

// A progress update is a segment that is ONLY a percentage ("  45%", "100.0%  ").
// Robocopy writes these between '\r's on their own; a file line that merely ends
// in "50%" (e.g. a file named "report 50%") is left alone.
static bool IsProgressSegment(const std::wstring& seg, double& pct) {
    std::wstring t = Trim(seg);
    if (t.size() < 2 || t.back() != L'%') return false;
    bool digit = false;
    for (size_t i = 0; i + 1 < t.size(); ++i) {
        if (iswdigit(t[i])) digit = true;
        else if (t[i] != L'.') return false;
    }
    if (!digit) return false;
    pct = _wtof(t.c_str());
    return pct >= 0 && pct <= 100;
}

static void EmitSegment(std::wstring& seg, std::wstring& out) {
    double pct = 0;
    if (IsProgressSegment(seg, pct)) {
        SendMessageW(Ctl(IDC_PROGRESS), PBM_SETPOS, (WPARAM)(pct * 10), 0);
        return;
    }
    out += seg;
    out += L"\r\n";
}

// Robocopy writes "\r\n" for lines and bare "\r" between progress percentages.
static void ProcessOutput(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        if (c == L'\r') {
            if (!g.lineBuf.empty()) { EmitSegment(g.lineBuf, out); g.lineBuf.clear(); }
            else if (g.prevCh == L'\n') out += L"\r\n";               // blank line
        } else if (c == L'\n') {
            if (!(g.prevCh == L'\r' && g.lineBuf.empty())) {          // not the LF of a CRLF
                EmitSegment(g.lineBuf, out);
                g.lineBuf.clear();
            }
        } else {
            g.lineBuf += c;
        }
        g.prevCh = c;
    }
    if (!out.empty()) AppendOutput(out);
}

static std::wstring ExitCodeText(DWORD code) {
    if (code >= 16) return L"Serious error: robocopy did not copy any files (bad path, access denied, invalid switch?)";
    if (code == 0)  return L"No change: source and destination already in sync, nothing copied";
    std::wstring s;
    auto add = [&](const wchar_t* t) { if (!s.empty()) s += L"; "; s += t; };
    if (code & 1) add(L"files copied successfully");
    if (code & 2) add(L"extra files/dirs found in destination");
    if (code & 4) add(L"mismatched files/dirs detected");
    if (code & 8) add(L"some files or dirs could NOT be copied (see output)");
    return s;
}

// ---------------------------------------------------------------------------
// Process control
// ---------------------------------------------------------------------------
// Where to split 'data' so that no multi-byte character is cut in half: bytes from the
// returned index onward are held back and prefixed to the next read.
//   - DBCS code pages (932/936/949/950): a trailing lone lead byte.
//   - UTF-8 (OEM code page 65001, "Beta: Use Unicode UTF-8..."): an incomplete
//     trailing sequence of up to 3 bytes.
static size_t SafeSplitPoint(const std::string& data, UINT cp) {
    const size_t n = data.size();
    if (cp == CP_UTF8) {
        // Walk back over continuation bytes (10xxxxxx) to the start of the last character.
        size_t i = n, back = 0;
        while (i > 0 && back < 3 && ((unsigned char)data[i - 1] & 0xC0) == 0x80) { --i; ++back; }
        if (i == 0) return n;                   // only continuation bytes: nothing to fix
        unsigned char lead = (unsigned char)data[i - 1];
        size_t need = (lead & 0x80) == 0x00 ? 1 :
                      (lead & 0xE0) == 0xC0 ? 2 :
                      (lead & 0xF0) == 0xE0 ? 3 :
                      (lead & 0xF8) == 0xF0 ? 4 : 1;   // invalid lead: let the decoder deal with it
        size_t have = back + 1;
        return have < need ? i - 1 : n;
    }
    size_t i = 0;
    while (i < n) {
        if (IsDBCSLeadByteEx(cp, (BYTE)data[i])) {
            if (i + 1 >= n) return i;
            i += 2;
        } else {
            ++i;
        }
    }
    return n;
}

static DWORD WINAPI ReaderProc(LPVOID param) {
    ReaderCtx* ctx = static_cast<ReaderCtx*>(param);
    const UINT cp = GetOEMCP();            // redirected robocopy output uses the OEM code page
    char buf[16384];
    DWORD n = 0;
    std::string carry;                     // part of a character split across two reads
    auto deliver = [&](const std::string& bytes) {
        if (bytes.empty()) return;
        int wn = MultiByteToWideChar(cp, 0, bytes.data(), (int)bytes.size(), nullptr, 0);
        std::wstring ws(wn, L'\0');
        if (wn) MultiByteToWideChar(cp, 0, bytes.data(), (int)bytes.size(), &ws[0], wn);
        EnterCriticalSection(&g_outLock);
        if (ctx->gen == g_runGen) g_outPending += ws;
        LeaveCriticalSection(&g_outLock);
    };
    while (ReadFile(ctx->hRead, buf, sizeof(buf), &n, nullptr) && n > 0) {
        std::string data = carry;
        data.append(buf, n);
        carry.clear();
        size_t cut = SafeSplitPoint(data, cp);
        if (cut < data.size()) { carry = data.substr(cut); data.resize(cut); }
        deliver(data);
    }
    deliver(carry);
    CloseHandle(ctx->hRead);
    // Just a hint: the UI timer detects completion on its own even if this is lost.
    PostMessageW(ctx->hwnd, WM_APP_DONE, 0, 0);
    delete ctx;
    return 0;
}

static void SetRunningUI(bool running) {
    g.running = running;
    EnableWindow(Ctl(IDC_RUN), !running && !g.testing);
    EnableWindow(Ctl(IDC_STOP), running);
    EnableWindow(Ctl(IDC_LOADPROF), !running);
    static const int lockIds[] = { IDC_SRC, IDC_REMOTE, IDC_TEST_REMOTE, IDC_BASE, IDC_BROWSE_BASE, IDC_DST, IDC_BROWSE_SRC, IDC_BROWSE_DST, IDC_FILES, IDC_XF, IDC_XD,
                                   IDC_COPY, IDC_MT_CHK, IDC_R, IDC_W, IDC_LOG, IDC_BROWSE_LOG, IDC_EXTRA };
    for (int id : lockIds) EnableWindow(Ctl(id), !running);
    if (g.testing) EnableWindow(Ctl(IDC_TEST_REMOTE), FALSE);
    for (int i = 0; i < C_COUNT; ++i) EnableWindow(Ctl(ChkId(i)), !running);
    UpdateEnableStates();
}

// ---------------------------------------------------------------------------
// Source / destination overlap check
// ---------------------------------------------------------------------------
static std::wstring StripLongPrefix(const std::wstring& p) {
    if (p.compare(0, 8, L"\\\\?\\UNC\\") == 0) return L"\\\\" + p.substr(8);
    if (p.compare(0, 4, L"\\\\?\\") == 0) return p.substr(4);
    return p;
}

// Comparable form of a path: absolute, no "." or "..", backslashes, no trailing slash
// (a drive root becomes "C:"). For local drive-letter paths the deepest folder that
// exists is resolved through the file system, so junctions, symlinks, subst drives and
// 8.3 short names compare correctly. Mapped network drives (Z:) become \\server\share
// via Windows' local drive-mapping table. Network paths are compared as text, so a slow
// or offline server can't freeze the UI here.
static std::wstring CanonicalPath(const std::wstring& raw) {
    std::wstring p = StripQuotes(raw);
    for (auto& ch : p) if (ch == L'/') ch = L'\\';
    std::vector<wchar_t> buf(32768);
    DWORD n = GetFullPathNameW(p.c_str(), (DWORD)buf.size(), buf.data(), nullptr);
    if (n > 0 && n < buf.size()) p = buf.data();

    if (IsDrivePath(p)) {
        // Mapped network drive: swap "Z:" for its "\\server\share" (answered locally by
        // Windows, no network round-trip) and compare as text. Opening the folder instead
        // could block the UI for 20-30 s if the server is offline.
        wchar_t root[4] = { p[0], L':', L'\\', 0 };
        if (GetDriveTypeW(root) == DRIVE_REMOTE) {
            wchar_t drive[3] = { p[0], L':', 0 };
            DWORD len = (DWORD)buf.size();
            if (WNetGetConnectionW(drive, buf.data(), &len) == NO_ERROR) p = std::wstring(buf.data()) + p.substr(2);
            while (p.size() > 2 && p.back() == L'\\') p.pop_back();
            return p;
        }
    }
    if (IsDrivePath(p)) {
        std::wstring head = p, tail;
        while (head.size() > 2 && head.back() == L'\\') head.pop_back();
        for (;;) {
            std::wstring open = head.size() == 2 ? head + L"\\" : head;
            HANDLE h = CreateFileW(open.c_str(), FILE_READ_ATTRIBUTES,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                DWORD m = GetFinalPathNameByHandleW(h, buf.data(), (DWORD)buf.size(),
                                                    FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
                CloseHandle(h);
                if (m > 0 && m < buf.size()) head = StripLongPrefix(buf.data());
                break;
            }
            size_t slash = head.find_last_of(L'\\');
            if (slash == std::wstring::npos || slash < 2) break;   // nothing on this path exists
            tail = head.substr(slash) + tail;
            head.erase(slash);
        }
        while (head.size() > 2 && head.back() == L'\\') head.pop_back();
        p = head + tail;
    }
    while (p.size() > 2 && p.back() == L'\\') p.pop_back();
    return p;
}

static bool PathEquals(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

// true if 'child' is 'parent' or lies anywhere below it (both canonical).
static bool IsSameOrUnder(const std::wstring& child, const std::wstring& parent) {
    if (PathEquals(child, parent)) return true;
    if (parent.empty() || child.size() <= parent.size() || child[parent.size()] != L'\\') return false;
    return PathEquals(child.substr(0, parent.size()), parent);
}

// Split a switch argument list the way robocopy reads it: spaces separate, quotes group.
static std::vector<std::wstring> SplitArgs(const std::wstring& text) {
    std::vector<std::wstring> out;
    std::wstring cur;
    bool inQuotes = false, have = false;
    for (wchar_t ch : text) {
        if (ch == L'"') { inQuotes = !inQuotes; have = true; continue; }
        if (!inQuotes && iswspace(ch)) {
            if (have) { out.push_back(cur); cur.clear(); have = false; }
            continue;
        }
        cur += ch;
        have = true;
    }
    if (have) out.push_back(cur);
    return out;
}

// For a destination inside the source: is it excluded with /XD? Robocopy's /XD takes
// folder names (matched at any depth) or full paths. Wildcards aren't evaluated here,
// so a wildcard-only exclusion still gets the warning.
static bool DestExcludedByXD(const std::wstring& src, const std::wstring& dst) {
    std::wstring rel = dst.substr(src.size() + 1);           // path of dst below src
    std::vector<std::wstring> parts;
    for (size_t a = 0; a <= rel.size();) {
        size_t b = rel.find(L'\\', a);
        if (b == std::wstring::npos) b = rel.size();
        if (b > a) parts.push_back(rel.substr(a, b - a));
        a = b + 1;
    }
    for (const auto& tok : SplitArgs(GetText(IDC_XD))) {
        if (tok.find_first_of(L"*?") != std::wstring::npos) continue;
        if (tok.find(L'\\') == std::wstring::npos && tok.find(L':') == std::wstring::npos) {
            for (const auto& part : parts)                      // folder name
                if (PathEquals(part, tok)) return true;
        } else {
            std::wstring t = CanonicalPath(tok);                // full path: dst at or below it, within src
            if (IsSameOrUnder(dst, t) && IsSameOrUnder(t, src) && !PathEquals(t, src)) return true;
        }
    }
    return false;
}

// Refuses the three overlaps that destroy data or never finish. Returns false (after
// telling the user) if the job must not run.
static bool CheckOverlap(const std::wstring& srcRaw, const std::wstring& dstRaw) {
    const std::wstring src = CanonicalPath(srcRaw), dst = CanonicalPath(dstRaw);
    const bool subdirs = IsChecked(ChkId(C_S)) || IsChecked(ChkId(C_E)) || IsChecked(ChkId(C_MIR));
    const bool purge = IsChecked(ChkId(C_MIR)) || IsChecked(ChkId(C_PURGE));
    const std::wstring both = L"\r\n\r\n    Source:        " + src + L"\r\n    Destination:  " + dst;

    if (PathEquals(src, dst)) {
        MessageBoxW(g.hwnd, (L"The source and destination are the same folder." + both +
                             L"\r\n\r\nChoose a different destination.").c_str(), APP_NAME, MB_ICONERROR);
        SetFocus(Ctl(IDC_DST));
        return false;
    }
    if (subdirs && IsSameOrUnder(dst, src) && !DestExcludedByXD(src, dst)) {
        MessageBoxW(g.hwnd, (L"The destination is inside the source." + both +
                             L"\r\n\r\nWith /S, /E or /MIR robocopy would copy the destination into itself "
                             L"over and over (Backup\\Backup\\Backup...) until paths become too long."
                             L"\r\n\r\nChoose a destination outside the source, or exclude it with "
                             L"/XD \"" + dst + L"\".").c_str(), APP_NAME, MB_ICONERROR);
        SetFocus(Ctl(IDC_DST));
        return false;
    }
    if (purge && IsSameOrUnder(src, dst)) {
        MessageBoxW(g.hwnd, (L"The source is inside the destination." + both +
                             L"\r\n\r\n/MIR and /PURGE delete everything in the destination that isn't in the "
                             L"source - and that includes the source folder itself."
                             L"\r\n\r\nChoose a different destination, or turn off /MIR and /PURGE.").c_str(),
                    APP_NAME, MB_ICONERROR);
        SetFocus(Ctl(IDC_DST));
        return false;
    }
    return true;
}

static bool StartRobocopy() {
    if (g.testing) {        // its report would land in the middle of the copy's output
        SetStatus(L"Wait for the remote Test to finish before running.");
        MessageBeep(MB_ICONWARNING);
        return false;
    }
    std::wstring src = Trim(GetText(IDC_SRC));
    std::wstring dst = EffectiveDest();     // Remote root + Base destination + Destination
    if (src.empty()) {
        MessageBoxW(g.hwnd, L"Please enter a source folder.", APP_NAME, MB_ICONWARNING);
        SetFocus(Ctl(IDC_SRC));
        return false;
    }
    if (dst.empty()) {
        MessageBoxW(g.hwnd, L"Please enter a destination (Destination and/or Base destination).", APP_NAME, MB_ICONWARNING);
        SetFocus(Ctl(IDC_DST));
        return false;
    }
    if (!IsFullPath(src)) {
        MessageBoxW(g.hwnd, (L"The source must be a full path, e.g. C:\\Data or \\\\server\\share:\r\n    " +
                             src).c_str(), APP_NAME, MB_ICONWARNING);
        SetFocus(Ctl(IDC_SRC));
        return false;
    }
    if (!IsFullPath(dst)) {
        MessageBoxW(g.hwnd, (L"The destination resolves to a relative path:\r\n    " + dst +
                             L"\r\n\r\nRobocopy would create it under the program's current folder. "
                             L"Enter a full path (e.g. C:\\Backup\\MyDocs), or set Base destination "
                             L"or Remote destination.").c_str(), APP_NAME, MB_ICONWARNING);
        SetFocus(Ctl(IDC_DST));
        return false;
    }
    std::wstring logPath = Trim(GetText(IDC_LOG));
    if (!logPath.empty() && !IsFullPath(logPath)) {
        MessageBoxW(g.hwnd, (L"The log file must be a full path, e.g. C:\\Logs\\robocopy.log:\r\n    " +
                             logPath).c_str(), APP_NAME, MB_ICONWARNING);
        SetFocus(Ctl(IDC_LOG));
        return false;
    }
    // Numeric switches: robocopy rejects out-of-range /MT, and an empty /R or /W would
    // silently fall back to robocopy's defaults (1,000,000 retries, 30 s wait).
    auto badNumber = [](int ctl, long lo, long hi, const wchar_t* what) {
        std::wstring v = Trim(GetText(ctl));
        long n = (IsDigits(v) && v.size() <= 9) ? std::wcstol(v.c_str(), nullptr, 10) : -1;
        if (n >= lo && n <= hi) return false;
        wchar_t msg[256];
        swprintf_s(msg, L"%ls must be a whole number from %ld to %ld.", what, lo, hi);
        MessageBoxW(g.hwnd, msg, APP_NAME, MB_ICONWARNING);
        SetFocus(Ctl(ctl));
        SendMessageW(Ctl(ctl), EM_SETSEL, 0, -1);
        return true;
    };
    if (IsChecked(IDC_MT_CHK) && badNumber(IDC_MT, 1, 128, L"/MT threads")) return false;
    if (badNumber(IDC_R, 0, 1000000, L"/R retries")) return false;
    if (badNumber(IDC_W, 0, 86400, L"/W wait (seconds)")) return false;

    // Same folder / destination inside source / source inside a /MIR destination.
    // Checked before the root-of-share test and the delete warning, so the user never
    // gets as far as "Continue?" on a job that would destroy the source.
    if (!CheckOverlap(src, dst)) return false;

    std::wstring root = RemoteRoot();
    if (!root.empty() && _wcsicmp(dst.c_str(), root.c_str()) == 0) {
        MessageBoxW(g.hwnd, (L"The destination resolves to the root of the remote share:\r\n    " + root +
                             L"\r\n\r\nEnter a Base destination or Destination folder.").c_str(),
                    APP_NAME, MB_ICONWARNING);
        SetFocus(Ctl(IDC_BASE));
        return false;
    }
    bool listOnly = IsChecked(ChkId(C_L));
    bool destructive = IsChecked(ChkId(C_MIR)) || IsChecked(ChkId(C_PURGE));
    bool moving = IsChecked(ChkId(C_MOV)) || IsChecked(ChkId(C_MOVE));
    if (!listOnly && (destructive || moving)) {
        std::wstring msg;
        if (destructive) msg += L"/MIR or /PURGE will DELETE files and folders in\r\n    " + dst +
                                L"\r\nthat do not exist in the source.\r\n\r\n";
        if (moving) msg += L"/MOV or /MOVE will DELETE files from the source\r\n    " + src +
                           L"\r\nafter copying them.\r\n\r\n";
        msg += L"Tip: tick /L first to do a dry run.\r\n\r\nContinue?";
        if (MessageBoxW(g.hwnd, msg.c_str(), L"RoboCopyGUI: confirm", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
            return false;
    }

    wchar_t sysdir[MAX_PATH];
    GetSystemDirectoryW(sysdir, MAX_PATH);
    std::wstring exe = std::wstring(sysdir) + L"\\robocopy.exe";
    std::wstring args = BuildArgs();
    std::wstring cmd = L"\"" + exe + L"\" " + args;

    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        MessageBoxW(g.hwnd, L"CreatePipe failed.", L"RoboCopyGUI", MB_ICONERROR);
        return false;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);
    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW si = { sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hNul;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    BOOL ok = CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    DWORD err = GetLastError();
    CloseHandle(hWrite);
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
    if (!ok) {
        CloseHandle(hRead);
        wchar_t msg[512];
        swprintf_s(msg, L"Could not start robocopy.exe (error %lu).", err);
        MessageBoxW(g.hwnd, msg, L"RoboCopyGUI", MB_ICONERROR);
        return false;
    }
    AssignProcessToJobObject(g.hJob, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    g.hProcess = pi.hProcess;
    g.stopRequested = false;
    g.lineBuf.clear();
    g.prevCh = 0;
    g.startTick = g.lastOutputTick = GetTickCount64();
    g.exitSeenTick = 0;
    g.lastStatusTick = 0;

    LONG gen;
    EnterCriticalSection(&g_outLock);
    g_outPending.clear();
    gen = ++g_runGen;
    LeaveCriticalSection(&g_outLock);
    SendMessageW(Ctl(IDC_PROGRESS), PBM_SETPOS, 0, 0);

    AppendOutput(L"> robocopy " + args + L"\r\n");

    auto* ctx = new ReaderCtx{ hRead, g.hwnd, gen };
    g.hReader = CreateThread(nullptr, 0, ReaderProc, ctx, 0, nullptr);
    if (!g.hReader) {               // extremely unlikely; don't leave robocopy orphaned
        TerminateProcess(pi.hProcess, 16);
        CloseHandle(hRead);
        CloseHandle(pi.hProcess);
        g.hProcess = nullptr;
        delete ctx;
        return false;
    }
    SetRunningUI(true);
    SetTimer(g.hwnd, RUN_TIMER, RUN_TIMER_MS, nullptr);
    AddSourceHistory(src);
    SaveAppSettings();
    SetStatus(listOnly ? L"Running (list only)..." : L"Running...");
    return true;
}

static void StopRobocopy() {
    if (g.running && g.hProcess) {
        g.stopRequested = true;
        TerminateProcess(g.hProcess, 16);
        SetStatus(L"Stopping...");
    }
}

static std::wstring Elapsed(ULONGLONG ms) {
    wchar_t b[64];
    swprintf_s(b, L"%llu:%02llu:%02llu", ms / 3600000, (ms / 60000) % 60, (ms / 1000) % 60);
    return b;
}

// Move everything the reader has collected into the output pane (one append per tick).
static void DrainOutput() {
    std::wstring chunk;
    EnterCriticalSection(&g_outLock);
    chunk.swap(g_outPending);
    LeaveCriticalSection(&g_outLock);
    if (!chunk.empty()) {
        g.lastOutputTick = GetTickCount64();
        ProcessOutput(chunk);
    }
}

static void FinishRun(bool pipeStuck) {
    KillTimer(g.hwnd, RUN_TIMER);
    DrainOutput();
    if (!g.lineBuf.empty()) { std::wstring out; EmitSegment(g.lineBuf, out); AppendOutput(out); g.lineBuf.clear(); }

    DWORD code = 16;
    if (g.hProcess) { GetExitCodeProcess(g.hProcess, &code); CloseHandle(g.hProcess); g.hProcess = nullptr; }
    // If the reader is still blocked (pipe never closed) we just detach from it: its
    // run generation is now stale, so anything it delivers later is discarded.
    if (g.hReader) { CloseHandle(g.hReader); g.hReader = nullptr; }
    EnterCriticalSection(&g_outLock);
    ++g_runGen;
    g_outPending.clear();
    LeaveCriticalSection(&g_outLock);

    std::wstring elapsed = Elapsed(GetTickCount64() - g.startTick);
    std::wstring summary;
    if (g.stopRequested) {
        summary = L"Stopped by user after " + elapsed;
    } else {
        summary = L"Exit code " + std::to_wstring(code) + L" (" + (code < 8 ? L"OK" : L"FAILED") +
                  L"): " + ExitCodeText(code) + L"  [" + elapsed + L"]";
        if (code < 8) SendMessageW(Ctl(IDC_PROGRESS), PBM_SETPOS, 1000, 0);
    }
    if (pipeStuck)
        AppendOutput(L"[robocopy exited but its output pipe stayed open; some final output may be missing]\r\n");
    AppendOutput(L"=== " + summary + L" ===\r\n\r\n");
    SetStatus(summary);
    SetRunningUI(false);
    MessageBeep(g.stopRequested || code >= 8 ? MB_ICONWARNING : MB_OK);
}

// Called every RUN_TIMER_MS while running, and on the reader's wake-up hint.
// Completion is decided here from the process/thread handles themselves, so it
// can't be lost the way a posted message can.
static void PollRun() {
    if (!g.running) return;
    DrainOutput();

    ULONGLONG now = GetTickCount64();
    bool procDone = !g.hProcess || WaitForSingleObject(g.hProcess, 0) == WAIT_OBJECT_0;
    bool readerDone = !g.hReader || WaitForSingleObject(g.hReader, 0) == WAIT_OBJECT_0;

    if (procDone && readerDone) { FinishRun(false); return; }
    if (procDone) {
        // robocopy is gone but the pipe hasn't reported end-of-file. Give it a moment
        // to flush, then cancel the blocked read, then give up waiting.
        if (!g.exitSeenTick) g.exitSeenTick = now;
        ULONGLONG waited = now - g.exitSeenTick;
        if (waited > 3000 && g.hReader) CancelSynchronousIo(g.hReader);
        if (waited > 6000) { FinishRun(true); return; }
    }

    // Liveness in the status bar, so a quiet robocopy doesn't look like a hang.
    if (now - g.lastStatusTick >= 1000) {
        g.lastStatusTick = now;
        std::wstring st = (IsChecked(ChkId(C_L)) ? L"Running (list only)  " : L"Running  ") + Elapsed(now - g.startTick);
        ULONGLONG quiet = (now - g.lastOutputTick) / 1000;
        if (g.stopRequested) st = L"Stopping...";
        else if (quiet >= 10)
            st += L"   -   no output for " + std::to_wstring(quiet) +
                  L" s (robocopy may be retrying a locked file, or setting folder timestamps before the summary)";
        SetStatus(st);
    }
}

// ---------------------------------------------------------------------------
// UI construction & layout
// ---------------------------------------------------------------------------
static HWND Make(const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
    return CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10,
                           g.hwnd, (HMENU)(INT_PTR)id, g.hInst, nullptr);
}
static void AddTip(int id, const wchar_t* text) {
    TOOLINFOW ti = { sizeof(ti) };
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = g.hwnd;
    ti.uId = (UINT_PTR)Ctl(id);
    ti.lpszText = const_cast<wchar_t*>(text);
    SendMessageW(g.hTip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
}

static void CreateFonts() {
    // Build the new fonts, hand them to every control, and only then delete the old
    // ones, so no control is ever left holding a deleted HFONT (e.g. on WM_DPICHANGED).
    NONCLIENTMETRICSW ncm = { sizeof(ncm) };
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, g.dpi);
    HFONT newFont = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW lf = {};
    lf.lfHeight = -MulDiv(9, (int)g.dpi, 72);
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcscpy_s(lf.lfFaceName, L"Consolas");
    HFONT newMono = CreateFontIndirectW(&lf);
    LOGFONTW ll = ncm.lfMessageFont;
    ll.lfUnderline = TRUE;
    HFONT newLink = CreateFontIndirectW(&ll);

    HFONT oldFont = g.font, oldMono = g.mono, oldLink = g.fontLink;
    g.font = newFont;
    g.mono = newMono;
    g.fontLink = newLink;

    EnumChildWindows(g.hwnd, [](HWND h, LPARAM) -> BOOL {
        int id = GetDlgCtrlID(h);
        HFONT f = (id == IDC_OUTPUT || id == IDC_CMD) ? g.mono : (id == IDC_ABOUT ? g.fontLink : g.font);
        SendMessageW(h, WM_SETFONT, (WPARAM)f, TRUE);
        return TRUE;
    }, 0);

    if (oldFont) DeleteObject(oldFont);
    if (oldMono) DeleteObject(oldMono);
    if (oldLink) DeleteObject(oldLink);
}

static void CreateControls() {
    const DWORD edit = WS_TABSTOP | ES_AUTOHSCROLL;
    const DWORD btn = WS_TABSTOP | BS_PUSHBUTTON;
    const DWORD lbl = SS_LEFT | SS_NOPREFIX;

    // Group boxes first so they sit below their contents in Z-order.
    Make(L"BUTTON", L"Copy", BS_GROUPBOX, IDC_GRP0);
    Make(L"BUTTON", L"File selection", BS_GROUPBOX, IDC_GRP1);
    Make(L"BUTTON", L"Reliability / performance", BS_GROUPBOX, IDC_GRP2);
    Make(L"BUTTON", L"Logging / output", BS_GROUPBOX, IDC_GRP3);

    Make(L"STATIC", L"Source:", lbl, IDC_LBL_SRC);
    HWND hsrc = Make(WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL, IDC_SRC);
    for (const auto& h : g_loadedHistory) ComboBox_AddString(hsrc, h.c_str());
    Make(L"BUTTON", L"Browse...", btn, IDC_BROWSE_SRC);
    Make(L"STATIC", L"Remote destination:", lbl, IDC_LBL_REMOTE);
    Make(L"EDIT", L"", edit, IDC_REMOTE, WS_EX_CLIENTEDGE);
    Make(L"BUTTON", L"&Test", btn, IDC_TEST_REMOTE);
    Make(L"STATIC", L"", lbl | SS_ENDELLIPSIS, IDC_REMOTE_HINT);
    Make(L"STATIC", L"Base destination:", lbl, IDC_LBL_BASE);
    Make(L"EDIT", L"", edit, IDC_BASE, WS_EX_CLIENTEDGE);
    Make(L"BUTTON", L"Browse...", btn, IDC_BROWSE_BASE);
    Make(L"STATIC", L"Destination:", lbl, IDC_LBL_DST);
    Make(L"EDIT", L"", edit, IDC_DST, WS_EX_CLIENTEDGE);
    Make(L"BUTTON", L"Browse...", btn, IDC_BROWSE_DST);
    Make(L"BUTTON", L"Open", btn, IDC_OPEN_DST);

    Make(L"STATIC", L"Files:", lbl, IDC_LBL_FILES);
    Make(L"EDIT", L"*.*", edit, IDC_FILES, WS_EX_CLIENTEDGE);
    Make(L"STATIC", L"Exclude files:", lbl, IDC_LBL_XF);
    Make(L"EDIT", L"", edit, IDC_XF, WS_EX_CLIENTEDGE);
    Make(L"STATIC", L"Exclude dirs:", lbl, IDC_LBL_XD);
    Make(L"EDIT", L"", edit, IDC_XD, WS_EX_CLIENTEDGE);

    for (int i = 0; i < C_COUNT; ++i)
        Make(L"BUTTON", g_checks[i].label, WS_TABSTOP | BS_AUTOCHECKBOX, ChkId(i));

    Make(L"STATIC", L"/COPY:", lbl, IDC_LBL_COPY);
    HWND hc = Make(WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, IDC_COPY);
    for (const auto& m : g_copyModes) ComboBox_AddString(hc, m.label);
    ComboBox_SetCurSel(hc, 0);

    Make(L"BUTTON", L"/MT   Threads:", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_MT_CHK);
    Make(L"EDIT", L"3", edit | ES_NUMBER, IDC_MT, WS_EX_CLIENTEDGE);
    Make(L"STATIC", L"/R   Retries:", lbl, IDC_LBL_R);
    Make(L"EDIT", L"3", edit | ES_NUMBER, IDC_R, WS_EX_CLIENTEDGE);
    Make(L"STATIC", L"/W   Wait (sec):", lbl, IDC_LBL_W);
    Make(L"EDIT", L"5", edit | ES_NUMBER, IDC_W, WS_EX_CLIENTEDGE);

    Make(L"STATIC", L"Log file:", lbl, IDC_LBL_LOG);
    Make(L"EDIT", L"", edit, IDC_LOG, WS_EX_CLIENTEDGE);
    Make(L"BUTTON", L"Browse...", btn, IDC_BROWSE_LOG);
    Make(L"BUTTON", L"Append (/LOG+)", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_LOGAPPEND);

    Make(L"STATIC", L"Extra switches:", lbl, IDC_LBL_EXTRA);
    Make(L"EDIT", L"", edit, IDC_EXTRA, WS_EX_CLIENTEDGE);

    Make(L"STATIC", L"Command:", lbl, IDC_LBL_CMD);
    Make(L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL, IDC_CMD, WS_EX_CLIENTEDGE);

    Make(L"BUTTON", L"&Run  (F5)", btn | BS_DEFPUSHBUTTON, IDC_RUN);
    Make(L"BUTTON", L"&Stop  (Esc)", btn | WS_DISABLED, IDC_STOP);
    Make(L"BUTTON", L"&Copy Command", btn, IDC_COPYCMD);
    Make(L"BUTTON", L"&Load Profile...", btn, IDC_LOADPROF);
    Make(L"BUTTON", L"Sa&ve Profile...", btn, IDC_SAVEPROF);
    Make(L"BUTTON", L"Clear &Output", btn, IDC_CLEAR);
    Make(L"STATIC", L"Theme:", SS_LEFT | SS_NOPREFIX, IDC_LBL_THEME);
    HWND ht = Make(WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, IDC_THEME);
    for (const wchar_t* t : g_themeNames) ComboBox_AddString(ht, t);
    ComboBox_SetCurSel(ht, g.theme);
    Make(L"STATIC", L"About", SS_LEFT | SS_NOPREFIX | SS_NOTIFY, IDC_ABOUT);
    HWND hp = Make(PROGRESS_CLASSW, L"", PBS_SMOOTH, IDC_PROGRESS);
    SendMessageW(hp, PBM_SETRANGE32, 0, 1000);

    HWND ho = Make(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL |
                   WS_VSCROLL | WS_HSCROLL | WS_TABSTOP, IDC_OUTPUT, WS_EX_CLIENTEDGE);
    SendMessageW(ho, EM_SETLIMITTEXT, 0, 0);

    Make(STATUSCLASSNAMEW, L"", SBARS_SIZEGRIP, IDC_STATUS);

    // Tooltips
    g.hTip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                             CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                             g.hwnd, nullptr, g.hInst, nullptr);
    SendMessageW(g.hTip, TTM_SETMAXTIPWIDTH, 0, 420);
    SendMessageW(g.hTip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 20000);
    for (int i = 0; i < C_COUNT; ++i) AddTip(ChkId(i), g_checks[i].tip);
    AddTip(IDC_FILES, L"File names / wildcards to copy, space-separated (default *.*).");
    AddTip(IDC_XF, L"/XF - file names or wildcards to exclude, space-separated.\r\nQuote names containing spaces, e.g.  *.tmp \"Thumbs.db\"");
    AddTip(IDC_XD, L"/XD - directory names or full paths to exclude, space-separated.\r\nQuote names containing spaces, e.g.  node_modules \"$RECYCLE.BIN\"");
    AddTip(IDC_COPY, L"What to copy for each file: D=Data A=Attributes T=Timestamps\r\nS=Security (NTFS ACLs) O=Owner U=aUditing info.");
    AddTip(IDC_MT_CHK, L"Multi-threaded copy (1-128 threads; robocopy's own default is 8).\r\nMuch faster for many small files; per-file progress is not shown.");
    AddTip(IDC_R, L"Retries on failed copies. Robocopy's default is 1,000,000!");
    AddTip(IDC_W, L"Seconds to wait between retries. Robocopy's default is 30.");
    AddTip(IDC_LOG, L"Write status to a log file. Tick /TEE to also see output here.");
    AddTip(IDC_EXTRA, L"Any other switches, passed through verbatim\r\n(e.g. /DCOPY:DAT /IPG:50 /MAXAGE:7 /XA:SH /UNILOG:...).");
    AddTip(IDC_SRC, L"Source folder. The drop-down lists recently used sources.\r\nShift+Del removes the highlighted entry from the list.");
    AddTip(IDC_TEST_REMOTE, L"Check the remote PC before running: name lookup, SMB (port 445),\r\n"
                            L"access to the admin share, whether the destination exists, and\r\n"
                            L"write permission (creates and deletes a temporary file).");
    AddTip(IDC_REMOTE, L"Optional. A PC name or IP address, e.g. MYComputer or 10.1.2.3.\r\n"
                       L"Becomes \\\\MYComputer\\C$, and Base destination / Destination are\r\n"
                       L"placed under it: \\Temp\\SomeFolder -> \\\\MYComputer\\C$\\Temp\\SomeFolder.\r\n"
                       L"A drive letter (D:\\Data) maps to that drive's admin share (\\\\PC\\D$\\Data).\r\n"
                       L"Admin shares need local admin rights on the remote PC.");
    AddTip(IDC_BASE, L"Optional. When set, the destination is Base destination + Destination.\r\n"
                     L"e.g. C:\\Temp\\ + MyDocs  ->  C:\\Temp\\MyDocs\r\n"
                     L"Leave empty to copy to exactly what is in Destination.");
    AddTip(IDC_DST, L"Destination folder. If Base destination is set, enter a folder\r\n"
                    L"name/relative path here (e.g. MyDocs). A full path (C:\\... or \\\\server\\...)\r\n"
                    L"is always used as-is.");
    AddTip(IDC_OPEN_DST, L"Open the destination folder in File Explorer.");
    AddTip(IDC_ABOUT, L"About RoboCopyGUI (F1)");
    AddTip(IDC_THEME, L"Appearance: follow the Windows app setting, or force Light / Dark.");
    AddTip(IDC_CMD, L"The exact command that will run. Use Copy Command to paste it into a script.");
}

static void Layout() {
    HWND hs = Ctl(IDC_STATUS);
    SendMessageW(hs, WM_SIZE, 0, 0);
    RECT rs; GetWindowRect(hs, &rs);
    RECT rc; GetClientRect(g.hwnd, &rc);
    const int W = rc.right, H = rc.bottom - (rs.bottom - rs.top);

    const int m = S(10), gap = S(6), rowH = S(23), lblW = S(118), btnW = S(84), lblDy = S(4), lblH = S(18);
    HDWP dwp = BeginDeferWindowPos(80);
    auto Pos = [&](int id, int x, int y, int w, int h) {
        dwp = DeferWindowPos(dwp, Ctl(id), nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    };

    int y = m;
    // Source / destination rows
    Pos(IDC_LBL_SRC, m, y + lblDy, lblW, lblH);
    Pos(IDC_SRC, m + lblW, y, W - 2 * m - lblW - gap - btnW, S(300));   // height = drop-down list
    Pos(IDC_BROWSE_SRC, W - m - btnW, y, btnW, rowH);
    y += rowH + gap;
    {
        int remW = std::min(S(260), W - 2 * m - lblW - gap - btnW);
        Pos(IDC_LBL_REMOTE, m, y + lblDy, lblW, lblH);
        const int testW = S(64);
        Pos(IDC_REMOTE, m + lblW, y, remW, rowH);
        Pos(IDC_TEST_REMOTE, m + lblW + remW + gap, y, testW, rowH);
        int hintX = m + lblW + remW + gap + testW + S(10);
        Pos(IDC_REMOTE_HINT, hintX, y + lblDy, std::max(0, W - m - hintX), lblH);
        y += rowH + gap;
    }
    Pos(IDC_LBL_BASE, m, y + lblDy, lblW, lblH);
    Pos(IDC_BASE, m + lblW, y, W - 2 * m - lblW - gap - btnW, rowH);
    Pos(IDC_BROWSE_BASE, W - m - btnW, y, btnW, rowH);
    y += rowH + gap;
    const int openW = S(64);
    Pos(IDC_LBL_DST, m, y + lblDy, lblW, lblH);
    Pos(IDC_DST, m + lblW, y, W - 2 * m - lblW - 2 * gap - btnW - openW, rowH);
    Pos(IDC_OPEN_DST, W - m - btnW - gap - openW, y, openW, rowH);
    Pos(IDC_BROWSE_DST, W - m - btnW, y, btnW, rowH);
    y += rowH + gap;

    // Files / XF / XD row
    {
        int total = W - 2 * m - lblW;
        int cellW = (total - 2 * gap) / 3;
        int x0 = m + lblW;
        int cl = S(84);
        Pos(IDC_LBL_FILES, m, y + lblDy, lblW, lblH);
        Pos(IDC_FILES, x0, y, cellW, rowH);
        int x1 = x0 + cellW + gap;
        Pos(IDC_LBL_XF, x1 + S(6), y + lblDy, cl - S(6), lblH);
        Pos(IDC_XF, x1 + cl, y, cellW - cl, rowH);
        int x2 = x1 + cellW + gap;
        Pos(IDC_LBL_XD, x2 + S(6), y + lblDy, cl - S(6), lblH);
        Pos(IDC_XD, x2 + cl, y, W - m - x2 - cl, rowH);
    }
    y += rowH + gap + S(2);

    // Option groups
    const int rowsPerGroup = 7, rowStep = S(22);
    const int gH = S(22) + rowsPerGroup * rowStep + S(6);
    const int gW = (W - 2 * m - 3 * gap) / 4;
    int rowInGroup[4] = { 0, 0, 0, 0 };
    for (int gi = 0; gi < 4; ++gi) Pos(IDC_GRP0 + gi, m + gi * (gW + gap), y, gW, gH);
    auto GX = [&](int gi) { return m + gi * (gW + gap) + S(10); };
    auto GY = [&](int row) { return y + S(20) + row * rowStep; };
    const int itemW = gW - S(20), itemH = S(20);

    for (int i = 0; i < C_COUNT; ++i) {
        int gi = g_checks[i].group;
        Pos(ChkId(i), GX(gi), GY(rowInGroup[gi]++), itemW, itemH);
    }
    // Group 0 extra: /COPY combo
    Pos(IDC_LBL_COPY, GX(0), GY(6) + S(3), S(50), lblH);
    Pos(IDC_COPY, GX(0) + S(50), GY(6) - S(1), itemW - S(50), S(200));
    // Group 2 extras: MT / R / W
    {
        int lw = S(118), ew = std::max(S(40), std::min(S(60), itemW - lw));
        int r = rowInGroup[2];
        Pos(IDC_MT_CHK, GX(2), GY(r), lw, itemH);
        Pos(IDC_MT, GX(2) + lw, GY(r) - S(1), ew, S(21));
        Pos(IDC_LBL_R, GX(2) + S(17), GY(r + 1) + S(3), lw - S(17), lblH);
        Pos(IDC_R, GX(2) + lw, GY(r + 1) - S(1), ew, S(21));
        Pos(IDC_LBL_W, GX(2) + S(17), GY(r + 2) + S(3), lw - S(17), lblH);
        Pos(IDC_W, GX(2) + lw, GY(r + 2) - S(1), ew, S(21));
    }
    y += gH + gap + S(2);

    // Log row
    {
        int appW = S(122);
        Pos(IDC_LBL_LOG, m, y + lblDy, lblW, lblH);
        Pos(IDC_LOG, m + lblW, y, W - 2 * m - lblW - 2 * gap - btnW - appW, rowH);
        Pos(IDC_BROWSE_LOG, W - m - appW - gap - btnW, y, btnW, rowH);
        Pos(IDC_LOGAPPEND, W - m - appW + S(4), y + S(2), appW - S(4), itemH);
    }
    y += rowH + gap;
    Pos(IDC_LBL_EXTRA, m, y + lblDy, lblW, lblH);
    Pos(IDC_EXTRA, m + lblW, y, W - 2 * m - lblW, rowH);
    y += rowH + gap;
    Pos(IDC_LBL_CMD, m, y + lblDy, lblW, lblH);
    Pos(IDC_CMD, m + lblW, y, W - 2 * m - lblW, S(40));
    y += S(40) + gap + S(2);

    // Button row + progress
    {
        static const int ids[] = { IDC_RUN, IDC_STOP, IDC_COPYCMD, IDC_LOADPROF, IDC_SAVEPROF, IDC_CLEAR };
        static const int widths[] = { 80, 84, 108, 104, 104, 96 };
        int x = m;
        for (int i = 0; i < 6; ++i) {
            Pos(ids[i], x, y, S(widths[i]), S(27));
            x += S(widths[i]) + gap;
        }
        // Theme selector pinned to the right edge; progress bar fills the gap.
        int comboW = S(84), thLblW = S(44), aboutW = S(38);
        Pos(IDC_ABOUT, W - m - aboutW, y + S(5), aboutW, lblH);
        int thX = W - m - aboutW - S(12) - comboW - thLblW;
        Pos(IDC_LBL_THEME, thX, y + S(5), thLblW, lblH);
        Pos(IDC_THEME, thX + thLblW, y + S(2), comboW, S(150));
        Pos(IDC_PROGRESS, x + S(4), y + S(4), std::max(S(30), thX - gap - x - S(4)), S(19));
    }
    y += S(27) + gap;
    Pos(IDC_OUTPUT, m, y, W - 2 * m, std::max(S(60), H - m - y));

    EndDeferWindowPos(dwp);
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
static void CopyCommandToClipboard() {
    std::wstring s = L"robocopy " + BuildArgs();
    if (!OpenClipboard(g.hwnd)) return;
    EmptyClipboard();
    size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        memcpy(GlobalLock(hg), s.c_str(), bytes);
        GlobalUnlock(hg);
        if (!SetClipboardData(CF_UNICODETEXT, hg)) GlobalFree(hg);
    }
    CloseClipboard();
    SetStatus(L"Command copied to clipboard.");
}

static std::wstring ExpandPath(const std::wstring& raw) {
    std::wstring p = Trim(raw);
    if (p.size() >= 2 && p.front() == L'"' && p.back() == L'"') p = p.substr(1, p.size() - 2);
    wchar_t buf[MAX_PATH * 4];
    DWORD n = ExpandEnvironmentStringsW(p.c_str(), buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (n > 0 && n <= sizeof(buf) / sizeof(buf[0])) p = buf;
    return p;
}

static bool IsDirectory(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static void OpenFolder(const std::wstring& path) {
    HINSTANCE r = ShellExecuteW(g.hwnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32)
        MessageBoxW(g.hwnd, (L"Could not open:\r\n" + path).c_str(), APP_NAME, MB_ICONWARNING);
}

static void OpenDestination() {
    std::wstring dst = ExpandPath(EffectiveDest());
    if (dst.empty()) {
        MessageBoxW(g.hwnd, L"Enter a destination folder first.", APP_NAME, MB_ICONINFORMATION);
        SetFocus(Ctl(IDC_DST));
        return;
    }
    if (IsDirectory(dst)) { OpenFolder(dst); return; }

    // Not created yet (robocopy creates it on the first run): offer the nearest existing parent.
    std::wstring parent = dst;
    while (!parent.empty() && !IsDirectory(parent)) {
        size_t slash = parent.find_last_of(L"\\/");
        if (slash == std::wstring::npos || slash < 2) { parent.clear(); break; }
        parent.erase(slash);
        if (parent.size() == 2 && parent[1] == L':') parent += L"\\";
    }
    std::wstring msg = L"The destination folder does not exist yet:\r\n    " + dst +
                       L"\r\n\r\nRobocopy will create it when the job runs.";
    if (parent.empty()) {
        MessageBoxW(g.hwnd, msg.c_str(), APP_NAME, MB_ICONINFORMATION);
        return;
    }
    msg += L"\r\n\r\nOpen the nearest existing folder instead?\r\n    " + parent;
    if (MessageBoxW(g.hwnd, msg.c_str(), APP_NAME, MB_ICONQUESTION | MB_YESNO) == IDYES)
        OpenFolder(parent);
}

// ---------------------------------------------------------------------------
// About box
// ---------------------------------------------------------------------------
static std::wstring FileVersionString(const std::wstring& path) {
    DWORD dummy = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size) return L"";
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return L"";
    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) || !ffi) return L"";
    wchar_t b[64];
    swprintf_s(b, L"%u.%u.%u.%u", HIWORD(ffi->dwFileVersionMS), LOWORD(ffi->dwFileVersionMS),
               HIWORD(ffi->dwFileVersionLS), LOWORD(ffi->dwFileVersionLS));
    return b;
}

// __DATE__ ("Dec 12 2026") + __TIME__ -> "2026-12-12 16:20:05"
static std::wstring BuildTimestamp() {
    const char* d = __DATE__;
    const char* t = __TIME__;
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    int mon = 0;
    for (int i = 0; i < 12; ++i)
        if (strncmp(d, months + i * 3, 3) == 0) { mon = i + 1; break; }
    int day = atoi(d + 4), year = atoi(d + 7);
    wchar_t b[64];
    swprintf_s(b, L"%04d-%02d-%02d %hs", year, mon, day, t);
    return b;
}

static std::wstring CompilerString() {
    wchar_t b[96];
#if defined(__clang__)
    swprintf_s(b, L"Clang %d.%d.%d", __clang_major__, __clang_minor__, __clang_patchlevel__);
#elif defined(_MSC_VER)
    swprintf_s(b, L"MSVC %d.%02d.%05d", _MSC_FULL_VER / 10000000, (_MSC_FULL_VER / 100000) % 100,
               _MSC_FULL_VER % 100000);
#elif defined(__GNUC__)
    swprintf_s(b, L"GCC %d.%d.%d", __GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__);
#else
    swprintf_s(b, L"unknown compiler");
#endif
    std::wstring s = b;
#if defined(_M_ARM64) || defined(__aarch64__)
    s += L", ARM64";
#elif defined(_M_X64) || defined(__x86_64__)
    s += L", x64";
#elif defined(_M_IX86) || defined(__i386__)
    s += L", x86";
#endif
#if defined(_DEBUG)
    s += L", Debug";
#else
    s += L", Release";
#endif
    return s;
}

static std::wstring WindowsVersionString() {
    using fnRtlGetNtVersionNumbers = void (WINAPI*)(LPDWORD, LPDWORD, LPDWORD);
    DWORD major = 0, minor = 0, build = 0;
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        auto rtl = reinterpret_cast<fnRtlGetNtVersionNumbers>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetNtVersionNumbers")));
        if (rtl) { rtl(&major, &minor, &build); build &= ~0xF0000000u; }
    }
    wchar_t b[64];
    swprintf_s(b, L"%lu.%lu.%lu%ls", major, minor, build, build >= 22000 ? L" (Windows 11)" : L"");
    return b;
}

static std::wstring g_aboutText;   // kept for the "Copy details" button

static HRESULT CALLBACK AboutCallback(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LONG_PTR) {
    if (msg == TDN_HYPERLINK_CLICKED) {
        const wchar_t* href = reinterpret_cast<const wchar_t*>(lParam);
        if (wcscmp(href, L"settings") == 0) OpenFolder(g.cfgDir);
        else ShellExecuteW(hwnd, L"open", href, nullptr, nullptr, SW_SHOWNORMAL);
    } else if (msg == TDN_BUTTON_CLICKED && wParam == 100) {
        if (OpenClipboard(hwnd)) {
            EmptyClipboard();
            size_t bytes = (g_aboutText.size() + 1) * sizeof(wchar_t);
            if (HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
                memcpy(GlobalLock(hg), g_aboutText.c_str(), bytes);
                GlobalUnlock(hg);
                if (!SetClipboardData(CF_UNICODETEXT, hg)) GlobalFree(hg);
            }
            CloseClipboard();
        }
        return S_FALSE;    // keep the dialog open
    }
    return S_OK;
}

static void ShowAbout() {
    wchar_t sysdir[MAX_PATH];
    GetSystemDirectoryW(sysdir, MAX_PATH);
    std::wstring robo = std::wstring(sysdir) + L"\\robocopy.exe";
    std::wstring roboVer = FileVersionString(robo);

    g_aboutText =
        std::wstring(APP_NAME) + L" " + APP_VERSION + L"\r\n" +
        L"Author:     " + APP_AUTHOR + L"\r\n" +
        L"Built:      " + BuildTimestamp() + L"  (" + CompilerString() + L")\r\n" +
        L"Robocopy:   " + robo + (roboVer.empty() ? L"" : L"  v" + roboVer) + L"\r\n" +
        L"Windows:    " + WindowsVersionString() + L"\r\n" +
        L"Settings:   " + g.cfgPath + L"\r\n";

    std::wstring content =
        L"Author:  " + std::wstring(APP_AUTHOR) + L"\n" +
        L"Version:  " + APP_VERSION + L"\n" +
        L"Build date:  " + BuildTimestamp() + L"\n" +
        L"Compiler:  " + CompilerString() + L"\n\n" +
        L"Robocopy:  " + robo + (roboVer.empty() ? L"" : L"  (v" + roboVer + L")") + L"\n" +
        L"Windows:  " + WindowsVersionString() + L"\n" +
        L"Settings:  <a href=\"settings\">" + g.cfgPath + L"</a>";

    TASKDIALOG_BUTTON buttons[] = { { 100, L"Copy details" } };
    TASKDIALOGCONFIG tdc = { sizeof(tdc) };
    tdc.hwndParent = g.hwnd;
    tdc.hInstance = g.hInst;
    tdc.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW |
                  (g.hIcon ? TDF_USE_HICON_MAIN : 0);
    tdc.dwCommonButtons = TDCBF_OK_BUTTON;
    tdc.pszWindowTitle = L"About " APP_NAME;
    if (g.hIcon) tdc.hMainIcon = g.hIcon; else tdc.pszMainIcon = TD_INFORMATION_ICON;
    tdc.pszMainInstruction = APP_NAME L" " APP_VERSION;
    tdc.pszContent = content.c_str();
    tdc.pszFooter = L"A Win32 front-end for Robocopy.  "
                    L"<a href=\"https://learn.microsoft.com/windows-server/administration/windows-commands/robocopy\">"
                    L"Robocopy documentation</a>";
    tdc.pszFooterIcon = TD_INFORMATION_ICON;
    tdc.cButtons = 1;
    tdc.pButtons = buttons;
    tdc.pfCallback = AboutCallback;
    TaskDialogIndirect(&tdc, nullptr, nullptr, nullptr);
}

static void OnDropFiles(HDROP hd) {
    wchar_t path[MAX_PATH * 4];
    if (!DragQueryFileW(hd, 0, path, (UINT)(sizeof(path) / sizeof(path[0])))) { DragFinish(hd); return; }
    POINT pt; DragQueryPoint(hd, &pt);
    DragFinish(hd);

    auto RowHit = [&](int id) {
        RECT r; GetWindowRect(Ctl(id), &r);
        MapWindowPoints(nullptr, g.hwnd, (POINT*)&r, 2);
        return pt.y >= r.top - S(3) && pt.y <= r.bottom + S(3);
    };
    std::wstring p = path;
    DWORD attr = GetFileAttributesW(path);
    bool isDir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);

    if (RowHit(IDC_LOG) && !isDir) { SetText(IDC_LOG, p); return; }
    if (RowHit(IDC_REMOTE)) return;    // PC name field: nothing sensible to drop
    if (RowHit(IDC_BASE)) {
        if (!isDir) { size_t sl = p.find_last_of(L"\\/"); if (sl != std::wstring::npos) p = p.substr(0, sl); }
        SetText(IDC_BASE, p);
        UpdatePreview();
        return;
    }
    int target = RowHit(IDC_DST) ? IDC_DST : IDC_SRC;
    if (!isDir) {
        // Dropped a file: use its folder, and (for source) filter to that file.
        size_t slash = p.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            if (target == IDC_SRC) {
                std::wstring name = p.substr(slash + 1);
                std::wstring filter = name.find(L' ') != std::wstring::npos ? L"\"" + name + L"\"" : name;
                SetText(IDC_FILES, filter);
                g.filesFromDrop = filter;      // remembered so a later folder change can undo it
            }
            p = p.substr(0, slash);
        }
    }
    if (target == IDC_SRC && isDir) OnSourceFolderChanged();   // a folder replaces a dropped file's folder
    std::wstring rel;
    if (target == IDC_DST && RelativeToBase(p, rel)) p = rel;    // keep it relative to the base
    SetText(target, p);
    if (target == IDC_SRC) AddSourceHistory(p);
    UpdatePreview();
}

// ---------------------------------------------------------------------------
// Remote destination Test (runs on a worker thread; network calls can take seconds)
// ---------------------------------------------------------------------------
struct TestCtx { HWND hwnd; std::wstring host, root, dest; };

static std::wstring ErrorText(DWORD err) {
    wchar_t* msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, err, 0, reinterpret_cast<wchar_t*>(&msg), 0, nullptr);
    std::wstring t = msg ? Trim(msg) : L"";
    if (msg) LocalFree(msg);
    return L"error " + std::to_wstring(err) + (t.empty() ? L"" : L": " + t);
}

// Plain-language next step for the errors you typically hit with \\PC\C$.
static std::wstring ShareHint(DWORD err) {
    switch (err) {
    case ERROR_ACCESS_DENIED:
        return L"You need local admin rights on the remote PC. For a local (non-domain) account, "
               L"UAC remote restrictions also block admin shares.";
    case ERROR_BAD_NETPATH:
        return L"SMB is not reachable: PC off, firewall blocking File and Printer Sharing, or wrong name.";
    case ERROR_BAD_NET_NAME:
        return L"The share does not exist; admin shares (C$) may be disabled on that PC.";
    case ERROR_LOGON_FAILURE:
        return L"Your credentials were rejected by the remote PC.";
    case ERROR_SESSION_CREDENTIAL_CONFLICT:
        return L"You are already connected to that PC with different credentials (net use /delete).";
    default:
        return L"";
    }
}

// TCP connect with a timeout. Returns 0 on success, otherwise a WSA error (WSAETIMEDOUT on timeout).
static int ConnectWithTimeout(const ADDRINFOW* ai, DWORD timeoutMs) {
    SOCKET sk = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (sk == INVALID_SOCKET) return WSAGetLastError();
    u_long nonBlocking = 1;
    ioctlsocket(sk, FIONBIO, &nonBlocking);
    int result = 0;
    if (connect(sk, ai->ai_addr, (int)ai->ai_addrlen) == SOCKET_ERROR) {
        result = WSAGetLastError();
        if (result == WSAEWOULDBLOCK) {
            fd_set wr, ex;
            FD_ZERO(&wr); FD_ZERO(&ex);
            FD_SET(sk, &wr); FD_SET(sk, &ex);
            timeval tv = { (long)(timeoutMs / 1000), (long)((timeoutMs % 1000) * 1000) };
            int sel = select(0, nullptr, &wr, &ex, &tv);
            if (sel == 0) {
                result = WSAETIMEDOUT;
            } else if (sel == SOCKET_ERROR) {
                result = WSAGetLastError();
            } else if (FD_ISSET(sk, &wr)) {
                result = 0;
            } else {
                int soErr = 0, len = sizeof(soErr);
                getsockopt(sk, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &len);
                result = soErr ? soErr : WSAECONNREFUSED;
            }
        }
    }
    closesocket(sk);
    return result;
}

static std::wstring AddrText(const ADDRINFOW* ai) {
    wchar_t buf[64] = L"?";
    const void* addr = ai->ai_family == AF_INET6
        ? (const void*)&reinterpret_cast<const sockaddr_in6*>(ai->ai_addr)->sin6_addr
        : (const void*)&reinterpret_cast<const sockaddr_in*>(ai->ai_addr)->sin_addr;
    InetNtopW(ai->ai_family, addr, buf, 64);
    return buf;
}

static DWORD WINAPI TestProc(LPVOID param) {
    std::unique_ptr<TestCtx> c(static_cast<TestCtx*>(param));
    std::wstring out = L"--- Test remote destination: " + c->host + L" ---\r\n";
    std::wstring verdict;
    bool ok = true;
    auto line = [&](const wchar_t* step, const std::wstring& text) {
        wchar_t b[32];
        swprintf_s(b, L"  %-13ls", step);
        out += b + text + L"\r\n";
    };
    auto ms = [](ULONGLONG t0) { return L" (" + std::to_wstring(GetTickCount64() - t0) + L" ms)"; };

    WSADATA wsa;
    bool wsaOk = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;

    // 1. Name resolution
    ADDRINFOW hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    ADDRINFOW* addrs = nullptr;
    ULONGLONG t0 = GetTickCount64();
    int gai = wsaOk ? GetAddrInfoW(c->host.c_str(), L"445", &hints, &addrs) : WSANOTINITIALISED;
    if (gai != 0 || !addrs) {
        line(L"Name lookup:", L"FAILED - " + c->host + L" could not be resolved (" + ErrorText((DWORD)gai) + L")" + ms(t0));
        ok = false;
        verdict = L"name not found (check spelling, DNS, or use the IP address)";
    } else {
        std::wstring list;
        int count = 0;
        for (ADDRINFOW* a = addrs; a && count < 4; a = a->ai_next, ++count)
            list += (list.empty() ? L"" : L", ") + AddrText(a);
        line(L"Name lookup:", L"OK - " + list + ms(t0));
    }

    // 2. SMB port 445 (more reliable than ping, which is often blocked)
    if (ok) {
        t0 = GetTickCount64();
        int lastErr = 0;
        std::wstring via;
        for (ADDRINFOW* a = addrs; a; a = a->ai_next) {
            lastErr = ConnectWithTimeout(a, 3000);
            if (lastErr == 0) { via = AddrText(a); break; }
        }
        if (!via.empty()) {
            line(L"SMB (445):", L"OK - " + via + L" accepted a connection" + ms(t0));
        } else {
            line(L"SMB (445):", L"FAILED - " + std::wstring(lastErr == WSAETIMEDOUT ? L"no response within 3 s"
                                                                                    : ErrorText((DWORD)lastErr)) + ms(t0));
            ok = false;
            verdict = L"PC is offline, or a firewall is blocking File and Printer Sharing (TCP 445)";
        }
    }
    if (addrs) FreeAddrInfoW(addrs);
    if (wsaOk) WSACleanup();

    // 3. Admin share access
    if (ok) {
        t0 = GetTickCount64();
        std::wstring share = c->root + L"\\";
        DWORD attr = GetFileAttributesW(share.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) {
            DWORD err = GetLastError();
            line(L"Share:", L"FAILED - " + c->root + L"  " + ErrorText(err) + ms(t0));
            std::wstring hint = ShareHint(err);
            if (!hint.empty()) line(L"", hint);
            ok = false;
            verdict = L"cannot open " + c->root;
        } else {
            line(L"Share:", L"OK - " + c->root + ms(t0));
        }
    }

    // 4. Destination folder + write permission (in the deepest folder that exists)
    if (ok && !c->dest.empty()) {
        std::wstring probe = c->dest;
        while (probe.size() > c->root.size() && !IsDirectory(probe)) {
            size_t slash = probe.find_last_of(L'\\');
            if (slash == std::wstring::npos || slash < c->root.size()) { probe = c->root; break; }
            probe.erase(slash);
        }
        if (_wcsicmp(probe.c_str(), c->dest.c_str()) == 0)
            line(L"Destination:", L"OK - " + c->dest + L" exists");
        else
            line(L"Destination:", L"OK - " + c->dest + L" does not exist yet; robocopy will create it");

        std::wstring testFile = probe + L"\\~RoboCopyGUI_write_test_" + std::to_wstring(GetTickCount64()) + L".tmp";
        HANDLE h = CreateFileW(testFile.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);   // deleted on close
            line(L"Write test:", L"OK - can create files in " + probe);
        } else {
            DWORD err = GetLastError();
            line(L"Write test:", L"FAILED - " + probe + L"  " + ErrorText(err));
            ok = false;
            verdict = L"no write permission in " + probe;
        }
    }

    out += ok ? L"  Result:      READY - the destination is reachable and writable\r\n\r\n"
              : L"  Result:      NOT READY - " + verdict + L"\r\n\r\n";
    auto* report = new std::wstring(std::move(out));
    if (!PostMessageW(c->hwnd, WM_APP_TEST, ok ? 1 : 0, (LPARAM)report)) delete report;
    return 0;
}

static void StartRemoteTest() {
    if (g.testing) return;
    bool hostOnly = true;
    std::wstring spec = RemoteSpec(&hostOnly);
    if (spec.empty()) {
        MessageBoxW(g.hwnd, L"Enter a PC name or IP address in Remote destination first.", APP_NAME, MB_ICONINFORMATION);
        SetFocus(Ctl(IDC_REMOTE));
        return;
    }
    auto* ctx = new TestCtx;
    ctx->hwnd = g.hwnd;
    ctx->host = spec.substr(0, spec.find_first_of(L"\\/"));
    ctx->root = RemoteRoot();
    std::wstring dest = EffectiveDest();
    // Only probe the destination if it actually lives on this remote share.
    if (dest.size() > ctx->root.size() && _wcsnicmp(dest.c_str(), ctx->root.c_str(), ctx->root.size()) == 0)
        ctx->dest = dest;

    HANDLE th = CreateThread(nullptr, 0, TestProc, ctx, 0, nullptr);
    if (!th) { delete ctx; return; }
    CloseHandle(th);
    g.testing = true;
    EnableWindow(Ctl(IDC_TEST_REMOTE), FALSE);
    EnableWindow(Ctl(IDC_RUN), FALSE);      // Run waits for the Test (see StartRobocopy)
    SetStatus(L"Testing " + ctx->host + L"...");
}

static void OnCommand(int id, int code) {
    // Remote destination is deliberately NOT persisted (starts empty each session).
    // Persist destination fields as soon as the user leaves them, so a crash, logoff
    // or shutdown can't lose them.
    if (code == EN_KILLFOCUS && (id == IDC_BASE || id == IDC_DST)) {
        SaveAppSettings();
        return;
    }
    if (id == IDC_THEME) {
        if (code == CBN_SELCHANGE) {
            int sel = ComboBox_GetCurSel(Ctl(IDC_THEME));
            if (sel >= 0 && sel < 3 && sel != g.theme) {
                g.theme = sel;
                ApplyTheme();
                SaveAppSettings();
                SetStatus(std::wstring(L"Theme: ") + g_themeNames[sel]);
            }
        }
        return;
    }
    if (id == IDC_ABOUT) { if (code == STN_CLICKED) ShowAbout(); return; }
    if (id == IDC_SRC && code == CBN_SELCHANGE) {
        // The edit part isn't updated yet when CBN_SELCHANGE arrives; copy the item text now.
        HWND cb = Ctl(IDC_SRC);
        int sel = ComboBox_GetCurSel(cb);
        if (sel != CB_ERR) {
            int len = ComboBox_GetLBTextLen(cb, sel);
            std::wstring t(std::max(len, 0), L'\0');
            if (len > 0) SendMessageW(cb, CB_GETLBTEXT, sel, (LPARAM)&t[0]);
            SetWindowTextW(cb, t.c_str());
        }
        OnSourceFolderChanged();
    }
    if (id == IDC_SRC && code == CBN_EDITCHANGE) OnSourceFolderChanged();
    // Live preview on any input change
    if (id != IDC_CMD && id != IDC_OUTPUT &&
        (code == EN_CHANGE || code == CBN_SELCHANGE || (code == CBN_EDITCHANGE && id == IDC_SRC) || (code == BN_CLICKED && (id >= IDC_CHK_BASE || id == IDC_MT_CHK || id == IDC_LOGAPPEND)))) {
        if (code == BN_CLICKED && id >= IDC_CHK_BASE) {
            int idx = id - IDC_CHK_BASE;
            if (idx == C_MIR) {
                static const int sub[3] = { C_S, C_E, C_PURGE };
                if (IsChecked(id)) {
                    // Remember what /MIR is about to switch off...
                    for (int k = 0; k < 3; ++k) g.preMir[k] = IsChecked(ChkId(sub[k]));
                    g.preMirValid = true;
                } else {
                    // ...and put it back. With nothing remembered (e.g. /MIR came from a
                    // profile), fall back to /E so subfolders are still copied.
                    bool restore[3] = { false, true, false };
                    if (g.preMirValid) for (int k = 0; k < 3; ++k) restore[k] = g.preMir[k];
                    if (!restore[0] && !restore[1]) restore[1] = true;
                    EnableWindow(Ctl(ChkId(C_S)), TRUE);
                    EnableWindow(Ctl(ChkId(C_E)), TRUE);
                    EnableWindow(Ctl(ChkId(C_PURGE)), TRUE);
                    for (int k = 0; k < 3; ++k) SetChecked(ChkId(sub[k]), restore[k]);
                    g.preMirValid = false;
                }
            }
            if (IsChecked(id)) {
                // Mutually exclusive groups
                auto only = [&](std::initializer_list<int> set) {
                    for (int o : set) if (o != idx) SetChecked(ChkId(o), false);
                };
                if (idx == C_MOV || idx == C_MOVE) only({ C_MOV, C_MOVE });
                if (idx == C_Z || idx == C_ZB || idx == C_B) only({ C_Z, C_ZB, C_B });
                if (idx == C_S || idx == C_E) only({ C_S, C_E });
            }
        }
        if (id == IDC_LOG || code == BN_CLICKED) UpdateEnableStates();
        UpdatePreview();
    }

    switch (id) {
    case IDC_BROWSE_BASE: {
        std::wstring p = EffectiveBase();
        if (PickFolder(p)) {
            // With a remote PC set, store the part under \\PC\C$ (e.g. \Temp\SomeFolder).
            std::wstring root = RemoteRoot(), rel;
            if (!root.empty() && RelativeTo(root, p, rel)) p = L"\\" + rel;
            SetText(IDC_BASE, p);
            UpdatePreview();
        }
        break;
    }
    case IDC_BROWSE_SRC:
    case IDC_BROWSE_DST: {
        int target = (id == IDC_BROWSE_SRC) ? IDC_SRC : IDC_DST;
        std::wstring p = (target == IDC_DST) ? EffectiveDest() : GetText(target);
        if (target == IDC_DST && !IsDirectory(ExpandPath(p)) && BaseInUse())
            p = EffectiveBase();      // start in the base (\\PC\C$\... when Remote is set) if the target doesn't exist yet
        if (PickFolder(p)) {
            std::wstring rel;
            if (target == IDC_DST && RelativeToBase(p, rel)) p = rel;
            if (target == IDC_SRC) OnSourceFolderChanged();
            SetText(target, p);
            if (target == IDC_SRC) AddSourceHistory(p);
            UpdatePreview();
        }
        break;
    }
    case IDC_OPEN_DST: OpenDestination(); break;
    case IDC_TEST_REMOTE: StartRemoteTest(); break;
    case IDC_BROWSE_LOG: {
        std::wstring p = GetText(IDC_LOG);
        if (PickFile(true, L"Log files (*.log;*.txt)\0*.log;*.txt\0All files (*.*)\0*.*\0", L"log", p))
            SetText(IDC_LOG, p);
        break;
    }
    case IDC_RUN:   if (!g.running) StartRobocopy(); break;
    case IDC_STOP:  StopRobocopy(); break;
    case IDC_COPYCMD: CopyCommandToClipboard(); break;
    case IDC_CLEAR:
        SetText(IDC_OUTPUT, L"");
        SendMessageW(Ctl(IDC_PROGRESS), PBM_SETPOS, 0, 0);
        break;
    case IDC_SAVEPROF: {
        std::wstring p;
        if (PickFile(true, L"RoboCopyGUI profiles (*.json)\0*.json\0All files (*.*)\0*.*\0", L"json", p))
            SetStatus(SaveProfile(p) ? L"Profile saved: " + p : L"Could not save profile: " + p);
        break;
    }
    case IDC_LOADPROF: {
        std::wstring p;
        if (PickFile(false, L"RoboCopyGUI profiles (*.json)\0*.json\0All files (*.*)\0*.*\0", L"json", p)) {
            switch (LoadProfile(p)) {
            case ProfileLoad::Ok:
                SetStatus(L"Profile loaded: " + p);
                break;
            case ProfileLoad::Unreadable:
                MessageBoxW(g.hwnd, (L"Could not open the file (in use or no access):\r\n" + p).c_str(),
                            APP_NAME, MB_ICONWARNING);
                break;
            case ProfileLoad::NotJson:
                MessageBoxW(g.hwnd, (L"The file is not valid JSON:\r\n" + p).c_str(), APP_NAME, MB_ICONWARNING);
                break;
            case ProfileLoad::NotProfile:
                MessageBoxW(g.hwnd, (L"This JSON file is not a RoboCopyGUI profile (it has no \"options\" "
                                     L"section). Nothing was changed.\r\n" + p).c_str(), APP_NAME, MB_ICONWARNING);
                break;
            }
        }
        break;
    }
    }
}

// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        g.hwnd = hwnd;
        g.dpi = GetDpiForWindow(hwnd);
        CreateControls();
        CreateFonts();
        DragAcceptFiles(hwnd, TRUE);
        // When running as administrator, Windows blocks drag-drop messages from the
        // (non-elevated) Explorer. Let just these three through for this window.
        ChangeWindowMessageFilterEx(hwnd, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(hwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(hwnd, 0x0049 /*WM_COPYGLOBALDATA*/, MSGFLT_ALLOW, nullptr);
        ApplyOptions(&g_loadedOptions);
        SetRunningUI(false);
        ApplyTheme();
        SetStatus(g.startupNote.empty() ? L"Ready  -  settings: " + g.cfgPath : g.startupNote);
        return 0;

    case WM_SIZE:
        Layout();
        if (wParam == SIZE_RESTORED) GetWindowRect(hwnd, &g.normalRect);
        return 0;

    case WM_MOVE:
        if (!IsZoomed(hwnd) && !IsIconic(hwnd)) GetWindowRect(hwnd, &g.normalRect);
        return 0;

    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wParam, &rc, g.brBg ? g.brBg : GetSysColorBrush(COLOR_BTNFACE));
        return 1;
    }

    case WM_SETTINGCHANGE:
        // Windows light/dark app-mode toggle
        if (g.theme == THEME_SYSTEM && lParam && wcscmp((LPCWSTR)lParam, L"ImmersiveColorSet") == 0)
            ApplyTheme();
        break;

    case WM_SYSCOLORCHANGE:
        if (!g.dark) ApplyTheme();
        break;

    case WM_DRAWITEM: {
        auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (dis->CtlID == IDC_STATUS) {
            FillRect(dis->hDC, &dis->rcItem, g.brBg);
            SetBkMode(dis->hDC, TRANSPARENT);
            SetTextColor(dis->hDC, g.clrText);
            HGDIOBJ old = SelectObject(dis->hDC, g.font);
            RECT r = dis->rcItem;
            r.left += S(4);
            DrawTextW(dis->hDC, g.statusText.c_str(), -1, &r,
                      DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(dis->hDC, old);
            return TRUE;
        }
        break;
    }

    case WM_GETMINMAXINFO: {
        // ~640 x 940 (at 100%) is what the layout needs with a small output pane, but
        // never more than the monitor's usable area: at 150% on a 1080p laptop a larger
        // minimum would push the bottom of the window under the taskbar.
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        UINT dpi = GetDpiForWindow(hwnd);
        if (!dpi) dpi = g.dpi;
        int minW = MulDiv(940, (int)dpi, 96), minH = MulDiv(640, (int)dpi, 96);
        MONITORINFO mi = { sizeof(mi) };
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            minW = std::min(minW, (int)(mi.rcWork.right - mi.rcWork.left));
            minH = std::min(minH, (int)(mi.rcWork.bottom - mi.rcWork.top));
        }
        mmi->ptMinTrackSize.x = minW;
        mmi->ptMinTrackSize.y = minH;
        return 0;
    }

    case WM_DPICHANGED: {
        g.dpi = HIWORD(wParam);
        CreateFonts();
        {   // title-bar/taskbar icon at the new monitor's size
            int cx = GetSystemMetricsForDpi(SM_CXSMICON, g.dpi), cy = GetSystemMetricsForDpi(SM_CYSMICON, g.dpi);
            HICON sm = (HICON)LoadImageW(g.hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
            if (sm) {
                SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)sm);
                if (g.hIconSmDpi) DestroyIcon(g.hIconSmDpi);
                g.hIconSmDpi = sm;
            }
        }
        const RECT* r = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        Layout();
        return 0;
    }

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        if (g.dark) {
            HDC dc = (HDC)wParam;
            bool out = (HWND)lParam == Ctl(IDC_OUTPUT);
            SetTextColor(dc, out ? g.clrOutText : g.clrText);
            SetBkColor(dc, out ? g.clrOutBg : g.clrEditBg);
            return (LRESULT)(out ? g.brOut : g.brEdit);
        }
        break;

    case WM_CTLCOLORSTATIC: {
        // Sent by labels, check boxes, group boxes, and read-only/disabled edits.
        HWND c = (HWND)lParam;
        HDC dc = (HDC)wParam;
        if (c == Ctl(IDC_REMOTE_HINT)) {
            SetTextColor(dc, g.clrGray);
            SetBkColor(dc, g.clrBg);
            return (LRESULT)g.brBg;
        }
        if (c == Ctl(IDC_ABOUT)) {
            SetTextColor(dc, g.dark ? RGB(110, 170, 255) : GetSysColor(COLOR_HOTLIGHT));
            SetBkColor(dc, g.clrBg);
            return (LRESULT)g.brBg;
        }
        wchar_t cls[16] = {};
        GetClassNameW(c, cls, 16);
        if (_wcsicmp(cls, L"Edit") == 0) {
            bool out = c == Ctl(IDC_OUTPUT);
            // Light mode: only the read-only panes get a window-coloured background.
            if (!g.dark && !out && c != Ctl(IDC_CMD)) break;
            SetTextColor(dc, IsWindowEnabled(c) ? (out ? g.clrOutText : g.clrText) : g.clrGray);
            SetBkColor(dc, out ? g.clrOutBg : g.clrEditBg);
            return (LRESULT)(out ? g.brOut : g.brEdit);
        }
        if (!g.dark) break;
        SetTextColor(dc, IsWindowEnabled(c) ? g.clrText : g.clrGray);
        SetBkColor(dc, g.clrBg);
        return (LRESULT)g.brBg;
    }

    case WM_SETCURSOR:
        if ((HWND)wParam == Ctl(IDC_ABOUT)) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;

    case WM_CTLCOLORBTN:
        if (g.dark) return (LRESULT)g.brBg;   // avoids light corners around dark buttons
        break;

    case WM_COMMAND:
        OnCommand(LOWORD(wParam), HIWORD(wParam));
        return 0;

    case WM_DROPFILES:
        if (!g.running) OnDropFiles((HDROP)wParam);
        else DragFinish((HDROP)wParam);
        return 0;

    case WM_TIMER:
        if (wParam == RUN_TIMER) { PollRun(); return 0; }
        break;

    case WM_APP_TEST: {
        std::unique_ptr<std::wstring> report(reinterpret_cast<std::wstring*>(lParam));
        g.testing = false;
        EnableWindow(Ctl(IDC_TEST_REMOTE), !g.running);
        EnableWindow(Ctl(IDC_RUN), !g.running);
        AppendOutput(*report);
        // The report's "Result:" line doubles as the status text.
        size_t pos = report->rfind(L"Result:");
        std::wstring result = pos == std::wstring::npos ? std::wstring() : Trim(report->substr(pos + 7));
        SetStatus(L"Test: " + result);
        MessageBeep(wParam ? MB_OK : MB_ICONWARNING);
        return 0;
    }

    case WM_APP_DONE:
        PollRun();          // reader finished: pick up the last output and finish promptly
        return 0;

    case WM_QUERYENDSESSION:
        return TRUE;

    case WM_ENDSESSION:
        // Logoff/shutdown/restart: WM_CLOSE is never sent, so save here.
        if (wParam) { SaveAppSettings(); g.closing = true; }
        return 0;

    case WM_CLOSE:
        if (g.running) {
            if (MessageBoxW(hwnd, L"Robocopy is still running. Stop it and exit?", L"RoboCopyGUI",
                            MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES)
                return 0;
            g.stopRequested = true;
            TerminateProcess(g.hProcess, 16);
            if (g.hReader && WaitForSingleObject(g.hReader, 3000) == WAIT_TIMEOUT) {
                CancelSynchronousIo(g.hReader);
                WaitForSingleObject(g.hReader, 1000);
            }
        }
        SaveAppSettings();
        g.closing = true;
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY: {
        g.closing = true;
        KillTimer(hwnd, RUN_TIMER);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static bool AnyDropDownOpen() {
    for (int id : { IDC_SRC, IDC_COPY, IDC_THEME })
        if (HWND cb = Ctl(id); cb && SendMessageW(cb, CB_GETDROPPEDSTATE, 0, 0)) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
    // Report missing media (empty card reader, removed USB drive) as normal errors
    // instead of letting Windows pop up "There is no disk in the drive".
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS | ICC_BAR_CLASSES | ICC_WIN95_CLASSES };
    InitCommonControlsEx(&icc);

    g.hInst = hInst;
    InitializeCriticalSection(&g_outLock);
    InitDarkModeApis();
    InitSettings();     // creates %USERPROFILE%\RoboCopyGUI\RoboCopyGUI.json if missing

    // Job object: if RoboCopyGUI dies, robocopy dies with it.
    g.hJob = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(g.hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;            // painted in WM_ERASEBKGND (theme-aware)
    wc.lpszClassName = L"RoboCopyGUIWindow";
    // App icon from RoboCopyGUI.rc, scaled for the system DPI. If the exe was built
    // without the .rc, fall back to the generic application icon.
    // (Not named "small": the Windows SDK's rpcndr.h has "#define small char".)
    HICON iconLarge = nullptr, iconSmall = nullptr;
    LoadIconMetric(hInst, MAKEINTRESOURCEW(IDI_APPICON), LIM_LARGE, &iconLarge);
    LoadIconMetric(hInst, MAKEINTRESOURCEW(IDI_APPICON), LIM_SMALL, &iconSmall);
    if (!iconLarge) iconLarge = LoadIconW(nullptr, IDI_APPLICATION);
    if (!iconSmall) iconSmall = iconLarge;
    wc.hIcon = iconLarge;
    wc.hIconSm = iconSmall;
    g.hIcon = iconLarge;
    RegisterClassExW(&wc);

    // Create directly at the saved rect so the window starts on the right monitor
    // at the right DPI (no WM_DPICHANGED rescale of the saved size).
    const RECT r = g.normalRect;
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"RoboCopyGUI - Robocopy front-end",
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                r.left, r.top, r.right - r.left, r.bottom - r.top,
                                nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 1;
    g.normalRect = r;
    bool normalShow = nShow == SW_SHOWNORMAL || nShow == SW_SHOWDEFAULT || nShow == SW_SHOW;
    ShowWindow(hwnd, (g.maximized && normalShow) ? SW_SHOWMAXIMIZED : nShow);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_F1 && (msg.hwnd == hwnd || IsChild(hwnd, msg.hwnd))) {
            ShowAbout();
            continue;
        }
        // Shift+Del while the Source drop-down is open removes the highlighted history entry.
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_DELETE && (GetKeyState(VK_SHIFT) & 0x8000)) {
            HWND cb = GetDlgItem(hwnd, IDC_SRC);
            if (cb && (msg.hwnd == cb || IsChild(cb, msg.hwnd)) && SendMessageW(cb, CB_GETDROPPEDSTATE, 0, 0)) {
                COMBOBOXINFO cbi = { sizeof(cbi) };
                int sel = GetComboBoxInfo(cb, &cbi) && cbi.hwndList
                              ? (int)SendMessageW(cbi.hwndList, LB_GETCURSEL, 0, 0) : CB_ERR;
                if (sel != CB_ERR && sel != LB_ERR) {
                    std::wstring keep = GetText(IDC_SRC);
                    ComboBox_DeleteString(cb, sel);
                    SetWindowTextW(cb, keep.c_str());
                    SaveAppSettings();
                }
                continue;
            }
        }
        if (msg.message == WM_KEYDOWN && (msg.wParam == VK_F5 || msg.wParam == VK_ESCAPE) &&
            (msg.hwnd == hwnd || IsChild(hwnd, msg.hwnd)) && !AnyDropDownOpen()) {
            // With a drop-down open, Esc/F5 belong to it (Esc closes it), so they fall through.
            if (msg.wParam == VK_F5) {
                SendMessageW(hwnd, WM_COMMAND, IDC_RUN, 0);
                continue;
            }
            if (g.running) {            // Esc stops a copy only after confirmation
                if (MessageBoxW(hwnd, L"Stop the current robocopy job?", APP_NAME,
                                MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) == IDYES)
                    StopRobocopy();
                continue;
            }
            // Not running: let Esc through untouched.
        }
        if (IsDialogMessageW(hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g.font) DeleteObject(g.font);
    if (g.mono) DeleteObject(g.mono);
    if (g.fontLink) DeleteObject(g.fontLink);
    if (g.hIconSmDpi) DestroyIcon(g.hIconSmDpi);
    if (g.brBg) DeleteObject(g.brBg);
    if (g.brEdit) DeleteObject(g.brEdit);
    if (g.brOut) DeleteObject(g.brOut);
    if (g.hJob) CloseHandle(g.hJob);
    CoUninitialize();
    return (int)msg.wParam;
}
