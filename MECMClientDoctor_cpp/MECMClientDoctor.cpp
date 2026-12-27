// MECMClientDoctor.cpp - Examines the MECM (SCCM/ConfigMgr) client on a PC and helps repair it.
//
// Examining is read-only. A fix only runs after you confirm it, and only on the
// PC that was just examined. Everything done is added to History.log.
//
// How it connects, always with the account it is running under:
//   - WMI (port 135 plus dynamic RPC ports): most checks, and running repairs.
//   - Port 445: services, the client's log files, and command output.
//   - PsExec, if you have it: runs repairs when WMI itself is broken.
//
//   MECMClientDoctor.exe [PC]
//
// Build: open MECMClientDoctor.vcxproj, or run build.bat from an
//        "x64 Native Tools Command Prompt for VS".

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <commctrl.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <ole2.h>
#include <oleauto.h>
#include <wbemidl.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cwctype>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "resource.h"

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "wbemuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")
#endif

using std::wstring;
using std::vector;

static const wchar_t kAppName[] = L"MECM Client Doctor";
static const wchar_t kVersion[] = L"1.0.0";
static const wchar_t kAuthor[]  = L"Glenn Madine";

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static wstring Lower(wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}
static wstring Upper(wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(towupper(c));
    return s;
}
static wstring Trim(const wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}
static std::string ToUtf8(const wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string r(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &r[0], n, nullptr, nullptr);
    return r;
}
static wstring FromUtf8(const std::string& s) {
    if (s.empty()) return wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    wstring r(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &r[0], n);
    return r;
}

static wstring TimeText(const SYSTEMTIME& t) {
    wchar_t b[32];
    swprintf(b, 32, L"%04d-%02d-%02d %02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    return b;
}

// PC names: letters, digits, dash, underscore, dot. Nothing else is accepted,
// so a name is always safe to use in a path, a query or a command line.
static bool ValidPcName(const wstring& s) {
    if (s.empty() || s.size() > 253 || s[0] == L'-' || s[0] == L'.') return false;
    for (wchar_t c : s)
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'-' || c == L'_' || c == L'.')) return false;
    return true;
}

static bool IsIpAddress(const wstring& s) {
    IN_ADDR a;
    return InetPtonW(AF_INET, s.c_str(), &a) == 1;
}
// True when the name can't be compared with what the PC calls itself.
static bool NoNameCheck(const wstring& s) { return IsIpAddress(s) || Upper(s) == L"LOCALHOST"; }
static wstring ShortName(const wstring& s) {
    if (IsIpAddress(s)) return s;
    return s.substr(0, s.find(L'.'));
}
// NetBIOS names stop at 15 characters, so that is all we can compare safely.
static bool SamePc(const wstring& a, const wstring& b) {
    return Upper(ShortName(a)).substr(0, 15) == Upper(ShortName(b)).substr(0, 15);
}

// Reads the last 'most' bytes of a file that may still be in use.
static DWORD ReadTail(const wstring& path, size_t most, std::string& out, long long* size = nullptr, long long from = -1) {
    out.clear();
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    LARGE_INTEGER n = {}, at = {};
    DWORD e = 0;
    if (!GetFileSizeEx(f, &n)) e = GetLastError();
    else {
        if (size) *size = n.QuadPart;
        if (from > n.QuadPart) from = 0;                    // the log was started over
        at.QuadPart = std::max(from >= 0 ? from : 0LL, n.QuadPart - static_cast<long long>(most));
        if (at.QuadPart < 0) at.QuadPart = 0;
        if (!SetFilePointerEx(f, at, nullptr, FILE_BEGIN)) e = GetLastError();
        vector<char> buf(65536);
        DWORD got = 0;
        while (!e && out.size() < most) {
            if (!ReadFile(f, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) { e = GetLastError(); break; }
            if (!got) break;
            out.append(buf.data(), got);
        }
    }
    CloseHandle(f);
    return e;
}
static wstring LogText(const std::string& s) {              // client logs are UTF-8, older ones ANSI
    if (s.empty()) return wstring();
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), static_cast<int>(s.size()), nullptr, 0)) return FromUtf8(s);
    int n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    wstring r(static_cast<size_t>(n), L'\0');
    if (n) MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), &r[0], n);
    return r;
}
static bool FileExists(const wstring& f) {
    DWORD a = GetFileAttributesW(f.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// ---------------------------------------------------------------------------
// Settings: %USERPROFILE%\MECMClientDoctor\MECMClientDoctor.json
// ---------------------------------------------------------------------------

struct Settings {
    bool dark = true;
    int width = 1280, height = 840;
    bool maximized = false;
    int minFreeGB = 5;
    int logDays = 3;
    wstring psexecPath;                     // blank = look next to this program and on the PATH
    wstring logViewer;                      // blank = CMLogView.exe or CMTrace.exe if found, else the Windows default
    wstring reinstallCommand;               // blank = the reinstall fix is off. {SITE} becomes the PC's site code
};
static Settings g_set;
static FILETIME g_setTime = {};
static bool g_setBroken = false;            // the file has a typo: leave it alone

// Parses one flat JSON object into key -> value text. Returns false on a syntax error.
static bool ParseFlatJson(const wstring& s, std::map<wstring, wstring>& out) {
    size_t i = 0;
    auto ws = [&] { while (i < s.size() && iswspace(s[i])) ++i; };
    auto str = [&](wstring& r) -> bool {
        if (i >= s.size() || s[i] != L'"') return false;
        for (++i; i < s.size(); ++i) {
            if (s[i] == L'"') { ++i; return true; }
            if (s[i] != L'\\') { r += s[i]; continue; }
            if (++i >= s.size()) return false;
            switch (s[i]) {
            case L'n': r += L'\n'; break;
            case L't': r += L'\t'; break;
            case L'r': r += L'\r'; break;
            case L'b': case L'f': break;
            case L'"': case L'\\': case L'/': r += s[i]; break;
            case L'u':
                if (i + 4 >= s.size()) return false;
                r += static_cast<wchar_t>(wcstoul(s.substr(i + 1, 4).c_str(), nullptr, 16));
                i += 4;
                break;
            default: return false;                  // e.g. a single \ in a path
            }
        }
        return false;
    };
    ws();
    if (i >= s.size() || s[i++] != L'{') return false;
    ws();
    if (i < s.size() && s[i] == L'}') return true;
    for (;;) {
        wstring k, v;
        ws();
        if (!str(k)) return false;
        ws();
        if (i >= s.size() || s[i++] != L':') return false;
        ws();
        if (i < s.size() && s[i] == L'"') { if (!str(v)) return false; }
        else {
            while (i < s.size() && s[i] != L',' && s[i] != L'}' && !iswspace(s[i])) v += s[i++];
            if (v.empty() || v[0] == L'{' || v[0] == L'[') return false;
        }
        out[k] = v;
        ws();
        if (i >= s.size()) return false;
        if (s[i] == L'}') return true;
        if (s[i++] != L',') return false;
    }
}
static wstring JsonEscape(const wstring& s) {
    wstring r;
    for (wchar_t c : s) {
        if (c == L'"' || c == L'\\') { r += L'\\'; r += c; }
        else if (c >= 32) r += c;
    }
    return r;
}

static wstring SettingsFolder() {
    wchar_t b[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", b, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L".";
    wstring d = wstring(b) + L"\\MECMClientDoctor";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}
static wstring SettingsFile() { return SettingsFolder() + L"\\MECMClientDoctor.json"; }
static wstring HistoryFile() { return SettingsFolder() + L"\\History.log"; }
static FILETIME FileTimeOf(const wstring& f) {
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    if (!GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &a)) return FILETIME{};
    return a.ftLastWriteTime;
}
static bool WriteText(const wstring& path, const wstring& text, DWORD how) {
    HANDLE f = CreateFileW(path.c_str(), how == OPEN_ALWAYS ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, how, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::string d = ToUtf8(text);
    DWORD put = 0;
    BOOL ok = WriteFile(f, d.data(), static_cast<DWORD>(d.size()), &put, nullptr);
    CloseHandle(f);
    return ok && put == d.size();
}
static bool ApplySettings(const wstring& json, Settings& s) {
    std::map<wstring, wstring> m;
    if (!ParseFlatJson(json, m)) return false;
    auto num = [&](const wchar_t* k, int& v, int lo, int hi) {
        auto it = m.find(k);
        if (it != m.end() && !it->second.empty() && iswdigit(it->second[0])) v = std::min(hi, std::max(lo, _wtoi(it->second.c_str())));
    };
    auto text = [&](const wchar_t* k, wstring& v) { auto it = m.find(k); if (it != m.end()) v = Trim(it->second); };
    if (m.count(L"theme")) s.dark = Lower(m[L"theme"]) != L"light";
    num(L"width", s.width, 900, 10000);
    num(L"height", s.height, 680, 10000);
    if (m.count(L"maximized")) s.maximized = m[L"maximized"] == L"true";
    num(L"minFreeGB", s.minFreeGB, 0, 100000);
    num(L"logDays", s.logDays, 1, 90);
    text(L"psexecPath", s.psexecPath);
    text(L"logViewer", s.logViewer);
    text(L"reinstallCommand", s.reinstallCommand);
    return true;
}
static void SaveSettings() {
    if (g_setBroken) return;
    wstring j = wstring(L"{\r\n  \"theme\": \"") + (g_set.dark ? L"dark" : L"light") + L"\",\r\n  \"width\": " + std::to_wstring(g_set.width)
        + L",\r\n  \"height\": " + std::to_wstring(g_set.height) + L",\r\n  \"maximized\": " + (g_set.maximized ? L"true" : L"false")
        + L",\r\n  \"minFreeGB\": " + std::to_wstring(g_set.minFreeGB) + L",\r\n  \"logDays\": " + std::to_wstring(g_set.logDays)
        + L",\r\n  \"psexecPath\": \"" + JsonEscape(g_set.psexecPath) + L"\",\r\n  \"logViewer\": \"" + JsonEscape(g_set.logViewer)
        + L"\",\r\n  \"reinstallCommand\": \"" + JsonEscape(g_set.reinstallCommand) + L"\"\r\n}\r\n";
    wstring f = SettingsFile(), tmp = f + L".tmp";
    if (WriteText(tmp, j, CREATE_ALWAYS)) MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_setTime = FileTimeOf(f);
}
static void LoadSettings() {
    std::string raw;
    DWORD e = ReadTail(SettingsFile(), 1024 * 1024, raw);
    if (e == ERROR_FILE_NOT_FOUND) { SaveSettings(); return; }
    g_setTime = FileTimeOf(SettingsFile());
    if (raw.compare(0, 3, "\xEF\xBB\xBF") == 0) raw.erase(0, 3);
    Settings s;
    g_setBroken = e != 0 || !ApplySettings(FromUtf8(raw), s);
    if (!g_setBroken) g_set = s;
}

static wstring GbText(unsigned long long bytes) {
    wchar_t b[32];
    double gb = static_cast<double>(bytes) / 1073741824.0;
    swprintf(b, 32, gb < 10 ? L"%.1f GB" : L"%.0f GB", gb);
    return b;
}

// ---------------------------------------------------------------------------
// What an examination finds
// ---------------------------------------------------------------------------

enum class Tri { Unknown, No, Yes, Maybe };
enum class Svc { Unknown, Missing, Stopped, Running };
struct Service { Svc state = Svc::Unknown; bool disabled = false; };
enum { sCcmExec, sWinmgmt, sBits, sUpdate, sRemote, sCount };
static const wchar_t* const kSvcName[sCount]  = { L"CcmExec", L"Winmgmt", L"BITS", L"wuauserv", L"CmRcService" };
static const wchar_t* const kSvcLabel[sCount] = { L"MECM client (CcmExec)", L"WMI (Winmgmt)", L"BITS", L"Windows Update", L"MECM Remote Control" };

struct LogError { wstring when, log, path, component, text; int count = 1; };
enum class WmiState { Unknown, Ok, Blocked, Denied, Broken };

struct Facts {
    wstring pc;                             // as asked for
    bool resolved = false;
    wstring dnsError;
    vector<wstring> ips;
    wstring ip, reverseName;
    int pingMs = -1;
    bool port135 = false, port445 = false, online = false;
    WmiState wmi = WmiState::Unknown;
    wstring wmiError, shareError;
    bool share = false;                     // \\PC\C$ can be read
    wstring actualName, windows, user;
    Service svc[sCount];
    bool installed = false;                 // the client's files are there
    Tri ccmWmi = Tri::Unknown;              // root\ccm answers
    wstring version, site, mp, clientId;
    Tri provisioning = Tri::Unknown;
    bool heartbeatKnown = false;
    long long heartbeatSec = 0;             // since the last heartbeat was sent
    bool cacheKnown = false;
    unsigned long long cacheMB = 0, cacheUsedMB = 0;
    bool diskKnown = false;
    unsigned long long freeBytes = 0;
    bool clockKnown = false;
    long long clockSec = 0;                 // how far the PC's clock is ahead of ours
    Tri reboot = Tri::Unknown;
    wstring busy;                           // something that must not be interrupted
    wstring ccmDir = L"C:\\Windows\\CCM", logDir = L"C:\\Windows\\CCM\\Logs";      // as the PC itself sees them
    wstring setupResult;                    // last line of interest in ccmsetup.log
    vector<LogError> errors;
    wstring logProblem;
    SYSTEMTIME when = {};

    bool WrongPc() const { return !actualName.empty() && !NoNameCheck(pc) && !SamePc(actualName, pc); }
    bool Readable() const { return online && !WrongPc() && (wmi == WmiState::Ok || share); }
};

enum class Tone { Plain, Good, Warn, Bad, Muted };
struct Finding { wstring check, result; Tone tone; wstring meaning; };

// The fixes, gentlest first.
enum Fix { fxStart, fxProvision, fxPolicy, fxRestart, fxEval, fxWmiCheck, fxWmiSalvage, fxRepair, fxReinstall, fxCount };
struct FixInfo { const wchar_t* name; const wchar_t* brief; const wchar_t* confirm; };
static const FixInfo kFix[fxCount] = {
    { L"Start the client service", L"Starts CcmExec, WMI and Remote Control",
      L"This starts the MECM client, WMI and Remote Control services if they're stopped. If the client or WMI service was disabled, it's set to start automatically." },
    { L"End provisioning mode", L"Lets the client take policy again",
      L"This tells the client to leave provisioning mode, using the client's own method. Only do this if no Windows upgrade or task sequence is running on the PC." },
    { L"Refresh policy", L"Asks for new policy and sends a heartbeat",
      L"This asks the client to fetch and apply its policy, check its deployments, and send a heartbeat. Deployments that are due may start afterward." },
    { L"Restart the client service", L"Stops and starts CcmExec",
      L"This stops and starts the MECM client service. Any download or deployment the client is running will be interrupted and tried again later." },
    { L"Run the client health check", L"Microsoft's ccmeval: checks and self-repairs",
      L"This runs Microsoft's own client health check (ccmeval.exe) on the PC. It can restart services or repair the client if it finds a problem." },
    { L"Check the WMI repository", L"Only looks, changes nothing",
      L"This runs \"winmgmt /verifyrepository\" on the PC. It only checks the WMI repository and changes nothing." },
    { L"Salvage the WMI repository", L"Rebuilds it, keeping what it can",
      L"This runs \"winmgmt /salvagerepository\" on the PC. It rebuilds the WMI repository and keeps whatever it can read.\n\nOther software that uses WMI, such as security and monitoring tools, may need a restart or a repair afterward." },
    { L"Repair the client", L"Runs ccmrepair, takes several minutes",
      L"This repairs the installed MECM client (ccmrepair.exe). The client is unavailable for several minutes while it runs." },
    { L"Reinstall the client", L"Last resort, uses your company's command",
      L"This reinstalls the MECM client. If it fails partway, the PC can be left with no working client, and you would lose MECM Remote Control to it." },
};

static const wchar_t* SvcText(Svc s) {
    return s == Svc::Running ? L"Running" : s == Svc::Stopped ? L"Stopped" : s == Svc::Missing ? L"Not installed" : L"Unknown";
}
static wstring AgoText(long long sec) {
    if (sec < 0) sec = 0;
    if (sec < 5400) return std::to_wstring(sec / 60) + L" min ago";
    if (sec < 172800) return std::to_wstring(sec / 3600) + L" hours ago";
    return std::to_wstring(sec / 86400) + L" days ago";
}
static bool ServicesNeedStart(const Facts& f) {
    return f.svc[sCcmExec].state == Svc::Stopped || f.svc[sWinmgmt].state == Svc::Stopped || (f.svc[sRemote].state == Svc::Stopped && !f.svc[sRemote].disabled);
}

struct Diagnosis {
    wstring headline;
    Tone tone = Tone::Muted;
    vector<Finding> findings;
    vector<Fix> suggested;                  // in the order to try them
};
// Pure logic: no network calls here. 'repository' is the result of the last WMI repository check, if any.
static Diagnosis Diagnose(const Facts& f, Tri repository, const Settings& set) {
    Diagnosis d;
    auto add = [&](const wchar_t* c, const wstring& r, Tone t, const wstring& m = wstring()) { d.findings.push_back({ c, r, t, m }); };
    auto suggest = [&](Fix x) { if (std::find(d.suggested.begin(), d.suggested.end(), x) == d.suggested.end()) d.suggested.push_back(x); };
    auto done = [&](const wchar_t* h, Tone t) { d.headline = h; d.tone = t; return d; };
    bool broken = false, attention = false;

    if (!f.resolved) { add(L"Name", L"Not in DNS", Tone::Bad, f.dnsError.empty() ? L"Check the spelling." : L"DNS said: " + f.dnsError); return done(L"NOT IN DNS", Tone::Muted); }
    if (!f.online) { add(L"Network", L"No reply", Tone::Bad, L"No answer to ping or on ports 445 and 135. The PC may be off, asleep or off the network."); return done(L"OFFLINE", Tone::Muted); }
    if (f.WrongPc()) {
        add(L"Identity", L"Wrong PC", Tone::Bad, f.ip + L" is really " + Upper(f.actualName) + L". DNS is out of date, so nothing else was checked and no fixes are offered.");
        return done(L"WRONG PC", Tone::Bad);
    }
    add(L"Network", f.pingMs >= 0 ? L"Online, " + std::to_wstring(f.pingMs) + L" ms" : wstring(L"Online"), Tone::Good, f.ip);
    if (!f.Readable()) {
        const wstring why = !f.wmiError.empty() ? f.wmiError : f.shareError;
        add(L"Access", L"No access", Tone::Bad, why.empty() ? wstring(L"Ports 135 and 445 are both closed.") : why);
        return done(L"NO ACCESS", Tone::Bad);
    }
    if (!f.windows.empty()) add(L"Windows", f.windows, Tone::Plain, f.user.empty() ? wstring(L"Nobody is signed in at the PC.") : L"Signed in: " + f.user);

    // Things that explain many symptoms come first.
    if (!f.busy.empty()) { add(L"Busy", f.busy, Tone::Warn, L"Wait until this has finished, then examine the PC again. Fixes are turned off until then."); attention = true; }

    // WMI
    if (f.wmi == WmiState::Ok) add(L"WMI", L"Answering", Tone::Good);
    else if (f.wmi == WmiState::Broken) {
        add(L"WMI", L"Not working", Tone::Bad, f.wmiError + L" The client can't work without WMI.");
        broken = true;
        if (f.svc[sWinmgmt].state != Svc::Stopped) suggest(repository == Tri::No ? fxWmiSalvage : fxWmiCheck);
    } else {
        add(L"WMI", f.wmi == WmiState::Denied ? L"Access denied" : L"Can't be reached", Tone::Warn, f.wmiError + L" Many checks and fixes need it, so this examination is incomplete.");
        attention = true;
    }
    if (repository != Tri::Unknown) add(L"WMI repository", repository == Tri::Yes ? L"Consistent" : L"Inconsistent", repository == Tri::Yes ? Tone::Good : Tone::Bad,
                                        repository == Tri::Yes ? L"" : L"The WMI database is damaged.");
    if (repository == Tri::No) { broken = true; suggest(fxWmiSalvage); }

    // Services
    if (ServicesNeedStart(f)) suggest(fxStart);
    for (int i = 0; i < sCount; ++i) {
        const Service& s = f.svc[i];
        wstring r = SvcText(s.state), m;
        Tone t = Tone::Good;
        if (s.state == Svc::Unknown) { t = Tone::Muted; }
        else if (i == sCcmExec) {
            if (s.state == Svc::Missing) { t = Tone::Bad; m = L"There is no MECM client service."; broken = true; }
            else if (s.state == Svc::Stopped) { t = Tone::Bad; m = s.disabled ? L"It's disabled. A failed Windows upgrade can cause this." : L"The client does nothing while this is stopped."; broken = true; }
        } else if (i == sWinmgmt) {
            if (s.state != Svc::Running) { t = Tone::Bad; m = L"Everything else depends on this."; broken = true; }
        } else if (i == sRemote) {
            if (s.state != Svc::Running) { t = Tone::Warn; m = s.disabled || s.state == Svc::Missing ? L"MECM Remote Control won't work. It may be turned off by policy." : L"MECM Remote Control won't work."; attention = true; }
        } else if (s.disabled) { t = Tone::Warn; m = L"The client needs this for downloads and updates. It may have been disabled on purpose, so this program won't change it."; attention = true; }
        else if (s.state == Svc::Stopped) { t = Tone::Plain; m = L"Normal. Windows starts it when needed."; }
        if (s.disabled && s.state != Svc::Running) r += L", disabled";
        add(kSvcLabel[i], r, t, m);
    }

    // The client itself
    const bool wmiOk = f.wmi == WmiState::Ok, running = f.svc[sCcmExec].state == Svc::Running;
    if (!f.installed && f.svc[sCcmExec].state == Svc::Missing) {
        add(L"Client", L"Not installed", Tone::Bad, f.setupResult.empty() ? wstring() : L"Last setup: " + f.setupResult);
        if (f.busy.empty()) suggest(fxReinstall);
        return done(L"NO CLIENT", Tone::Bad);
    }
    add(L"Client version", f.version.empty() ? L"Unknown" : f.version, f.version.empty() ? Tone::Muted : Tone::Plain, f.setupResult.empty() ? wstring() : L"Last setup: " + f.setupResult);
    if (f.svc[sCcmExec].state == Svc::Missing) { suggest(fxRepair); suggest(fxReinstall); }
    if (wmiOk) {
        if (f.ccmWmi == Tri::No) {
            add(L"Client WMI", L"Missing", Tone::Bad, L"The client's part of WMI (root\\ccm) is gone, so the client can't work.");
            broken = true;
            suggest(repository == Tri::Unknown ? fxWmiCheck : fxRepair);
            suggest(fxRepair);
            suggest(fxReinstall);
        } else if (f.ccmWmi == Tri::Yes) add(L"Client WMI", L"Present", Tone::Good);
        else { add(L"Client WMI", L"Unknown", Tone::Muted, L"root\\ccm didn't answer."); attention = true; }
        if (f.provisioning == Tri::Yes) {
            add(L"Provisioning mode", L"On", Tone::Bad, L"The client ignores normal policy in this mode. It's meant for Windows setup and upgrades, and can be left on if one fails.");
            broken = true;
            suggest(fxProvision);
        } else if (f.provisioning == Tri::No) add(L"Provisioning mode", L"Off", Tone::Good);
        if (f.site.empty()) { add(L"Site", L"Not assigned", Tone::Bad, L"The client doesn't know which MECM site it belongs to. Check that the PC is on the company network, then try a repair."); broken = true; if (running) suggest(fxRestart); suggest(fxRepair); }
        else add(L"Site", f.site, Tone::Good);
        if (f.ccmWmi == Tri::Yes && running) {
            if (f.mp.empty()) {
                add(L"Management point", L"None", Tone::Bad, L"The client hasn't found a server to talk to. This is often the network, VPN or site boundaries rather than the client.");
                broken = true;
                suggest(fxRestart);
            } else add(L"Management point", f.mp, Tone::Good);
            if (f.clientId.empty()) { add(L"Client ID", L"None", Tone::Bad, L"The client isn't registered with the site."); broken = true; suggest(fxRestart); suggest(fxRepair); }
            else add(L"Client ID", f.clientId, Tone::Plain);
        }
        if (f.heartbeatKnown) {
            const bool old = f.heartbeatSec > 8 * 86400;
            add(L"Last heartbeat", AgoText(f.heartbeatSec), old ? Tone::Warn : Tone::Good, old ? L"The console may show this PC as inactive." : L"");
            if (old) { attention = true; if (running) { suggest(fxPolicy); suggest(fxEval); } }
        }
        if (f.cacheKnown) add(L"Client cache", std::to_wstring(f.cacheUsedMB) + L" of " + std::to_wstring(f.cacheMB) + L" MB used", Tone::Plain);
    }

    // The PC around it
    if (f.diskKnown) {
        const bool low = f.freeBytes < static_cast<unsigned long long>(set.minFreeGB) * 1073741824ull;
        add(L"Free on C", GbText(f.freeBytes), low ? Tone::Bad : Tone::Good, low ? L"Too little space can stop downloads and damage WMI. Free some space first." : L"");
        attention = attention || low;
    }
    if (f.clockKnown) {
        const long long off = f.clockSec < 0 ? -f.clockSec : f.clockSec;
        add(L"Clock", off < 60 ? wstring(L"Correct") : std::to_wstring(off / 60) + L" min " + (f.clockSec > 0 ? L"ahead" : L"behind"), off > 300 ? Tone::Bad : Tone::Good,
            off > 300 ? L"More than 5 minutes off breaks sign-in and secure connections to the site servers." : L"");
        attention = attention || off > 300;
    }
    if (f.reboot == Tri::Yes) { add(L"Restart", L"Pending", Tone::Warn, L"Restart the PC before trying the stronger fixes."); attention = true; }
    else if (f.reboot == Tri::No) add(L"Restart", L"Not pending", Tone::Good);

    if (!f.busy.empty()) d.suggested.clear();
    else std::sort(d.suggested.begin(), d.suggested.end());
    if (broken) return done(L"CLIENT PROBLEM", Tone::Bad);
    if (attention) return done(L"NEEDS A LOOK", Tone::Warn);
    return done(L"HEALTHY", Tone::Good);
}

// Whether a fix may run at all. Returns blank, or the reason it can't.
static wstring WhyNot(Fix x, const Facts& f, Tri repository, bool psexec, const Settings& set) {
    if (!f.online || f.WrongPc() || !f.Readable()) return L"The PC can't be reached.";
    if (!f.busy.empty()) return L"Busy: " + f.busy;
    const bool runner = f.wmi == WmiState::Ok || psexec, client = f.wmi == WmiState::Ok && f.ccmWmi == Tri::Yes;
    const wchar_t* noRunner = L"WMI isn't available. Set psexecPath in Settings to use PsExec instead.";
    const Svc exec = f.svc[sCcmExec].state;
    switch (x) {
    case fxStart: return !f.port445 ? L"Needs port 445." : ServicesNeedStart(f) ? L"" : L"The services are already running.";
    case fxProvision: return !client ? L"The client's WMI isn't available." : f.provisioning != Tri::Yes ? L"The client isn't in provisioning mode." : L"";
    case fxPolicy: return !client ? L"The client's WMI isn't available." : exec != Svc::Running ? L"The client service isn't running." : L"";
    case fxRestart: return !f.port445 ? L"Needs port 445." : exec != Svc::Running ? L"The client service isn't running." : L"";
    case fxEval: return !f.installed ? L"The client isn't installed." : runner ? L"" : noRunner;
    case fxWmiCheck: return f.wmi == WmiState::Ok && !f.share && !psexec ? L"Needs the C$ share to read the result." : runner ? L"" : noRunner;
    case fxWmiSalvage: return repository != Tri::No ? L"Only offered after the check finds the repository inconsistent." : runner ? L"" : noRunner;
    case fxRepair: return !f.installed ? L"The client isn't installed." : runner ? L"" : noRunner;
    case fxReinstall:
        if (set.reinstallCommand.empty()) return L"Set reinstallCommand in Settings first. Your MECM team can give you the right command.";
        if (set.reinstallCommand.find(L"{SITE}") != wstring::npos && f.site.empty()) return L"The site code isn't known, so {SITE} can't be filled in.";
        return runner ? L"" : noRunner;
    default: return L"Unknown fix.";
    }
}
static wstring ReinstallCommand(const Settings& set, const wstring& site) {
    wstring c = set.reinstallCommand;
    for (size_t at; (at = c.find(L"{SITE}")) != wstring::npos;) c.replace(at, 6, site);
    return c;
}

// ---------------------------------------------------------------------------
// Client logs
// ---------------------------------------------------------------------------

struct LogLine { wstring when, component, text; int type = 0; };

// <![LOG[text]LOG]!><time="20:15:01.123+300" date="12-26-2026" component="CcmExec" context="" type="3" thread="1" file="x">
static vector<LogLine> ParseLog(const wstring& s) {
    vector<LogLine> out;
    for (size_t at = 0; (at = s.find(L"<![LOG[", at)) != wstring::npos;) {
        const size_t text = at + 7, end = s.find(L"]LOG]!>", text);
        if (end == wstring::npos) break;
        const size_t next = s.find(L"<![LOG[", text);
        if (next < end) { at = next; continue; }            // cut off in the middle
        size_t stop = std::min(s.find(L'\n', end), s.size());
        const wstring tail = s.substr(end + 7, stop - end - 7);
        auto attr = [&](const wchar_t* k) {
            const wstring key = wstring(k) + L"=\"";
            size_t a = tail.find(key);
            if (a == wstring::npos) return wstring();
            a += key.size();
            const size_t b = tail.find(L'"', a);
            return b == wstring::npos ? wstring() : tail.substr(a, b - a);
        };
        LogLine l;
        l.text = Trim(s.substr(text, end - text));
        l.component = attr(L"component");
        l.type = _wtoi(attr(L"type").c_str());
        const wstring d = attr(L"date"), t = attr(L"time");
        const size_t d1 = d.find(L'-'), d2 = d1 == wstring::npos ? d1 : d.find(L'-', d1 + 1);
        if (d2 != wstring::npos && t.size() >= 8) {
            wchar_t b[48];
            swprintf(b, 48, L"%04d-%02d-%02d ", _wtoi(d.substr(d2 + 1).c_str()), _wtoi(d.c_str()), _wtoi(d.substr(d1 + 1).c_str()));
            l.when = b + t.substr(0, 8);
        }
        out.push_back(l);
        at = stop;
    }
    return out;
}
// Adds a plain explanation for common codes.
static wstring Explain(const wstring& text) {
    static const struct { const wchar_t* code; const wchar_t* means; } known[] = {
        { L"80072ee2", L"the server took too long to answer" },
        { L"80072ee7", L"the server name couldn't be found in DNS" },
        { L"80072efd", L"couldn't connect to the server" },
        { L"80072efe", L"the connection was cut off" },
        { L"80072f8f", L"the server's certificate wasn't accepted, or the clock is wrong" },
        { L"80190191", L"the server refused the sign-in (401)" },
        { L"80190193", L"the server refused access (403)" },
        { L"80190194", L"not found on the server (404)" },
        { L"801901f4", L"the server had an internal error (500)" },
        { L"801901f7", L"the server is unavailable (503)" },
        { L"80070005", L"access denied" },
        { L"80070070", L"the disk is full" },
        { L"800706ba", L"RPC is unavailable" },
        { L"8004100e", L"a WMI namespace is missing" },
        { L"80041010", L"a WMI class is missing" },
        { L"80041013", L"a WMI provider couldn't load" },
        { L"800b0109", L"the certificate's issuer isn't trusted" },
    };
    const wstring l = Lower(text);
    for (const auto& k : known) if (l.find(k.code) != wstring::npos) return k.means;
    return wstring();
}
// Keeps errors since 'since' (yyyy-mm-dd), newest first, with repeats counted.
static void CollectErrors(const vector<LogLine>& lines, const wstring& log, const wstring& path, const wstring& since, vector<LogError>& out) {
    vector<LogError> mine;
    for (size_t i = lines.size(); i-- > 0;) {
        const LogLine& l = lines[i];
        if (l.type != 3 || l.when < since) continue;
        wstring t = l.text;
        for (wchar_t& c : t) if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
        auto same = std::find_if(mine.begin(), mine.end(), [&](const LogError& e) { return e.text == t; });
        if (same != mine.end()) { ++same->count; continue; }
        if (mine.size() >= 40) continue;
        LogError e;
        e.when = l.when; e.log = log; e.path = path; e.component = l.component; e.text = t;
        mine.push_back(e);
    }
    out.insert(out.end(), mine.begin(), mine.end());
}
static const wchar_t* const kLogs[] = { L"CcmExec.log", L"ClientIDManagerStartup.log", L"ClientLocation.log", L"LocationServices.log", L"CcmMessaging.log",
                                        L"PolicyAgent.log", L"CcmEval.log", L"CcmRepair.log", L"CAS.log", L"ContentTransferManager.log", L"AppEnforce.log", L"WUAHandler.log" };

static bool IsThisPc(const wstring& pc) {
    wchar_t n[256] = L"";
    DWORD c = 256;
    GetComputerNameW(n, &c);
    return Upper(pc) == L"LOCALHOST" || (!IsIpAddress(pc) && SamePc(pc, n));
}
// C:\Windows\CCM on the PC, as seen from here.
static wstring FromHere(const wstring& pc, const wstring& path) {
    if (IsThisPc(pc) || path.size() < 3 || path[1] != L':') return path;
    return L"\\\\" + pc + L"\\" + path[0] + L"$" + path.substr(2);
}
static wstring SetupLog() { return L"C:\\Windows\\ccmsetup\\Logs\\ccmsetup.log"; }

// What ccmsetup.log says about how setup ended. 'code' is its return code, or -1 if it hasn't ended.
static wstring SetupEnding(const vector<LogLine>& lines, int& code) {
    code = -1;
    for (size_t i = lines.size(); i-- > 0;) {
        const wstring l = Lower(lines[i].text);
        size_t at = l.find(L"ccmsetup is exiting with return code ");
        if (at != wstring::npos) {
            code = _wtoi(l.c_str() + at + 37);
            return (code == 0 ? wstring(L"succeeded") : code == 7 ? wstring(L"succeeded, restart needed") : L"ended with code " + std::to_wstring(code)) + L", " + lines[i].when;
        }
        if (l.find(L"ccmsetup failed with error code") != wstring::npos) { code = 1; return L"failed, " + lines[i].when + L": " + lines[i].text; }
    }
    return wstring();
}

// ---------------------------------------------------------------------------
// Error text
// ---------------------------------------------------------------------------

static wstring ErrorText(HRESULT hr) {
    DWORD e = static_cast<DWORD>(hr);
    switch (e) {
    case 0x80070005: case 0x80041003: case 5: return L"Access denied. Run this under your admin account.";
    case 0x800706BA: case 1722: return L"RPC is unavailable (usually a firewall).";
    case 0x8004100E: return L"The WMI namespace is missing.";
    case 0x80070574: case 1396: case 0x80090322:
        return L"The PC that answered isn't the one you named (likely stale DNS).";
    case 0x80041013: case 0x80041014: case 0x80080005: return L"WMI on that PC isn't working properly.";
    case 0x80040154: return L"WMI isn't available.";
    case 53: case 67: return L"The network path wasn't found.";
    case 1326: case 0x8007052E: return L"Sign-in failed for this account.";
    case 1311: return L"No domain controller could be reached to sign in.";
    default: break;
    }
    wchar_t buf[300] = L"", code[24];
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, buf, 300, nullptr);
    if (hr < 0) swprintf(code, 24, L"0x%08lX", static_cast<unsigned long>(e));
    else swprintf(code, 24, L"%lu", static_cast<unsigned long>(e));
    wstring t = Trim(buf);
    return t.empty() ? L"Error " + wstring(code) : t + L" (" + code + L")";
}

// ---------------------------------------------------------------------------
// WMI
// ---------------------------------------------------------------------------

template <class I> class Com {
public:
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { Reset(); }
    void Reset() { if (p_) { p_->Release(); p_ = nullptr; } }
    I** Put() { Reset(); return &p_; }
    I* operator->() const { return p_; }
    I* Get() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
private:
    I* p_ = nullptr;
};
class Bstr {
public:
    explicit Bstr(const wstring& s) : b_(SysAllocString(s.c_str())) {}
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    ~Bstr() { SysFreeString(b_); }
    operator BSTR() const { return b_; }
private:
    BSTR b_;
};
class Variant {
public:
    Variant() { VariantInit(&v); }
    Variant(const Variant&) = delete;
    Variant& operator=(const Variant&) = delete;
    ~Variant() { VariantClear(&v); }
    wstring Text() const {
        switch (v.vt) {
        case VT_BSTR: return v.bstrVal ? wstring(v.bstrVal) : wstring();
        case VT_BOOL: return v.boolVal ? L"true" : L"false";
        case VT_I4:   return std::to_wstring(v.lVal);
        case VT_UI4:  return std::to_wstring(v.ulVal);
        case VT_I2:   return std::to_wstring(v.iVal);
        case VT_UI1:  return std::to_wstring(v.bVal);
        default:      return wstring();
        }
    }
    VARIANT v;
};

static void Blanket(IUnknown* p) {
    CoSetProxyBlanket(p, RPC_C_AUTHN_DEFAULT, RPC_C_AUTHZ_DEFAULT, COLE_DEFAULT_PRINCIPAL,
                      RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_DEFAULT);
}

typedef vector<wstring> WmiRow;

class Wmi {
public:
    HRESULT Connect(const wstring& pc, const wchar_t* ns) {
        Com<IWbemLocator> loc;
        HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, reinterpret_cast<void**>(loc.Put()));
        if (FAILED(hr)) return hr;
        hr = loc->ConnectServer(Bstr(L"\\\\" + pc + L"\\" + ns), nullptr, nullptr, nullptr, WBEM_FLAG_CONNECT_USE_MAX_WAIT, nullptr, nullptr, svc_.Put());
        if (SUCCEEDED(hr)) Blanket(svc_.Get());
        return hr;
    }
    HRESULT Query(const wchar_t* wql, const vector<const wchar_t*>& props, vector<WmiRow>& rows) {
        Com<IEnumWbemClassObject> en;
        HRESULT hr = svc_->ExecQuery(Bstr(L"WQL"), Bstr(wql), WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, en.Put());
        if (FAILED(hr)) return hr;
        Blanket(en.Get());
        for (;;) {
            Com<IWbemClassObject> obj;
            ULONG got = 0;
            hr = en->Next(20000, 1, obj.Put(), &got);
            if (FAILED(hr)) return hr;
            if (hr == WBEM_S_TIMEDOUT) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            if (got == 0) return S_OK;
            WmiRow r;
            for (const wchar_t* p : props) {
                Variant v;
                r.push_back(SUCCEEDED(obj->Get(p, 0, &v.v, nullptr, nullptr)) ? v.Text() : wstring());
            }
            rows.push_back(r);
        }
    }
    // Calls a WMI method. 'fill' sets the inputs; 'out' receives the results.
    HRESULT Call(const wchar_t* cls, const wstring& path, const wchar_t* method, const std::function<void(IWbemClassObject*)>& fill, Com<IWbemClassObject>& out) {
        Com<IWbemClassObject>& def = defs_[wstring(cls) + L"." + method];
        HRESULT hr;
        if (fill && !def) {
            Com<IWbemClassObject> c;
            hr = svc_->GetObject(Bstr(cls), 0, nullptr, c.Put(), nullptr);
            if (FAILED(hr)) return hr;
            hr = c->GetMethod(method, 0, def.Put(), nullptr);
            if (FAILED(hr)) return hr;
        }
        Com<IWbemClassObject> in;
        if (def) {
            hr = def->SpawnInstance(0, in.Put());
            if (FAILED(hr)) return hr;
            fill(in.Get());
        }
        return svc_->ExecMethod(Bstr(path), Bstr(method), 0, nullptr, in.Get(), out.Put(), nullptr);
    }
private:
    Com<IWbemServices> svc_;
    std::map<wstring, Com<IWbemClassObject>> defs_;
};

// ---------------------------------------------------------------------------
// Registry on another PC, through WMI
// ---------------------------------------------------------------------------

enum Hive : DWORD { hMachine = 0x80000002u, hUsers = 0x80000003u };

// Every call returns a Win32 code: 0 = read, 2 = not there, kLost = the call never got through,
// anything else = couldn't tell.
static const DWORD kLost = 0xFFFFFFFFu;
class WmiReg {
public:
    explicit WmiReg(Wmi& w) : w_(w) {}
    DWORD Keys(Hive h, const wstring& path, vector<wstring>& out) {
        Com<IWbemClassObject> r;
        DWORD e = Run(L"EnumKey", h, path, nullptr, r);
        if (e == 0) Strings(r, L"sNames", &out);
        return e;
    }
    DWORD Text(Hive h, const wstring& path, const wchar_t* value, wstring& out) {
        Com<IWbemClassObject> r;
        DWORD e = Run(L"GetStringValue", h, path, value, r);
        if (e != 0 && e != ERROR_FILE_NOT_FOUND && e != kLost) e = Run(L"GetExpandedStringValue", h, path, value, r);      // REG_EXPAND_SZ
        if (e == 0) { Variant v; if (SUCCEEDED(r->Get(L"sValue", 0, &v.v, nullptr, nullptr))) out = v.Text(); }
        return e;
    }
    DWORD Number(Hive h, const wstring& path, const wchar_t* value, DWORD& out) {
        Com<IWbemClassObject> r;
        DWORD e = Run(L"GetDWORDValue", h, path, value, r);
        if (e == 0) { Variant v; if (SUCCEEDED(r->Get(L"uValue", 0, &v.v, nullptr, nullptr))) out = static_cast<DWORD>(v.v.lVal); }
        return e;
    }
    DWORD MultiCount(Hive h, const wstring& path, const wchar_t* value, size_t& count) {
        Com<IWbemClassObject> r;
        DWORD e = Run(L"GetMultiStringValue", h, path, value, r);
        if (e == 0) count = Strings(r, L"sValue", nullptr);
        return e;
    }
private:
    DWORD Run(const wchar_t* method, Hive h, const wstring& path, const wchar_t* value, Com<IWbemClassObject>& out) {
        HRESULT hr = w_.Call(L"StdRegProv", L"StdRegProv", method, [&](IWbemClassObject* in) {
            VARIANT v;
            v.vt = VT_I4;
            v.lVal = static_cast<LONG>(h);
            in->Put(L"hDefKey", 0, &v, 0);
            Bstr p(path);
            v.vt = VT_BSTR;
            v.bstrVal = p;
            in->Put(L"sSubKeyName", 0, &v, 0);
            if (value) {
                Bstr n(value);
                v.bstrVal = n;
                in->Put(L"sValueName", 0, &v, 0);
            }
        }, out);
        if (FAILED(hr)) return kLost;
        if (!out) return ERROR_INVALID_DATA;
        Variant rv;
        hr = out->Get(L"ReturnValue", 0, &rv.v, nullptr, nullptr);
        if (FAILED(hr)) return static_cast<DWORD>(hr);
        DWORD e = static_cast<DWORD>(rv.v.lVal);
        return e == 1 ? static_cast<DWORD>(ERROR_FILE_NOT_FOUND) : e;     // StdRegProv says 1 for a missing value
    }
    static size_t Strings(Com<IWbemClassObject>& r, const wchar_t* prop, vector<wstring>* out) {
        Variant v;
        if (FAILED(r->Get(prop, 0, &v.v, nullptr, nullptr)) || v.v.vt != (VT_ARRAY | VT_BSTR) || !v.v.parray) return 0;
        LONG lo = 0, hi = -1;
        SafeArrayGetLBound(v.v.parray, 1, &lo);
        SafeArrayGetUBound(v.v.parray, 1, &hi);
        size_t n = 0;
        for (LONG i = lo; i <= hi; ++i) {
            BSTR b = nullptr;
            if (FAILED(SafeArrayGetElement(v.v.parray, &i, &b))) continue;
            if (b && *b) { ++n; if (out) out->push_back(b); }
            SysFreeString(b);
        }
        return n;
    }
    Wmi& w_;
};

// ---------------------------------------------------------------------------
// Examining a PC (read-only)
// ---------------------------------------------------------------------------

typedef std::function<void(const wstring&)> Step;

static bool Missing(DWORD e) { return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND; }

static wstring AddressText(const sockaddr* sa) {
    wchar_t b[64] = L"";
    if (sa->sa_family == AF_INET) InetNtopW(AF_INET, const_cast<IN_ADDR*>(&reinterpret_cast<const sockaddr_in*>(sa)->sin_addr), b, 64);
    else if (sa->sa_family == AF_INET6) InetNtopW(AF_INET6, const_cast<IN6_ADDR*>(&reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr), b, 64);
    return b;
}
static int PingMs(const sockaddr_in& a) {
    HANDLE h = IcmpCreateFile();
    if (h == INVALID_HANDLE_VALUE) return -1;
    char data[] = "MECMClientDoctor";
    vector<char> buf(sizeof(ICMP_ECHO_REPLY) + sizeof data + 64);
    int ms = -1;
    for (int i = 0; i < 2 && ms < 0; ++i) {
        DWORD n = IcmpSendEcho(h, a.sin_addr.s_addr, data, sizeof data, nullptr, buf.data(), static_cast<DWORD>(buf.size()), 1000);
        const ICMP_ECHO_REPLY* r = reinterpret_cast<const ICMP_ECHO_REPLY*>(buf.data());
        if (n && r->Status == IP_SUCCESS) ms = static_cast<int>(r->RoundTripTime);
    }
    IcmpCloseHandle(h);
    return ms;
}
// Tries both ports at once. 'alive' is also set when the PC actively refuses a port.
static void ProbePorts(const sockaddr* sa, int len, bool& p445, bool& p135, bool& alive) {
    const u_short port[2] = { 445, 135 };
    bool open[2] = { false, false };
    SOCKET s[2] = { INVALID_SOCKET, INVALID_SOCKET };
    for (int i = 0; i < 2; ++i) {
        sockaddr_storage a = {};
        memcpy(&a, sa, static_cast<size_t>(len));
        if (a.ss_family == AF_INET) reinterpret_cast<sockaddr_in*>(&a)->sin_port = htons(port[i]);
        else reinterpret_cast<sockaddr_in6*>(&a)->sin6_port = htons(port[i]);
        s[i] = socket(a.ss_family, SOCK_STREAM, IPPROTO_TCP);
        if (s[i] == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s[i], FIONBIO, &nb);
        if (connect(s[i], reinterpret_cast<sockaddr*>(&a), len) == 0) { open[i] = true; closesocket(s[i]); s[i] = INVALID_SOCKET; }
    }
    ULONGLONG end = GetTickCount64() + 3000;
    while (s[0] != INVALID_SOCKET || s[1] != INVALID_SOCKET) {
        ULONGLONG now = GetTickCount64();
        if (now >= end) break;
        fd_set w, x;
        FD_ZERO(&w);
        FD_ZERO(&x);
        for (SOCKET k : s) if (k != INVALID_SOCKET) { FD_SET(k, &w); FD_SET(k, &x); }
        timeval tv = { static_cast<long>((end - now) / 1000), static_cast<long>((end - now) % 1000 * 1000) };
        if (select(0, nullptr, &w, &x, &tv) <= 0) break;
        for (int i = 0; i < 2; ++i) {
            if (s[i] == INVALID_SOCKET || !(FD_ISSET(s[i], &w) || FD_ISSET(s[i], &x))) continue;
            int err = 0, cb = sizeof err;
            getsockopt(s[i], SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &cb);
            if (FD_ISSET(s[i], &w) && err == 0) open[i] = true;
            else if (err == WSAECONNREFUSED) alive = true;
            closesocket(s[i]);
            s[i] = INVALID_SOCKET;
        }
    }
    for (SOCKET k : s) if (k != INVALID_SOCKET) closesocket(k);
    p445 = open[0];
    p135 = open[1];
    if (open[0] || open[1]) alive = true;
}

static void CheckNetwork(Facts& f) {
    ADDRINFOW hint = {}, *list = nullptr;
    hint.ai_family = AF_UNSPEC;
    hint.ai_socktype = SOCK_STREAM;
    int e = GetAddrInfoW(f.pc.c_str(), nullptr, &hint, &list);
    if (e != 0 || !list) { f.dnsError = e == WSAHOST_NOT_FOUND || e == WSANO_DATA ? L"no record found" : ErrorText(e); return; }
    f.resolved = true;
    vector<ADDRINFOW*> v4first;
    for (int pass = 0; pass < 2; ++pass)
        for (ADDRINFOW* p = list; p; p = p->ai_next)
            if ((p->ai_family == AF_INET) == (pass == 0) && (p->ai_family == AF_INET || p->ai_family == AF_INET6)) {
                wstring t = AddressText(p->ai_addr);
                if (std::find(f.ips.begin(), f.ips.end(), t) == f.ips.end()) { f.ips.push_back(t); v4first.push_back(p); }
            }
    const ADDRINFOW* used = v4first.empty() ? nullptr : v4first[0];
    for (size_t i = 0; i < v4first.size() && i < 4 && !f.online; ++i) {
        const ADDRINFOW* p = v4first[i];
        if (p->ai_family == AF_INET) f.pingMs = PingMs(*reinterpret_cast<sockaddr_in*>(p->ai_addr));
        bool alive = f.pingMs >= 0;
        ProbePorts(p->ai_addr, static_cast<int>(p->ai_addrlen), f.port445, f.port135, alive);
        if (alive) { f.online = true; f.ip = AddressText(p->ai_addr); used = p; }
    }
    if (used) {
        wchar_t host[NI_MAXHOST] = L"";
        if (GetNameInfoW(used->ai_addr, static_cast<socklen_t>(used->ai_addrlen), host, NI_MAXHOST, nullptr, 0, NI_NAMEREQD) == 0) f.reverseName = host;
    }
    FreeAddrInfoW(list);
}

static wstring DescribeWindows(DWORD build, const wstring& ubr, const wstring& release, const wstring& edition, const wstring& product, bool server) {
    if (!build) return wstring();
    wstring s = server && !product.empty() ? product : build >= 22000 ? L"11" : build >= 10240 ? L"10" : product;    // ProductName still says 10 on 11
    if (!server && !edition.empty()) s += L" " + edition;
    if (!release.empty()) s += L" " + release;
    return s + L" (" + std::to_wstring(build) + (ubr.empty() ? L"" : L"." + ubr) + L")";
}

// WMI times look like 20261226201500.500000-300
static long long WmiSeconds(const wstring& s) {
    if (s.size() < 23) return 0;
    auto n = [&](size_t at, size_t len) { return static_cast<WORD>(_wtoi(s.substr(at, len).c_str())); };
    SYSTEMTIME t = {};
    t.wYear = n(0, 4); t.wMonth = n(4, 2); t.wDay = n(6, 2);
    t.wHour = n(8, 2); t.wMinute = n(10, 2); t.wSecond = n(12, 2);
    FILETIME ft;
    if (!SystemTimeToFileTime(&t, &ft)) return 0;
    long long v = static_cast<long long>((static_cast<unsigned long long>(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10000000ull);
    int off = _wtoi(s.substr(22, 3).c_str());
    return s[21] == L'-' ? v + off * 60LL : v - off * 60LL;
}

static wstring FileVersion(const wstring& path) {
    DWORD z = 0, n = GetFileVersionInfoSizeW(path.c_str(), &z);
    if (!n) return wstring();
    vector<char> b(n);
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT cb = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, n, b.data()) || !VerQueryValueW(b.data(), L"\\", reinterpret_cast<void**>(&fi), &cb) || !fi) return wstring();
    wchar_t t[64];
    swprintf(t, 64, L"%u.%02u.%04u.%04u", static_cast<unsigned>(HIWORD(fi->dwFileVersionMS)), static_cast<unsigned>(LOWORD(fi->dwFileVersionMS)),
             static_cast<unsigned>(HIWORD(fi->dwFileVersionLS)), static_cast<unsigned>(LOWORD(fi->dwFileVersionLS)));
    return t;
}

static WmiState ClassifyWmi(HRESULT hr) {
    switch (static_cast<DWORD>(hr)) {
    case 0: return WmiState::Ok;
    case 0x80070005: case 0x80041003: case 0x8007052E: case 0x80090322: case 0x80070574: return WmiState::Denied;
    case 0x800706BA: case 0x800706BB: case 0x800706BE: case 0x800706BF: case 0x80070035: case 0x800705B4: case 0x80010108: return WmiState::Blocked;
    default: return WmiState::Broken;                       // it answered, but it doesn't work
    }
}
static SC_HANDLE OpenServices(const wstring& pc) {
    return OpenSCManagerW(IsThisPc(pc) ? nullptr : (L"\\\\" + pc).c_str(), nullptr, SC_MANAGER_CONNECT);
}
static Service ReadService(SC_HANDLE scm, const wchar_t* name) {
    Service r;
    SC_HANDLE s = OpenServiceW(scm, name, SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
    if (!s) { if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) r.state = Svc::Missing; return r; }
    SERVICE_STATUS st = {};
    if (QueryServiceStatus(s, &st)) r.state = st.dwCurrentState == SERVICE_RUNNING ? Svc::Running : Svc::Stopped;
    vector<BYTE> buf(8192);
    DWORD need = 0;
    QUERY_SERVICE_CONFIGW* c = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buf.data());
    if (QueryServiceConfigW(s, c, static_cast<DWORD>(buf.size()), &need)) r.disabled = c->dwStartType == SERVICE_DISABLED;
    CloseServiceHandle(s);
    return r;
}
static bool LocalPath(const wstring& s) { return s.size() > 3 && iswalpha(s[0]) && s[1] == L':' && s[2] == L'\\' && s.find_first_of(L"\"<>|*?\r\n") == wstring::npos; }
// Something that a repair must not interrupt.
static wstring FindBusy(Wmi& w) {
    vector<WmiRow> rows;
    if (FAILED(w.Query(L"SELECT Name FROM Win32_Process WHERE Name='ccmsetup.exe' OR Name='ccmrepair.exe' OR Name='TSManager.exe' OR Name='SetupHost.exe'", { L"Name" }, rows)) || rows.empty()) return wstring();
    const wstring n = Lower(rows[0][0]);
    return n == L"ccmsetup.exe" ? L"MECM client setup is running" : n == L"ccmrepair.exe" ? L"A client repair is running" : n == L"tsmanager.exe" ? L"A task sequence is running" : L"A Windows upgrade is running";
}

static void ExamineWmi(Facts& f, const Step& step) {
    Wmi w;
    vector<WmiRow> rows;
    HRESULT hr = w.Connect(f.pc, L"root\\cimv2");
    if (SUCCEEDED(hr)) {
        hr = w.Query(L"SELECT Name, UserName FROM Win32_ComputerSystem", { L"Name", L"UserName" }, rows);
        if (SUCCEEDED(hr) && rows.empty()) hr = static_cast<HRESULT>(0x80041013);
    }
    f.wmi = SUCCEEDED(hr) ? WmiState::Ok : ClassifyWmi(hr);
    if (FAILED(hr)) { f.wmiError = ErrorText(hr); return; }
    f.actualName = rows[0][0];
    f.user = rows[0][1];
    if (f.WrongPc()) return;

    step(L"Reading Windows...");
    rows.clear();
    if (SUCCEEDED(w.Query(L"SELECT LocalDateTime FROM Win32_OperatingSystem", { L"LocalDateTime" }, rows)) && !rows.empty()) {
        const long long there = WmiSeconds(rows[0][0]);
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        const long long here = static_cast<long long>((static_cast<unsigned long long>(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10000000ull);
        if (there) { f.clockKnown = true; f.clockSec = there - here; }
    }
    rows.clear();
    if (SUCCEEDED(w.Query(L"SELECT FreeSpace FROM Win32_LogicalDisk WHERE DeviceID='C:'", { L"FreeSpace" }, rows)) && !rows.empty() && !rows[0][0].empty()) {
        f.diskKnown = true;
        f.freeBytes = _wcstoui64(rows[0][0].c_str(), nullptr, 10);
    }
    rows.clear();
    wstring where;
    for (const wchar_t* n : kSvcName) where += (where.empty() ? L"" : L" OR ") + wstring(L"Name='") + n + L"'";
    if (SUCCEEDED(w.Query((L"SELECT Name, State, StartMode FROM Win32_Service WHERE " + where).c_str(), { L"Name", L"State", L"StartMode" }, rows)))
        for (int i = 0; i < sCount; ++i) {
            f.svc[i].state = Svc::Missing;
            for (const WmiRow& r : rows)
                if (Lower(r[0]) == Lower(kSvcName[i])) { f.svc[i].state = Lower(r[1]) == L"running" ? Svc::Running : Svc::Stopped; f.svc[i].disabled = Lower(r[2]) == L"disabled"; }
        }
    f.busy = FindBusy(w);

    WmiReg reg(w);
    const wstring cv = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    wstring build, release, edition, product, type, s;
    DWORD ubr = 0;
    if (reg.Text(hMachine, cv, L"CurrentBuildNumber", build) == 0) {
        const bool haveUbr = reg.Number(hMachine, cv, L"UBR", ubr) == 0;
        reg.Text(hMachine, cv, L"DisplayVersion", release);
        reg.Text(hMachine, cv, L"EditionID", edition);
        reg.Text(hMachine, cv, L"ProductName", product);
        reg.Text(hMachine, cv, L"InstallationType", type);
        f.windows = DescribeWindows(wcstoul(build.c_str(), nullptr, 10), haveUbr ? std::to_wstring(ubr) : L"", release, edition, product, Lower(type).find(L"server") != wstring::npos);
    }
    step(L"Reading the client...");
    if (reg.Text(hMachine, L"SOFTWARE\\Microsoft\\SMS\\Client\\Configuration\\Client Properties", L"Local SMS Path", s) == 0 && LocalPath(s)) {
        while (s.size() > 3 && s.back() == L'\\') s.pop_back();
        f.ccmDir = s;
        f.logDir = s + L"\\Logs";
    }
    if (reg.Text(hMachine, L"SOFTWARE\\Microsoft\\CCM\\Logging\\@Global", L"LogDirectory", s) == 0 && LocalPath(s)) f.logDir = s;
    const wstring sms = L"SOFTWARE\\Microsoft\\SMS\\Mobile Client";
    reg.Text(hMachine, sms, L"SmsClientVersion", f.version);
    if (f.version.empty()) reg.Text(hMachine, sms, L"ProductVersion", f.version);
    reg.Text(hMachine, sms, L"AssignedSiteCode", f.site);
    f.site = Trim(f.site);
    if (f.site.size() != 3 || std::any_of(f.site.begin(), f.site.end(), [](wchar_t c) { return c > 127 || !iswalnum(c); })) f.site.clear();    // it ends up in a command
    s.clear();
    if (reg.Text(hMachine, L"SOFTWARE\\Microsoft\\CCM\\CcmExec", L"ProvisioningMode", s) == 0) f.provisioning = Lower(Trim(s)) == L"true" ? Tri::Yes : Tri::No;
    vector<wstring> none;
    const wstring win = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion";
    const DWORD r1 = reg.Keys(hMachine, win + L"\\Component Based Servicing\\RebootPending", none), r2 = reg.Keys(hMachine, win + L"\\WindowsUpdate\\Auto Update\\RebootRequired", none);
    f.reboot = r1 == 0 || r2 == 0 ? Tri::Yes : Missing(r1) && Missing(r2) ? Tri::No : Tri::Unknown;

    Wmi c;
    hr = c.Connect(f.pc, L"root\\ccm");
    f.ccmWmi = SUCCEEDED(hr) ? Tri::Yes : hr == static_cast<HRESULT>(WBEM_E_INVALID_NAMESPACE) ? Tri::No : Tri::Unknown;
    if (f.ccmWmi != Tri::Yes) return;
    rows.clear();
    if (SUCCEEDED(c.Query(L"SELECT ClientId FROM CCM_Client", { L"ClientId" }, rows)) && !rows.empty()) f.clientId = rows[0][0];
    rows.clear();
    if (SUCCEEDED(c.Query(L"SELECT Name, CurrentManagementPoint FROM SMS_Authority", { L"Name", L"CurrentManagementPoint" }, rows)))
        for (const WmiRow& r : rows) if (!r[1].empty()) f.mp = r[1];
    Wmi inv;
    rows.clear();
    if (SUCCEEDED(inv.Connect(f.pc, L"root\\ccm\\invagt")) &&
        SUCCEEDED(inv.Query(L"SELECT LastReportDate FROM InventoryActionStatus WHERE InventoryActionID='{00000000-0000-0000-0000-000000000003}'", { L"LastReportDate" }, rows)) && !rows.empty()) {
        const long long at = WmiSeconds(rows[0][0]);
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        const long long here = static_cast<long long>((static_cast<unsigned long long>(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10000000ull);
        if (at) { f.heartbeatKnown = true; f.heartbeatSec = here + f.clockSec - at; }
    }
    Wmi soft;
    rows.clear();
    if (SUCCEEDED(soft.Connect(f.pc, L"root\\ccm\\SoftMgmtAgent"))) {
        if (SUCCEEDED(soft.Query(L"SELECT Size FROM CacheConfig", { L"Size" }, rows)) && !rows.empty()) {
            f.cacheKnown = true;
            f.cacheMB = _wcstoui64(rows[0][0].c_str(), nullptr, 10);
        }
        rows.clear();
        if (f.cacheKnown && SUCCEEDED(soft.Query(L"SELECT ContentSize FROM CacheInfoEx", { L"ContentSize" }, rows)))
            for (const WmiRow& r : rows) f.cacheUsedMB += _wcstoui64(r[0].c_str(), nullptr, 10) / 1024;      // stored in KB
    }
}

static void ExamineFiles(Facts& f, const Step& step) {
    step(L"Reading the client's logs...");
    const DWORD a = GetFileAttributesW(FromHere(f.pc, L"C:\\Windows").c_str());
    if (a == INVALID_FILE_ATTRIBUTES) { f.shareError = ErrorText(static_cast<HRESULT>(GetLastError())); f.logProblem = f.shareError; return; }
    f.share = true;
    const wstring exe = FromHere(f.pc, f.ccmDir + L"\\CcmExec.exe");
    f.installed = FileExists(exe);
    if (f.version.empty() && f.installed) f.version = FileVersion(exe);

    SYSTEMTIME st;
    FILETIME ft;
    GetLocalTime(&st);
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    u.QuadPart -= static_cast<ULONGLONG>(g_set.logDays) * 864000000000ull;
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    FileTimeToSystemTime(&ft, &st);
    const wstring since = TimeText(st);

    std::string raw;
    for (const wchar_t* n : kLogs) {
        const wstring path = FromHere(f.pc, f.logDir + L"\\" + n);
        if (ReadTail(path, 512 * 1024, raw) == 0) CollectErrors(ParseLog(LogText(raw)), n, path, since, f.errors);
    }
    const wstring setup = FromHere(f.pc, SetupLog());
    if (ReadTail(setup, 512 * 1024, raw) == 0) {
        vector<LogLine> l = ParseLog(LogText(raw));
        int code = 0;
        f.setupResult = SetupEnding(l, code);
        CollectErrors(l, L"ccmsetup.log", setup, since, f.errors);
    }
    std::stable_sort(f.errors.begin(), f.errors.end(), [](const LogError& x, const LogError& y) { return x.when > y.when; });
}

static Facts Examine(const wstring& pc, const Step& step) {
    Facts f;
    f.pc = pc;
    step(L"Looking for the PC...");
    CheckNetwork(f);
    if (f.online) {
        if (f.port135 || IsThisPc(pc)) { step(L"Connecting to WMI..."); ExamineWmi(f, step); }
        else { f.wmi = WmiState::Blocked; f.wmiError = L"Port 135 is closed."; }
        if (!f.WrongPc() && f.port445) {
            if (f.wmi != WmiState::Ok) {
                step(L"Reading services...");
                if (SC_HANDLE scm = OpenServices(pc)) {
                    for (int i = 0; i < sCount; ++i) f.svc[i] = ReadService(scm, kSvcName[i]);
                    CloseServiceHandle(scm);
                    if (f.svc[sWinmgmt].state == Svc::Stopped) { f.wmi = WmiState::Broken; f.wmiError = L"The WMI service is stopped."; }
                }
            }
            ExamineFiles(f, step);
        }
        if (f.wmi == WmiState::Ok && !f.share) f.installed = f.svc[sCcmExec].state == Svc::Running || f.svc[sCcmExec].state == Svc::Stopped;
    }
    GetLocalTime(&f.when);
    return f;
}

// ---------------------------------------------------------------------------
// Fixes. These change the PC, and only run after the user confirms.
// ---------------------------------------------------------------------------

struct Outcome { bool ok = false; wstring text; Tri repository = Tri::Unknown; };

static wstring FindPsExec() {
    if (!g_set.psexecPath.empty()) return FileExists(g_set.psexecPath) ? g_set.psexecPath : wstring();
    wchar_t b[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, b, MAX_PATH);
    if (n && n < MAX_PATH) {
        const wstring dir = wstring(b).substr(0, wstring(b).rfind(L'\\') + 1);
        for (const wchar_t* e : { L"PsExec64.exe", L"PsExec.exe" }) if (FileExists(dir + e)) return dir + e;
    }
    for (const wchar_t* e : { L"PsExec64.exe", L"PsExec.exe" }) {
        n = SearchPathW(nullptr, e, nullptr, MAX_PATH, b, nullptr);
        if (n && n < MAX_PATH) return b;
    }
    return wstring();
}

struct Ran { bool started = false; bool finished = false; bool haveCode = false; DWORD code = 0; wstring output, error; };

// Runs a program here, hidden, and collects what it prints.
static Ran RunHere(const wstring& commandLine, DWORD timeoutMs, const std::atomic<bool>& stop) {
    Ran r;
    SECURITY_ATTRIBUTES sa = { sizeof sa, nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) { r.error = ErrorText(static_cast<HRESULT>(GetLastError())); return r; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = si.hStdError = wr;
    PROCESS_INFORMATION pi = {};
    vector<wchar_t> cmd(commandLine.begin(), commandLine.end());
    cmd.push_back(0);
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (!ok) r.error = ErrorText(static_cast<HRESULT>(GetLastError()));
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (ok) {
        r.started = true;
        std::string out;
        const ULONGLONG end = GetTickCount64() + timeoutMs;
        auto drain = [&] {
            char b[4096];
            DWORD have = 0, got = 0;
            while (PeekNamedPipe(rd, nullptr, 0, nullptr, &have, nullptr) && have && ReadFile(rd, b, std::min<DWORD>(have, sizeof b), &got, nullptr) && got) out.append(b, got);
        };
        while (GetTickCount64() < end && !stop) {
            drain();
            if (WaitForSingleObject(pi.hProcess, 200) == WAIT_OBJECT_0) { r.finished = true; break; }
        }
        drain();
        if (r.finished) r.haveCode = GetExitCodeProcess(pi.hProcess, &r.code) != FALSE;
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        r.output = Trim(LogText(out));
    }
    CloseHandle(rd);
    return r;
}
static bool ProcessThere(Wmi& w, const wstring& pid, bool& gone) {
    vector<WmiRow> rows;
    if (FAILED(w.Query((L"SELECT ProcessId FROM Win32_Process WHERE ProcessId=" + pid).c_str(), { L"ProcessId" }, rows))) return false;
    gone = rows.empty();
    return true;
}
// Runs a command on the PC and waits for it: through WMI, or PsExec when WMI is down.
// 'wantOutput' is only used with fixed commands, never with text from the settings file.
static Ran RunThere(const Facts& f, const wstring& command, bool wantOutput, DWORD timeoutMs, const std::atomic<bool>& stop) {
    Ran r;
    if (f.wmi != WmiState::Ok) {
        const wstring ps = FindPsExec();
        if (ps.empty()) { r.error = L"PsExec wasn't found."; return r; }
        r = RunHere(L"\"" + ps + L"\" -nobanner \\\\" + f.pc + L" -s " + command, timeoutMs, stop);
        // PsExec returns its own error code if it couldn't start the command. It then says so.
        const wstring l = Lower(r.output);
        if (r.finished && (l.find(L"couldn't access") != wstring::npos || l.find(L"could not start") != wstring::npos || l.find(L"couldn't install") != wstring::npos || l.find(L"make sure that the default admin$") != wstring::npos)) {
            r.started = false;
            r.error = L"PsExec couldn't run it: " + r.output;
        }
        return r;
    }
    Wmi w;
    HRESULT hr = w.Connect(f.pc, L"root\\cimv2");
    if (FAILED(hr)) { r.error = ErrorText(hr); return r; }
    wstring full = command, there;
    if (wantOutput) {
        GUID g = {};
        wchar_t id[40] = L"";
        if (FAILED(CoCreateGuid(&g)) || !StringFromGUID2(g, id, 40)) { r.error = L"Couldn't make a temporary file name."; return r; }
        there = L"C:\\Windows\\Temp\\MECMClientDoctor-" + wstring(id + 1, 36) + L".txt";
        full = L"C:\\Windows\\System32\\cmd.exe /v:on /c \"" + command + L" > " + there + L" 2>&1 & echo EXIT=!errorlevel!>> " + there + L"\"";
    }
    Com<IWbemClassObject> out;
    hr = w.Call(L"Win32_Process", L"Win32_Process", L"Create", [&](IWbemClassObject* in) {
        Bstr c(full);
        VARIANT v;
        v.vt = VT_BSTR;
        v.bstrVal = c;
        in->Put(L"CommandLine", 0, &v, 0);
    }, out);
    if (FAILED(hr) || !out) { r.error = FAILED(hr) ? ErrorText(hr) : wstring(L"No answer."); return r; }
    Variant rv, pid;
    out->Get(L"ReturnValue", 0, &rv.v, nullptr, nullptr);
    out->Get(L"ProcessId", 0, &pid.v, nullptr, nullptr);
    if (rv.Text() != L"0") {
        r.error = rv.Text() == L"2" ? L"Access denied. Security software may be blocking commands sent through WMI." : rv.Text() == L"9" ? L"The program wasn't found on the PC." : L"Windows refused to start it (code " + rv.Text() + L").";
        return r;
    }
    r.started = true;
    const ULONGLONG end = GetTickCount64() + timeoutMs;
    int misses = 0;
    while (GetTickCount64() < end && !stop) {
        Sleep(1000);
        bool gone = false;
        if (!ProcessThere(w, pid.Text(), gone)) { if (++misses > 5) { r.error = L"Lost the connection while waiting."; break; } continue; }
        misses = 0;
        if (gone) { r.finished = true; break; }
    }
    if (wantOutput) {
        std::string raw;
        const wstring here = FromHere(f.pc, there);
        if (r.finished && ReadTail(here, 65536, raw) == 0) {
            r.output = Trim(LogText(raw));
            const size_t at = r.output.rfind(L"EXIT=");
            if (at != wstring::npos) { r.haveCode = true; r.code = wcstoul(r.output.c_str() + at + 5, nullptr, 10); r.output = Trim(r.output.substr(0, at)); }
        }
        DeleteFileW(here.c_str());
    }
    return r;
}
static Tri RepositoryState(const wstring& output) {
    const wstring l = Lower(output);
    if (l.find(L"inconsistent") != wstring::npos || l.find(L"not consistent") != wstring::npos) return Tri::No;
    if (l.find(L"is consistent") != wstring::npos) return Tri::Yes;
    return Tri::Unknown;
}

static bool WaitService(SC_HANDLE s, DWORD want, DWORD timeoutMs, const std::atomic<bool>& stop) {
    const ULONGLONG end = GetTickCount64() + timeoutMs;
    SERVICE_STATUS st = {};
    while (QueryServiceStatus(s, &st)) {
        if (st.dwCurrentState == want) return true;
        if (GetTickCount64() > end || stop) return false;
        Sleep(500);
    }
    return false;
}
static wstring StartOne(SC_HANDLE scm, int which, bool enable, const std::atomic<bool>& stop, bool& ok) {
    SC_HANDLE s = OpenServiceW(scm, kSvcName[which], SERVICE_START | SERVICE_QUERY_STATUS | (enable ? SERVICE_CHANGE_CONFIG : 0));
    ok = false;
    if (!s) return wstring(kSvcLabel[which]) + L": " + ErrorText(static_cast<HRESULT>(GetLastError()));
    wstring r;
    if (enable) {
        if (!ChangeServiceConfigW(s, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr)) {
            r = wstring(kSvcLabel[which]) + L": couldn't be enabled. " + ErrorText(static_cast<HRESULT>(GetLastError()));
            CloseServiceHandle(s);
            return r;
        }
        if (which == sCcmExec) { SERVICE_DELAYED_AUTO_START_INFO d = { TRUE }; ChangeServiceConfig2W(s, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &d); }
        r = L"set to start automatically and ";
    }
    if (!StartServiceW(s, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) r = wstring(kSvcLabel[which]) + L": couldn't be started. " + ErrorText(static_cast<HRESULT>(GetLastError()));
    else {
        ok = WaitService(s, SERVICE_RUNNING, 60000, stop);
        r = wstring(kSvcLabel[which]) + L": " + r + (ok ? L"started" : L"told to start, but it wasn't running after a minute");
    }
    CloseServiceHandle(s);
    return r;
}
static bool Trigger(Wmi& c, const wchar_t* id) {
    Com<IWbemClassObject> out;
    return SUCCEEDED(c.Call(L"SMS_Client", L"SMS_Client", L"TriggerSchedule", [&](IWbemClassObject* in) {
        Bstr b(id);
        VARIANT v;
        v.vt = VT_BSTR;
        v.bstrVal = b;
        in->Put(L"sScheduleID", 0, &v, 0);
    }, out));
}

// Follows ccmsetup.log until setup ends. ccmsetup can log "exiting with return code 0" when it hands
// over to its own service, so that line only counts once no ccmsetup process is left. Without WMI,
// it counts once the log has been quiet for a minute.
static Outcome WatchSetup(const Facts& f, long long from, const Step& step, const std::atomic<bool>& stop) {
    Outcome o;
    const wstring log = FromHere(f.pc, SetupLog());
    const ULONGLONG end = GetTickCount64() + 30ull * 60000;
    wstring last;
    ULONGLONG changed = GetTickCount64();
    Wmi w;
    const bool wmi = f.wmi == WmiState::Ok && SUCCEEDED(w.Connect(f.pc, L"root\\cimv2"));
    while (GetTickCount64() < end && !stop) {
        for (int i = 0; i < 20 && !stop; ++i) Sleep(200);
        bool over = GetTickCount64() - changed > 60000;
        if (wmi) {
            vector<WmiRow> rows;
            over = SUCCEEDED(w.Query(L"SELECT Name FROM Win32_Process WHERE Name='ccmsetup.exe'", { L"Name" }, rows)) && rows.empty();
        }
        std::string raw;
        if (ReadTail(log, 512 * 1024, raw, nullptr, from) == 0) {
            const vector<LogLine> l = ParseLog(LogText(raw));
            int code = -1;
            const wstring ending = SetupEnding(l, code);
            if (!l.empty() && l.back().when + l.back().text != last) {
                last = l.back().when + l.back().text;
                changed = GetTickCount64();
                step(L"Reinstalling: " + l.back().text.substr(0, 150));
                if (!wmi) over = false;
            }
            if (code >= 0 && over) { o.ok = code == 0 || code == 7; o.text = L"Setup " + ending; return o; }
        }
    }
    o.text = stop ? L"Stopped watching. Setup carries on by itself on the PC." : L"Setup hadn't finished after 30 minutes. Look at ccmsetup.log.";
    return o;
}

static Outcome DoFix(Fix x, const Facts& f, const Step& step, const std::atomic<bool>& stop) {
    Outcome o;
    // Make sure it is still the same PC, and that nothing has started in the meantime.
    step(L"Checking the PC again...");
    Wmi w;
    HRESULT hr = f.wmi == WmiState::Ok ? w.Connect(f.pc, L"root\\cimv2") : S_FALSE;
    if (FAILED(hr)) { o.text = L"Nothing was changed. The PC no longer answers: " + ErrorText(hr); return o; }
    if (hr == S_OK) {
        vector<WmiRow> rows;
        if (FAILED(w.Query(L"SELECT Name FROM Win32_ComputerSystem", { L"Name" }, rows)) || rows.empty() || Upper(rows[0][0]) != Upper(f.actualName)) {
            o.text = L"Nothing was changed. A different PC now answers to this name. Examine it again.";
            return o;
        }
        const wstring busy = FindBusy(w);
        if (!busy.empty()) { o.text = L"Nothing was changed. " + busy + L" on the PC."; return o; }
    }
    const wchar_t* sent = L"The command was sent, but it hadn't finished. It carries on by itself on the PC.";
    auto run = [&](const wstring& cmd, DWORD minutes) {
        Ran r = RunThere(f, cmd, false, minutes * 60000, stop);
        if (!r.started) o.text = L"Couldn't run it. " + r.error;
        else if (!r.finished) o.text = r.error.empty() ? wstring(sent) : r.error + L" The command may still be running on the PC.";
        else { o.ok = !r.haveCode || r.code == 0; o.text = !r.haveCode ? wstring(L"Finished.") : r.code == 0 ? wstring(L"Finished without errors.") : L"Ended with code " + std::to_wstring(r.code) + L"."; }
    };
    switch (x) {
    case fxStart: {
        SC_HANDLE scm = OpenServices(f.pc);
        if (!scm) { o.text = L"Couldn't reach the services. " + ErrorText(static_cast<HRESULT>(GetLastError())); break; }
        o.ok = true;
        for (int i : { sWinmgmt, sCcmExec, sRemote }) {
            const Service s = ReadService(scm, kSvcName[i]);
            if (s.state != Svc::Stopped || (i == sRemote && s.disabled)) continue;
            step(wstring(L"Starting ") + kSvcLabel[i] + L"...");
            bool ok = false;
            o.text += (o.text.empty() ? L"" : L". ") + StartOne(scm, i, s.disabled, stop, ok);
            o.ok = o.ok && ok;
        }
        if (o.text.empty()) o.text = L"The services were already running.";
        CloseServiceHandle(scm);
        break;
    }
    case fxRestart: {
        SC_HANDLE scm = OpenServices(f.pc);
        SC_HANDLE s = scm ? OpenServiceW(scm, kSvcName[sCcmExec], SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS) : nullptr;
        if (!s) o.text = L"Couldn't reach the service. " + ErrorText(static_cast<HRESULT>(GetLastError()));
        else {
            step(L"Stopping the client service. This can take a minute or two...");
            SERVICE_STATUS st = {};
            if (!ControlService(s, SERVICE_CONTROL_STOP, &st) && GetLastError() != ERROR_SERVICE_NOT_ACTIVE) o.text = L"Couldn't stop the service. " + ErrorText(static_cast<HRESULT>(GetLastError()));
            else {
                // Once it has been told to stop, always see it through, so the PC isn't left without the service.
                const std::atomic<bool> never(false);
                const bool stopped = WaitService(s, SERVICE_STOPPED, 180000, never);
                if (!stopped) o.text = L"The service was still stopping after 3 minutes. Examine the PC again shortly, then start the service.";
                else {
                    step(L"Starting the client service...");
                    o.text = StartOne(scm, sCcmExec, false, never, o.ok);
                    if (o.ok) o.text = L"Stopped and started.";
                }
            }
            CloseServiceHandle(s);
        }
        if (scm) CloseServiceHandle(scm);
        break;
    }
    case fxProvision: case fxPolicy: {
        Wmi c;
        hr = c.Connect(f.pc, L"root\\ccm");
        if (FAILED(hr)) { o.text = L"Couldn't reach the client. " + ErrorText(hr); break; }
        if (x == fxProvision) {
            step(L"Ending provisioning mode...");
            Com<IWbemClassObject> out;
            hr = c.Call(L"SMS_Client", L"SMS_Client", L"SetClientProvisioningMode", [&](IWbemClassObject* in) {
                VARIANT v;
                v.vt = VT_BOOL;
                v.boolVal = VARIANT_FALSE;
                in->Put(L"bEnable", 0, &v, 0);
            }, out);
            o.ok = SUCCEEDED(hr);
            o.text = o.ok ? wstring(L"The client was told to leave provisioning mode.") : L"The client refused. " + ErrorText(hr);
            break;
        }
        static const struct { const wchar_t* id; const wchar_t* what; } task[] = {
            { L"{00000000-0000-0000-0000-000000000021}", L"policy request" }, { L"{00000000-0000-0000-0000-000000000022}", L"policy evaluation" },
            { L"{00000000-0000-0000-0000-000000000003}", L"heartbeat" }, { L"{00000000-0000-0000-0000-000000000121}", L"deployment check" } };
        wstring good, failed;
        for (const auto& t : task) {
            step(wstring(L"Asking for: ") + t.what + L"...");
            wstring& list = Trigger(c, t.id) ? good : failed;
            list += (list.empty() ? L"" : L", ") + wstring(t.what);
            for (int i = 0; i < 10 && !stop; ++i) Sleep(200);
        }
        o.ok = failed.empty();
        o.text = (good.empty() ? wstring() : L"Started: " + good + L".") + (failed.empty() ? L" Results can take a few minutes to show." : L" Refused: " + failed + L".");
        o.text = Trim(o.text);
        break;
    }
    case fxEval:
        step(L"Running the client health check...");
        run(L"\"" + f.ccmDir + L"\\ccmeval.exe\"", 15);
        if (o.ok) o.text += L" See CcmEval.log for what it found.";
        break;
    case fxRepair:
        step(L"Repairing the client. This takes several minutes...");
        run(L"\"" + f.ccmDir + L"\\ccmrepair.exe\"", 30);
        break;
    case fxWmiCheck: case fxWmiSalvage: {
        step(x == fxWmiCheck ? L"Checking the WMI repository..." : L"Salvaging the WMI repository...");
        const Ran r = RunThere(f, x == fxWmiCheck ? L"C:\\Windows\\System32\\wbem\\winmgmt.exe /verifyrepository" : L"C:\\Windows\\System32\\wbem\\winmgmt.exe /salvagerepository", true, 10 * 60000, stop);
        if (!r.started) { o.text = L"Couldn't run it. " + r.error; break; }
        if (!r.finished) { o.text = r.error.empty() ? wstring(sent) : r.error; break; }
        o.repository = RepositoryState(r.output);
        o.ok = x == fxWmiCheck ? o.repository != Tri::Unknown : !r.haveCode || r.code == 0;
        o.text = !r.output.empty() ? L"The PC said: " + r.output : r.haveCode ? L"Ended with code " + std::to_wstring(r.code) + L", with no message." : wstring(L"Finished, but there was no message.");
        break;
    }
    case fxReinstall: {
        long long from = 0;
        std::string raw;
        if (ReadTail(FromHere(f.pc, SetupLog()), 1, raw, &from) != 0) from = 0;
        step(L"Starting the reinstall...");
        const Ran r = RunThere(f, ReinstallCommand(g_set, f.site), false, f.wmi == WmiState::Ok ? 0 : 30000, stop);     // its log is followed instead
        if (!r.started) { o.text = L"Couldn't run it. " + r.error; break; }
        if (!f.share) { o.text = L"Setup was started, but its log can't be read from here. Examine the PC again in about 10 minutes."; o.ok = true; break; }
        o = WatchSetup(f, from, step, stop);
        break;
    }
    default: o.text = L"Unknown fix."; break;
    }
    return o;
}

static wstring ReportText(const Facts& f, const Diagnosis& d, const wstring& doneHere) {
    wstring r = L"MECM client check: " + Upper(f.pc) + L" - " + d.headline + (f.when.wYear ? L"  (" + TimeText(f.when) + L")" : L"") + L"\r\n";
    for (const Finding& x : d.findings) {
        wstring l = L"  " + x.check + L":";
        l.resize(std::max<size_t>(l.size() + 1, 28), L' ');
        r += l + x.result + (x.meaning.empty() || x.tone == Tone::Good || x.tone == Tone::Plain ? L"" : L" - " + x.meaning) + L"\r\n";
    }
    if (!f.errors.empty()) {
        r += L"\r\nLatest log errors:\r\n";
        for (size_t i = 0; i < f.errors.size() && i < 8; ++i) r += L"  " + f.errors[i].when + L"  " + f.errors[i].log + L": " + f.errors[i].text.substr(0, 200) + L"\r\n";
    }
    if (!doneHere.empty()) r += L"\r\nWhat was done:\r\n" + doneHere;
    return r;
}

// ---------------------------------------------------------------------------
// Background work: one thing at a time
// ---------------------------------------------------------------------------

struct Message { int run = 0; bool done = false; wstring step; bool wasFix = false; Fix fix = fxStart; Outcome outcome; Facts facts; };
enum { WM_APP_MESSAGE = WM_APP + 1 };

// ---------------------------------------------------------------------------
// User interface
// ---------------------------------------------------------------------------

struct Theme { COLORREF bg, panel, text, muted, accent, onAccent, line, button, selected, good, warn, bad; };
static const Theme kDark  = { RGB(30, 32, 36), RGB(39, 42, 47), RGB(230, 232, 235), RGB(155, 161, 170), RGB(86, 168, 245), RGB(12, 24, 38), RGB(62, 66, 73), RGB(52, 56, 63), RGB(38, 79, 120), RGB(110, 206, 130), RGB(240, 190, 90), RGB(250, 125, 120) };
static const Theme kLight = { RGB(243, 244, 246), RGB(255, 255, 255), RGB(28, 31, 35), RGB(94, 100, 109), RGB(0, 95, 184), RGB(255, 255, 255), RGB(208, 212, 218), RGB(229, 232, 236), RGB(196, 222, 245), RGB(20, 115, 50), RGB(145, 85, 0), RGB(185, 30, 30) };
static const Theme& T() { return g_set.dark ? kDark : kLight; }

enum { idPc = 100, idExamine, idStop, idFindings, idErrors, idDone, idCopy, idLogs, idTheme, idSettings, idAbout, idExit, idFix = 200 };

static HINSTANCE g_inst;
static HWND g_wnd, g_pcBox, g_examine, g_stop, g_findings, g_errors, g_done, g_copy, g_logs, g_theme, g_settings, g_about, g_exit, g_fix[fxCount];
static HFONT g_font, g_bold, g_big;
static HBRUSH g_bgBrush, g_panelBrush;
static int g_dpi = 96;
static HWND g_lastFocus;
static RECT g_headAt, g_findAt, g_errAt, g_fixAt, g_doneAt;
static wstring g_status = L"Type a PC name, then press Examine (F5).";
static Facts g_facts;                       // the PC that was examined last
static bool g_have = false;
static Diagnosis g_diag;
static Tri g_repository = Tri::Unknown;
static wstring g_doneText;                  // for the current PC
static int g_run = 0;
static bool g_busy = false, g_fixing = false;
static Fix g_curFix = fxStart;
static wstring g_afterFix;
static std::shared_ptr<std::atomic<bool>> g_stopFlag;

static int S(int v) { return MulDiv(v, g_dpi, 96); }
static wstring WindowText(HWND h) {
    int n = GetWindowTextLengthW(h);
    vector<wchar_t> b(static_cast<size_t>(n) + 1);
    GetWindowTextW(h, b.data(), n + 1);
    return b.data();
}
static bool HighContrast() {
    HIGHCONTRASTW hc = { sizeof hc, 0, nullptr };
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}
static COLORREF ToneColor(Tone t) {
    return t == Tone::Good ? T().good : t == Tone::Warn ? T().warn : t == Tone::Bad ? T().bad : t == Tone::Muted ? T().muted : T().text;
}
static int Ask(const wstring& text, UINT flags) { return MessageBoxW(g_wnd, text.c_str(), kAppName, flags); }
static void SetStatus(const wstring& s) {
    g_status = s;
    RECT r;
    GetClientRect(g_wnd, &r);
    r.top = r.bottom - S(30);
    InvalidateRect(g_wnd, &r, FALSE);
}
static void Enable(HWND c, bool on) {       // never leaves the keyboard on a disabled button
    if (!on && GetFocus() == c) SetFocus(g_findings);
    if (!on && g_lastFocus == c) g_lastFocus = g_findings;
    EnableWindow(c, on);
    InvalidateRect(c, nullptr, FALSE);
}
static wstring TypedPc() {
    wstring n = Trim(WindowText(g_pcBox));
    while (!n.empty() && n[0] == L'\\') n.erase(0, 1);
    return Upper(n);
}
// Fixes only apply to the PC on screen. If another name has been typed, they are off.
static bool SameAsTyped() { return g_have && TypedPc() == g_facts.pc; }

static void UpdateButtons() {
    const bool ps = !FindPsExec().empty(), same = SameAsTyped();
    for (int i = 0; i < fxCount; ++i) Enable(g_fix[i], !g_busy && same && WhyNot(static_cast<Fix>(i), g_facts, g_repository, ps, g_set).empty());
    Enable(g_examine, !g_busy);
    Enable(g_stop, g_busy);
    Enable(g_copy, g_have && !g_busy);
    Enable(g_logs, g_have && !g_busy && g_facts.share);
    InvalidateRect(g_wnd, &g_headAt, FALSE);
    InvalidateRect(g_wnd, &g_fixAt, FALSE);
}
// The first suggested fix that can run now.
static bool FirstFix(Fix& x) {
    for (Fix y : g_diag.suggested) if (IsWindowEnabled(g_fix[y])) { x = y; return true; }
    return false;
}
static void ShowDone() {
    if (WindowText(g_done) == g_doneText) return;
    SetWindowTextW(g_done, g_doneText.c_str());
    SendMessageW(g_done, EM_SETSEL, g_doneText.size(), static_cast<LPARAM>(g_doneText.size()));
    SendMessageW(g_done, EM_SCROLLCARET, 0, 0);
}
static void ShowFacts() {
    g_diag = g_have ? Diagnose(g_facts, g_repository, g_set) : Diagnosis();
    ListView_SetItemState(g_findings, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(g_errors, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(g_findings, static_cast<int>(g_diag.findings.size()), 0);
    ListView_SetItemCountEx(g_errors, g_have ? static_cast<int>(g_facts.errors.size()) : 0, 0);
    InvalidateRect(g_findings, nullptr, TRUE);
    InvalidateRect(g_errors, nullptr, TRUE);
    InvalidateRect(g_wnd, nullptr, TRUE);
    ShowDone();
    UpdateButtons();
}
static void Post(Message* m) { if (!PostMessageW(g_wnd, WM_APP_MESSAGE, 0, reinterpret_cast<LPARAM>(m))) delete m; }

static void StartWork(bool fixing, Fix x, const wstring& pc) {
    g_busy = true;
    g_fixing = fixing;
    g_curFix = x;
    const int run = ++g_run;
    g_stopFlag = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> stop = g_stopFlag;
    const Facts facts = g_facts;
    std::thread([=] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        Step step = [run](const wstring& t) { Message* m = new Message; m->run = run; m->step = t; Post(m); };
        Message* m = new Message;
        m->run = run;
        m->done = true;
        m->wasFix = fixing;
        m->fix = x;
        if (fixing) m->outcome = DoFix(x, facts, step, *stop);
        else m->facts = Examine(pc, step);
        Post(m);
        CoUninitialize();
    }).detach();
    UpdateButtons();
}
static void StartExamine() {
    if (g_busy) return;
    const wstring pc = TypedPc();
    if (!ValidPcName(pc)) { SetStatus(pc.empty() ? L"Type a PC name first." : L"\"" + pc + L"\" isn't a valid PC name."); SetFocus(g_pcBox); return; }
    if (!g_have || pc != g_facts.pc) { g_repository = Tri::Unknown; g_doneText.clear(); g_afterFix.clear(); }
    g_have = false;
    g_facts = Facts();
    g_facts.pc = pc;
    ShowFacts();
    StartWork(false, fxStart, pc);
}
static wstring UserName() {
    wchar_t u[256] = L"";
    DWORD n = 256;
    GetUserNameW(u, &n);
    return u;
}
static void Record(const wstring& pc, Fix x, const wstring& result) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    const wstring line = TimeText(t) + L"  " + kFix[x].name + L": " + result + L"\r\n";
    if (pc == g_facts.pc) g_doneText += line;
    if (!WriteText(HistoryFile(), TimeText(t) + L"\t" + pc + L"\t" + UserName() + L"\t" + kFix[x].name + L"\t" + result + L"\r\n", OPEN_ALWAYS)) SetStatus(L"Couldn't write to " + HistoryFile());
}
static void StartFix(Fix x) {
    if (g_busy || !SameAsTyped()) return;
    const wstring why = WhyNot(x, g_facts, g_repository, !FindPsExec().empty(), g_set);
    if (!why.empty()) { SetStatus(why); return; }
    wstring q = wstring(kFix[x].name) + L" on " + g_facts.pc + (g_facts.actualName.empty() || SamePc(g_facts.actualName, g_facts.pc) ? L"" : L" (" + g_facts.actualName + L")") + L"?\n\n" + kFix[x].confirm;
    if (!g_facts.user.empty()) q += L"\n\nSigned in: " + g_facts.user;
    if (x == fxReinstall) q += L"\n\nThis command will run on the PC:\n" + ReinstallCommand(g_set, g_facts.site);
    if (x != fxWmiCheck && g_facts.wmi != WmiState::Ok && g_facts.actualName.empty()) q += L"\n\nWMI isn't working, so the PC's own name couldn't be confirmed. Make sure this is the right PC.";
    const bool strong = x == fxWmiSalvage || x == fxRepair || x == fxReinstall;
    if (Ask(q, MB_YESNO | (strong ? MB_ICONWARNING | MB_DEFBUTTON2 : MB_ICONQUESTION)) != IDYES) return;
    if (g_busy || !SameAsTyped()) return;
    Record(g_facts.pc, x, L"started");
    ShowDone();
    StartWork(true, x, g_facts.pc);
}
static void StopWork() {
    if (!g_busy) return;
    *g_stopFlag = true;
    if (g_fixing) { SetStatus(L"Stopping. A step that has already been sent to the PC can't be taken back..."); Enable(g_stop, false); return; }
    ++g_run;                                // a late answer will be ignored
    g_busy = false;
    ShowFacts();
    SetStatus(L"Stopped.");
}
static void OnMessage(Message* raw) {
    std::unique_ptr<Message> m(raw);
    if (m->run != g_run || !g_busy) return;
    if (!m->done) { SetStatus((g_afterFix.empty() ? L"" : g_afterFix + L"  ") + m->step); return; }
    g_busy = false;
    if (m->wasFix) {
        g_fixing = false;
        Record(g_facts.pc, m->fix, m->outcome.text);
        if (m->fix == fxWmiCheck && m->outcome.repository != Tri::Unknown) g_repository = m->outcome.repository;
        if (m->fix == fxWmiSalvage) g_repository = m->outcome.repository == Tri::Yes ? Tri::Yes : Tri::Unknown;      // check again before another
        g_afterFix = wstring(kFix[m->fix].name) + (m->outcome.ok ? L": done." : L": not successful, see \"What was done\".");
        const wstring pc = g_facts.pc;
        ShowDone();
        SetWindowTextW(g_pcBox, pc.c_str());
        StartWork(false, fxStart, pc);      // see what changed; the old findings stay up meanwhile
        return;
    }
    g_facts = m->facts;
    g_have = true;
    ShowFacts();
    wstring s = g_afterFix;
    g_afterFix.clear();
    if (g_diag.tone != Tone::Muted || g_facts.online) {
        Fix x = fxStart;
        wstring next;
        if (!g_facts.busy.empty()) next = L"Wait for the PC to finish, then examine it again.";
        else if (FirstFix(x)) next = wstring(L"Try first: ") + kFix[x].name + L".";
        else if (!g_diag.suggested.empty()) next = wstring(kFix[g_diag.suggested[0]].name) + L" is needed, but it's off. " + WhyNot(g_diag.suggested[0], g_facts, g_repository, !FindPsExec().empty(), g_set);
        s += (s.empty() || next.empty() ? L"" : L"  ") + next;
    }
    SetStatus(s.empty() ? L"Examined " + g_facts.pc + L"." : s);
}

static bool CopyText(const wstring& t) {
    bool ok = false;
    for (int i = 0; i < 5 && !ok; ++i) { ok = OpenClipboard(g_wnd) != FALSE; if (!ok) Sleep(30); }
    if (!ok) return false;
    ok = false;
    EmptyClipboard();
    const size_t cb = (t.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, cb)) {
        if (void* p = GlobalLock(h)) { memcpy(p, t.c_str(), cb); GlobalUnlock(h); ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr; }
        if (!ok) GlobalFree(h);
    }
    CloseClipboard();
    return ok;
}
static wstring FindLogViewer() {
    if (!g_set.logViewer.empty()) return FileExists(g_set.logViewer) ? g_set.logViewer : wstring();
    wchar_t b[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, b, MAX_PATH);
    if (n && n < MAX_PATH) {
        const wstring dir = wstring(b).substr(0, wstring(b).rfind(L'\\') + 1);
        for (const wchar_t* e : { L"CMLogView.exe", L"CMTrace.exe" }) if (FileExists(dir + e)) return dir + e;
    }
    n = GetWindowsDirectoryW(b, MAX_PATH);
    if (n && n < MAX_PATH && FileExists(wstring(b) + L"\\CCM\\CMTrace.exe")) return wstring(b) + L"\\CCM\\CMTrace.exe";
    return wstring();
}
static void Launch(const wstring& file, const wstring& args) {
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(g_wnd, L"open", file.c_str(), args.empty() ? nullptr : args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32)
        SetStatus(L"Couldn't open " + file + L": " + ErrorText(static_cast<HRESULT>(GetLastError())));
}
static void OpenSelectedLog() {
    const int i = ListView_GetNextItem(g_errors, -1, LVNI_SELECTED);
    if (!g_have || i < 0 || i >= static_cast<int>(g_facts.errors.size())) return;
    const wstring path = g_facts.errors[static_cast<size_t>(i)].path, viewer = FindLogViewer();
    if (viewer.empty()) Launch(L"notepad.exe", L"\"" + path + L"\"");
    else Launch(viewer, L"\"" + path + L"\"");
}

static void Layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    const int w = rc.right, h = rc.bottom, pad = S(12), gap = S(6), btn = S(30), lab = S(22), foot = S(30);
    HDWP d = BeginDeferWindowPos(24);
    auto put = [&](HWND c, int x, int y, int cw, int ch) { if (d) d = DeferWindowPos(d, c, nullptr, x, y, std::max(1, cw), std::max(1, ch), SWP_NOZORDER | SWP_NOACTIVATE); };
    put(g_pcBox, pad + S(24), pad + S(2), S(190), S(26));
    put(g_examine, pad + S(222), pad, S(120), btn);
    put(g_stop, pad + S(348), pad, S(64), btn);
    g_headAt = { pad + S(430), pad, w - pad, pad + btn };
    const int top = pad + btn + S(10), bottom = h - foot - gap - btn - S(10), right = std::min(S(380), w * 34 / 100), left = w - 2 * pad - right - S(14), x2 = pad + left + S(14);
    int y = h - foot - gap - btn;
    int x = pad;
    for (HWND c : { g_copy, g_logs, g_theme, g_settings, g_about, g_exit }) { const int cw = c == g_logs ? S(120) : S(100); put(c, x, y, cw, btn); x += cw + gap; }
    g_findAt = { pad, top, pad + left, top + lab };
    const int body = bottom - top - 2 * lab - S(10), fh = body * 62 / 100;
    put(g_findings, pad, top + lab, left, fh);
    y = top + lab + fh + S(10);
    g_errAt = { pad, y, pad + left, y + lab };
    put(g_errors, pad, y + lab, left, bottom - y - lab);
    g_fixAt = { x2, top, w - pad, top + lab };
    const int each = S(42), step = each + S(4);
    y = top + lab;
    for (HWND c : g_fix) { put(c, x2, y, right, each); y += step; }
    y += S(6);
    g_doneAt = { x2, y, w - pad, y + lab };
    put(g_done, x2, y + lab, right, bottom - y - lab);
    if (d) EndDeferWindowPos(d);
    InvalidateRect(g_wnd, nullptr, TRUE);
}
static void MakeFonts() {
    for (HFONT f : { g_font, g_bold, g_big }) if (f) DeleteObject(f);
    auto make = [](int px, int weight) { return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"); };
    g_font = make(13, FW_NORMAL);
    g_bold = make(13, FW_SEMIBOLD);
    g_big = make(18, FW_SEMIBOLD);
    for (HWND c = GetWindow(g_wnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), FALSE);
    for (HWND c : { g_pcBox, g_done }) SendMessageW(c, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(6), S(6)));
}
static void ApplyTheme() {
    for (HBRUSH b : { g_bgBrush, g_panelBrush }) if (b) DeleteObject(b);
    g_bgBrush = CreateSolidBrush(T().bg);
    g_panelBrush = CreateSolidBrush(T().panel);
    BOOL dark = g_set.dark;
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    const wchar_t* th = g_set.dark ? L"DarkMode_Explorer" : L"Explorer";
    SetWindowTheme(g_done, th, nullptr);
    for (HWND l : { g_findings, g_errors }) {
        SetWindowTheme(l, th, nullptr);
        ListView_SetBkColor(l, T().panel);
        ListView_SetTextBkColor(l, CLR_NONE);
        ListView_SetTextColor(l, T().text);
    }
    SetWindowTextW(g_theme, g_set.dark ? L"Light" : L"Dark");
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}
static void ReloadIfEdited() {
    const FILETIME t = FileTimeOf(SettingsFile());
    if (CompareFileTime(&t, &g_setTime) == 0) return;
    const int w = g_set.width, h = g_set.height;
    const bool mx = g_set.maximized;
    LoadSettings();
    g_set.width = w; g_set.height = h; g_set.maximized = mx;
    ApplyTheme();
    if (!g_busy) ShowFacts();
    SetStatus(g_setBroken ? L"MECMClientDoctor.json has a typo, so it was ignored. In paths, use \\\\ for each \\." : L"Settings reloaded.");
}

static void DrawButton(const DRAWITEMSTRUCT* d) {
    RECT r = d->rcItem;
    const bool off = (d->itemState & ODS_DISABLED) != 0, down = (d->itemState & ODS_SELECTED) != 0, isFix = d->CtlID >= idFix && d->CtlID < idFix + fxCount;
    const Fix x = static_cast<Fix>(isFix ? d->CtlID - idFix : 0);
    Fix lead = fxStart;
    const bool wanted = isFix && g_have && !off && std::find(g_diag.suggested.begin(), g_diag.suggested.end(), x) != g_diag.suggested.end(), first = wanted && FirstFix(lead) && lead == x;
    const bool primary = d->CtlID == idExamine;
    FillRect(d->hDC, &r, g_bgBrush);
    SetBkMode(d->hDC, TRANSPARENT);
    COLORREF fill = primary && !off ? T().accent : T().button;
    if (down) fill = RGB(GetRValue(fill) * 85 / 100, GetGValue(fill) * 85 / 100, GetBValue(fill) * 85 / 100);
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, first ? S(2) : 1, wanted ? T().accent : primary && !off ? fill : T().line);
    HGDIOBJ ob = SelectObject(d->hDC, b), op = SelectObject(d->hDC, p), of = SelectObject(d->hDC, primary || isFix ? g_bold : g_font);
    RoundRect(d->hDC, r.left, r.top, r.right, r.bottom, S(6), S(6));
    SelectObject(d->hDC, ob);
    SelectObject(d->hDC, op);
    DeleteObject(b);
    DeleteObject(p);
    SetTextColor(d->hDC, off ? T().muted : primary ? T().onAccent : T().text);
    if (isFix) {
        RECT a = { r.left + S(10), r.top + S(4), r.right - S(10), r.top + S(22) }, c = { r.left + S(10), r.top + S(21), r.right - S(10), r.bottom - S(3) };
        if (wanted) {
            RECT tag = a;
            SetTextColor(d->hDC, T().accent);
            DrawTextW(d->hDC, first ? L"Try first" : L"Then", -1, &tag, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
            SetTextColor(d->hDC, T().text);
            a.right -= S(62);
        }
        DrawTextW(d->hDC, kFix[x].name, -1, &a, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(d->hDC, g_font);
        SetTextColor(d->hDC, T().muted);
        wstring t = kFix[x].brief;
        if (x == fxReinstall && g_set.reinstallCommand.empty()) t = L"Off until reinstallCommand is set in Settings";
        DrawTextW(d->hDC, t.c_str(), -1, &c, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    } else DrawTextW(d->hDC, WindowText(d->hwndItem).c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) {
        InflateRect(&r, -S(3), -S(3));
        SetTextColor(d->hDC, T().text);
        SetBkColor(d->hDC, T().bg);
        DrawFocusRect(d->hDC, &r);
    }
    SelectObject(d->hDC, of);
}

static const wchar_t* const kFindHead[3] = { L"Check", L"Result", L"What it means" };
static const wchar_t* const kErrHead[3] = { L"Time", L"Log", L"Error" };
// Paints the column headings in the current theme.
static LRESULT CALLBACK ListProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_NOTIFY && !HighContrast()) {
        const NMHDR* n = reinterpret_cast<NMHDR*>(l);
        if (n->code == NM_CUSTOMDRAW && n->hwndFrom == ListView_GetHeader(h)) {
            const NMCUSTOMDRAW* c = reinterpret_cast<NMCUSTOMDRAW*>(l);
            const DWORD stage = c->dwDrawStage;
            if (stage == CDDS_PREPAINT || stage == CDDS_POSTPAINT || stage == CDDS_ITEMPREPAINT) {
                RECT r = c->rc;
                if (stage != CDDS_ITEMPREPAINT) GetClientRect(n->hwndFrom, &r);
                if (stage == CDDS_POSTPAINT) { RECT last = {}; Header_GetItemRect(n->hwndFrom, 2, &last); r.left = last.right; }
                HBRUSH b = CreateSolidBrush(T().button);
                if (r.left < r.right) FillRect(c->hdc, &r, b);
                DeleteObject(b);
                if (stage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
                if (stage == CDDS_POSTPAINT) return 0;
                const size_t i = c->dwItemSpec;
                r.left += S(7);
                SetBkMode(c->hdc, TRANSPARENT);
                SetTextColor(c->hdc, T().muted);
                HGDIOBJ old = SelectObject(c->hdc, g_font);
                if (i < 3) DrawTextW(c->hdc, h == g_findings ? kFindHead[i] : kErrHead[i], -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                SelectObject(c->hdc, old);
                return CDRF_SKIPDEFAULT;
            }
        }
    }
    return DefSubclassProc(h, m, w, l);
}
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_KEYDOWN && w == 'A' && GetKeyState(VK_CONTROL) < 0) { SendMessageW(h, EM_SETSEL, 0, -1); return 0; }
    if (m == WM_CHAR && w == 1) return 0;
    if ((m == WM_KEYDOWN || m == WM_CHAR) && w == VK_ESCAPE) return 0;      // a multi-line box would close the whole window
    if (h == g_pcBox) {
        if (m == WM_GETDLGCODE && w == VK_RETURN) return DLGC_WANTALLKEYS | DefSubclassProc(h, m, w, l);
        if (m == WM_KEYDOWN && w == VK_RETURN) { StartExamine(); return 0; }
        if (m == WM_CHAR && w == VK_RETURN) return 0;
    }
    return DefSubclassProc(h, m, w, l);
}
static wstring CellText(bool finding, size_t row, int col, Tone& tone) {
    tone = Tone::Plain;
    if (finding) {
        if (row >= g_diag.findings.size()) return wstring();
        const Finding& f = g_diag.findings[row];
        if (col == 1) tone = f.tone;
        if (col == 2) tone = Tone::Muted;
        return col == 0 ? f.check : col == 1 ? f.result : f.meaning;
    }
    if (row >= g_facts.errors.size()) return wstring();
    const LogError& e = g_facts.errors[row];
    if (col < 2) { tone = Tone::Muted; return col == 0 ? e.when : e.log; }
    const wstring why = Explain(e.text);
    return (e.count > 1 ? L"(" + std::to_wstring(e.count) + L" times) " : L"") + (why.empty() ? L"" : L"[" + why + L"] ") + e.text;
}
static LRESULT ListDraw(NMLVCUSTOMDRAW* c, bool finding) {
    if (HighContrast()) return CDRF_DODEFAULT;
    if (c->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    HWND list = finding ? g_findings : g_errors;
    const bool sel = ListView_GetItemState(list, static_cast<int>(c->nmcd.dwItemSpec), LVIS_SELECTED) != 0;
    if (c->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
        if (sel) {
            c->nmcd.uItemState &= ~static_cast<UINT>(CDIS_SELECTED);
            HBRUSH b = CreateSolidBrush(T().selected);
            FillRect(c->nmcd.hdc, &c->nmcd.rc, b);
            DeleteObject(b);
        }
        return CDRF_NOTIFYSUBITEMDRAW;
    }
    if (c->nmcd.dwDrawStage != (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) return CDRF_DODEFAULT;
    Tone t;
    CellText(finding, c->nmcd.dwItemSpec, c->iSubItem, t);
    c->clrText = ToneColor(t);
    c->clrTextBk = sel ? T().selected : T().panel;
    SelectObject(c->nmcd.hdc, finding && c->iSubItem == 1 ? g_bold : g_font);
    return CDRF_NEWFONT;
}

static void AboutBox() {
    const wstring ps = FindPsExec(), v = FindLogViewer();
    Ask(wstring(kAppName) + L" " + kVersion + L"\n\nAuthor: " + kAuthor + L"\nBuilt: " + FromUtf8(__DATE__ " " __TIME__)
        + L"\n\nExamining is read-only. Every fix asks first and is recorded.\n\nHistory: " + HistoryFile() + L"\nSettings: " + SettingsFile()
        + L"\nPsExec: " + (ps.empty() ? L"not found" : ps) + L"\nLog viewer: " + (v.empty() ? L"Notepad" : v), MB_OK | MB_ICONINFORMATION);
}
static void CreateControls() {
    auto make = [](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, 0, 0, 10, 10, g_wnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_inst, nullptr);
    };
    g_pcBox    = make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | ES_UPPERCASE, idPc);
    g_examine  = make(L"BUTTON", L"Examine  (F5)", BS_OWNERDRAW, idExamine);
    g_stop     = make(L"BUTTON", L"Stop", BS_OWNERDRAW, idStop);
    const DWORD list = WS_BORDER | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | LVS_SINGLESEL;
    g_findings = make(WC_LISTVIEWW, L"Findings", list, idFindings);
    g_errors   = make(WC_LISTVIEWW, L"Log errors", list, idErrors);
    for (int i = 0; i < fxCount; ++i) g_fix[i] = make(L"BUTTON", kFix[i].name, BS_OWNERDRAW, idFix + i);
    g_done     = make(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, idDone);
    g_copy     = make(L"BUTTON", L"Copy report", BS_OWNERDRAW, idCopy);
    g_logs     = make(L"BUTTON", L"Open log folder", BS_OWNERDRAW, idLogs);
    g_theme    = make(L"BUTTON", L"Light", BS_OWNERDRAW, idTheme);
    g_settings = make(L"BUTTON", L"Settings", BS_OWNERDRAW, idSettings);
    g_about    = make(L"BUTTON", L"About", BS_OWNERDRAW, idAbout);
    g_exit     = make(L"BUTTON", L"Exit", BS_OWNERDRAW, idExit);
    SendMessageW(g_pcBox, EM_SETLIMITTEXT, 253, 0);
    const int wide[2][3] = { { 155, 215, 640 }, { 130, 175, 900 } };
    for (int k = 0; k < 2; ++k) {
        HWND l = k ? g_errors : g_findings;
        ListView_SetExtendedListViewStyle(l, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP | LVS_EX_INFOTIP);
        for (int i = 0; i < 3; ++i) {
            LVCOLUMNW c = {};
            c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            c.cx = S(wide[k][i]);
            c.pszText = const_cast<wchar_t*>(k ? kErrHead[i] : kFindHead[i]);
            c.iSubItem = i;
            ListView_InsertColumn(l, i, &c);
        }
        SetWindowSubclass(l, ListProc, 1, 0);
    }
    for (HWND e : { g_pcBox, g_done }) SetWindowSubclass(e, EditProc, 1, 0);
}
static void Command(int id) {
    if (id >= idFix && id < idFix + fxCount) { StartFix(static_cast<Fix>(id - idFix)); return; }
    switch (id) {
    case idExamine: StartExamine(); break;
    case idStop: StopWork(); break;
    case idCopy: if (g_have) SetStatus(CopyText(ReportText(g_facts, g_diag, g_doneText)) ? L"Copied the report." : L"The clipboard is busy. Try again."); break;
    case idLogs: if (g_have) Launch(L"explorer.exe", L"\"" + FromHere(g_facts.pc, g_facts.logDir) + L"\""); break;
    case idTheme: g_set.dark = !g_set.dark; ApplyTheme(); SaveSettings(); break;
    case idSettings: SaveSettings(); Launch(L"notepad.exe", L"\"" + SettingsFile() + L"\""); break;
    case idAbout: AboutBox(); break;
    case idExit: PostMessageW(g_wnd, WM_CLOSE, 0, 0); break;
    default: break;
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        g_wnd = h;
        g_dpi = static_cast<int>(GetDpiForWindow(h));
        CreateControls();
        MakeFonts();
        ApplyTheme();
        ShowFacts();
        return 0;
    case WM_SIZE:
        if (w != SIZE_MINIMIZED) Layout();
        return 0;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = { S(920), S(700) };
        return 0;
    case WM_DPICHANGED: {
        const int old = g_dpi;
        g_dpi = HIWORD(w);
        MakeFonts();
        for (HWND v : { g_findings, g_errors }) for (int i = 0; i < 3; ++i) ListView_SetColumnWidth(v, i, MulDiv(ListView_GetColumnWidth(v, i), g_dpi, old));
        const RECT* r = reinterpret_cast<RECT*>(l);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Layout();
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) g_lastFocus = GetFocus();
        else { ReloadIfEdited(); SetFocus(g_lastFocus ? g_lastFocus : g_pcBox); }
        return 0;
    case WM_SETFOCUS:
        SetFocus(g_lastFocus ? g_lastFocus : g_pcBox);
        return 0;
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(h, &r);
        FillRect(reinterpret_cast<HDC>(w), &r, g_bgBrush);
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        RECT foot = { 0, rc.bottom - S(30), rc.right, rc.bottom };
        FillRect(dc, &foot, g_bgBrush);
        FillRect(dc, &g_headAt, g_bgBrush);
        FillRect(dc, &g_fixAt, g_bgBrush);
        SetBkMode(dc, TRANSPARENT);
        const UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX;
        HGDIOBJ old = SelectObject(dc, g_big);
        if (g_have) {
            wstring t = g_facts.pc + L"   " + g_diag.headline;
            SetTextColor(dc, ToneColor(g_diag.tone));
            DrawTextW(dc, t.c_str(), -1, &g_headAt, fmt);
        }
        SelectObject(dc, g_font);
        SetTextColor(dc, T().muted);
        RECT r = { S(12), foot.top, rc.right - S(12), foot.bottom };
        DrawTextW(dc, g_status.c_str(), -1, &r, fmt);
        SetTextColor(dc, T().text);
        r = { S(12), S(12), S(36), S(12) + S(30) };
        DrawTextW(dc, L"PC", -1, &r, fmt);
        DrawTextW(dc, L"Findings", -1, &g_findAt, fmt);
        const wstring e = L"Errors in the client's logs, last " + std::to_wstring(g_set.logDays) + (g_set.logDays == 1 ? L" day" : L" days") + (g_have && !g_facts.logProblem.empty() ? L" (can't read them: " + g_facts.logProblem + L")" : g_have && !g_facts.errors.empty() ? L"  (double-click to open; some are normal)" : L"");
        DrawTextW(dc, e.c_str(), -1, &g_errAt, fmt);
        DrawTextW(dc, g_have && !SameAsTyped() && !g_busy ? L"Fixes  (examine this PC first)" : L"Fixes, gentlest first", -1, &g_fixAt, fmt);
        DrawTextW(dc, L"What was done", -1, &g_doneAt, fmt);
        SelectObject(dc, old);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        SetTextColor(reinterpret_cast<HDC>(w), T().text);
        SetBkColor(reinterpret_cast<HDC>(w), T().panel);
        return reinterpret_cast<LRESULT>(g_panelBrush);
    case WM_CTLCOLORBTN:
        return reinterpret_cast<LRESULT>(g_bgBrush);
    case WM_DRAWITEM:
        DrawButton(reinterpret_cast<DRAWITEMSTRUCT*>(l));
        return TRUE;
    case WM_NOTIFY: {
        NMHDR* n = reinterpret_cast<NMHDR*>(l);
        if (n->idFrom != idFindings && n->idFrom != idErrors) break;
        const bool finding = n->idFrom == idFindings;
        if (n->code == LVN_GETDISPINFOW) {
            LVITEMW& it = reinterpret_cast<NMLVDISPINFOW*>(l)->item;
            Tone t;
            if ((it.mask & LVIF_TEXT) && it.iItem >= 0) lstrcpynW(it.pszText, CellText(finding, static_cast<size_t>(it.iItem), it.iSubItem, t).c_str(), it.cchTextMax);
            return 0;
        }
        if (n->code == NM_CUSTOMDRAW) return ListDraw(reinterpret_cast<NMLVCUSTOMDRAW*>(l), finding);
        if (n->code == LVN_ITEMCHANGED && !g_busy) {        // long text in full, at the bottom
            const NMLISTVIEW* v = reinterpret_cast<NMLISTVIEW*>(l);
            Tone t;
            if (v->iItem >= 0 && (v->uNewState & LVIS_SELECTED)) { const wstring s = CellText(finding, static_cast<size_t>(v->iItem), 2, t); if (!s.empty()) SetStatus(s); }
            return 0;
        }
        if (n->code == NM_DBLCLK && !finding) { OpenSelectedLog(); return 0; }
        break;
    }
    case WM_COMMAND:
        if (LOWORD(w) == idPc && HIWORD(w) == EN_CHANGE) { if (g_exit) UpdateButtons(); return 0; }
        if (HIWORD(w) <= 1) Command(LOWORD(w));
        return 0;
    case WM_APP_MESSAGE:
        OnMessage(reinterpret_cast<Message*>(l));
        return 0;
    case WM_CLOSE: {
        if (g_busy && g_fixing && Ask(L"A fix is still running on " + g_facts.pc + L". If you exit now, you won't see how it ends, and a service restart could be left half done.\n\nExit anyway?", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return 0;
        ReloadIfEdited();
        WINDOWPLACEMENT p = {};
        p.length = sizeof p;
        if (GetWindowPlacement(h, &p)) {
            g_set.maximized = p.showCmd == SW_SHOWMAXIMIZED || (p.showCmd == SW_SHOWMINIMIZED && (p.flags & WPF_RESTORETOMAXIMIZED));
            g_set.width = MulDiv(p.rcNormalPosition.right - p.rcNormalPosition.left, 96, g_dpi);
            g_set.height = MulDiv(p.rcNormalPosition.bottom - p.rcNormalPosition.top, 96, g_dpi);
        }
        SaveSettings();
        if (g_busy && g_fixing) Record(g_facts.pc, g_curFix, L"the program was closed before this finished");
        DestroyWindow(h);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------------------
// Start-up
// ---------------------------------------------------------------------------

static HWND OpenWindow(HINSTANCE inst, int show) {
    g_inst = inst;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return nullptr;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);
    HDC dc = GetDC(nullptr);
    g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    WNDCLASSEXW c = {};
    c.cbSize = sizeof c;
    c.lpfnWndProc = WndProc;
    c.hInstance = inst;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    c.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    c.lpszClassName = L"MECMClientDoctorWindow";
    RegisterClassExW(&c);
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int w = std::min(S(g_set.width), static_cast<int>(wa.right - wa.left)), h = std::min(S(g_set.height), static_cast<int>(wa.bottom - wa.top));
    HWND wnd = CreateWindowExW(0, c.lpszClassName, kAppName, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, w, h, nullptr, nullptr, inst, nullptr);
    if (wnd) { ShowWindow(wnd, g_set.maximized ? SW_SHOWMAXIMIZED : show); UpdateWindow(wnd); }
    return wnd;
}

#ifndef MCD_NO_MAIN
int WINAPI wWinMain(_In_ HINSTANCE inst, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int show) {
    LoadSettings();
    HWND wnd = OpenWindow(inst, show);
    if (!wnd) return 2;
    if (g_setBroken) SetStatus(L"MECMClientDoctor.json has a typo, so default settings are in use. In paths, use \\\\ for each \\.");
    int n = 0;
    LPWSTR* a = CommandLineToArgvW(GetCommandLineW(), &n);
    if (a && n > 1) { SetWindowTextW(g_pcBox, a[1]); StartExamine(); }
    if (a) LocalFree(a);
    ACCEL keys[] = { { FVIRTKEY, VK_F5, idExamine } };
    HACCEL acc = CreateAcceleratorTableW(keys, 1);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (TranslateAcceleratorW(wnd, acc, &msg) || IsDialogMessageW(wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    TerminateProcess(GetCurrentProcess(), 0);       // settings are saved; a slow PC may still hold a worker
    return 0;
}
#endif
