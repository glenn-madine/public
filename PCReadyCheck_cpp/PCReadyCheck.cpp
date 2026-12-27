// PCReadyCheck.cpp - Is this PC ready for a manual software install?
//
// Checks one or many PCs for: DNS, reachability, logged-on user, free disk
// space, pending restart, uptime, installed software and MECM client health.
//
// It is READ-ONLY. It never starts services or changes anything on a target.
//
// How it reads a PC:
//   1. WMI (DCOM: port 135 plus dynamic RPC ports) - everything.
//   2. If WMI fails: port 445 (admin share, service control, Remote Registry),
//      the same port used by Robocopy to \\PC\C$ and by PsExec. Less detail.
// It always uses the account the program is running under.
//
//   PCReadyCheck.exe [PC1 PC2 ...] [/software "title"]
//   PCReadyCheck.exe [PC1 PC2 ...] [/list pcs.txt] [/software "title"] /report out.txt|out.csv
//
// Build: open PCReadyCheck.vcxproj, or run build.bat from an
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
#include <commdlg.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <ole2.h>
#include <oleauto.h>
#include <wbemidl.h>
#include <lm.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cwctype>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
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
#pragma comment(lib, "netapi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")
#endif

using std::wstring;
using std::vector;

static const wchar_t kAppName[] = L"PC Ready Check";
static const wchar_t kVersion[] = L"1.0.2";
static const wchar_t kAuthor[]  = L"Glenn Madine";

// ---------------------------------------------------------------------------
// Small helpers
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
static bool ReadFileText(const wstring& path, wstring& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::string data;
    char buf[8192];
    DWORD got = 0;
    BOOL ok = TRUE;
    while ((ok = ReadFile(f, buf, sizeof buf, &got, nullptr)) != FALSE && got > 0 && data.size() < 4u * 1024 * 1024) data.append(buf, got);
    CloseHandle(f);
    if (!ok) return false;
    if (data.size() >= 2 && data[0] == '\xFF' && data[1] == '\xFE') {          // UTF-16 LE
        out.clear();
        for (size_t i = 2; i + 1 < data.size(); i += 2)
            out += static_cast<wchar_t>(static_cast<unsigned char>(data[i]) | (static_cast<unsigned char>(data[i + 1]) << 8));
        return true;
    }
    if (data.compare(0, 3, "\xEF\xBB\xBF") == 0) data.erase(0, 3);
    out = FromUtf8(data);
    return true;
}
static bool WriteFileText(const wstring& path, const wstring& text, bool bom) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::string data = (bom ? "\xEF\xBB\xBF" : "") + ToUtf8(text);
    DWORD put = 0;
    BOOL ok = WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &put, nullptr);
    CloseHandle(f);
    return ok && put == data.size();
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
static vector<wstring> ParsePcNames(const wstring& text, vector<wstring>* rejected = nullptr) {
    vector<wstring> out;
    wstring cur;
    auto flush = [&] {
        while (!cur.empty() && cur[0] == L'\\') cur.erase(0, 1);
        while (!cur.empty() && cur.back() == L'.') cur.pop_back();
        if (cur.empty()) return;
        if (ValidPcName(cur)) {
            wstring n = Upper(cur);
            if (std::find(out.begin(), out.end(), n) == out.end()) out.push_back(n);
        } else if (rejected) rejected->push_back(cur);
        cur.clear();
    };
    for (wchar_t c : text) {
        if (iswspace(c) || c == L',' || c == L';' || c == 0xFEFF || c == 0xA0 || c == L'"') flush();
        else cur += c;
    }
    flush();
    return out;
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

// ---------------------------------------------------------------------------
// Settings: %USERPROFILE%\PCReadyCheck\PCReadyCheck.json
// ---------------------------------------------------------------------------

struct Settings {
    bool dark = true;
    int width = 1360, height = 780;
    bool maximized = false;
    bool watchOffline = false;
    int watchMinutes = 5;
    int minFreeGB = 20;
    int maxUptimeDays = 30;
    int parallelChecks = 16;
    wstring remoteControlViewer;            // blank = find CmRcViewer.exe automatically
};
static Settings g_set;
static FILETIME g_setTime = {};
static bool g_setBroken = false;            // file has a typo: leave it alone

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
    if (n == 0 || n >= MAX_PATH) return wstring();
    wstring dir = wstring(b) + L"\\PCReadyCheck";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}
static wstring SettingsFile() {
    wstring d = SettingsFolder();
    return d.empty() ? d : d + L"\\PCReadyCheck.json";
}
static FILETIME FileTimeOf(const wstring& f) {
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    if (!GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &a)) return FILETIME{};
    return a.ftLastWriteTime;
}
static bool SettingsFileChanged() {
    FILETIME t = FileTimeOf(SettingsFile());
    return CompareFileTime(&t, &g_setTime) != 0;
}
static bool ApplySettings(const wstring& json, Settings& s) {
    std::map<wstring, wstring> m;
    if (!ParseFlatJson(json, m)) return false;
    auto num = [&](const wchar_t* k, int& v, int lo, int hi) {
        auto it = m.find(k);
        if (it != m.end() && !it->second.empty() && iswdigit(it->second[0])) v = std::min(hi, std::max(lo, _wtoi(it->second.c_str())));
    };
    auto flag = [&](const wchar_t* k, bool& v) { auto it = m.find(k); if (it != m.end()) v = it->second == L"true"; };
    if (m.count(L"theme")) s.dark = Lower(m[L"theme"]) != L"light";
    num(L"width", s.width, 700, 10000);
    num(L"height", s.height, 440, 10000);
    flag(L"maximized", s.maximized);
    flag(L"watchOffline", s.watchOffline);
    num(L"watchMinutes", s.watchMinutes, 1, 1440);
    num(L"minFreeGB", s.minFreeGB, 0, 100000);
    num(L"maxUptimeDays", s.maxUptimeDays, 1, 10000);
    num(L"parallelChecks", s.parallelChecks, 1, 64);
    if (m.count(L"remoteControlViewer")) s.remoteControlViewer = m[L"remoteControlViewer"];
    return true;
}
static void SaveSettings() {
    wstring file = SettingsFile();
    if (file.empty() || g_setBroken) return;
    auto b = [](bool v) { return wstring(v ? L"true" : L"false"); };
    wstring j = wstring(L"{\r\n")
        + L"  \"theme\": \"" + (g_set.dark ? L"dark" : L"light") + L"\",\r\n"
        + L"  \"width\": " + std::to_wstring(g_set.width) + L",\r\n"
        + L"  \"height\": " + std::to_wstring(g_set.height) + L",\r\n"
        + L"  \"maximized\": " + b(g_set.maximized) + L",\r\n"
        + L"  \"watchOffline\": " + b(g_set.watchOffline) + L",\r\n"
        + L"  \"watchMinutes\": " + std::to_wstring(g_set.watchMinutes) + L",\r\n"
        + L"  \"minFreeGB\": " + std::to_wstring(g_set.minFreeGB) + L",\r\n"
        + L"  \"maxUptimeDays\": " + std::to_wstring(g_set.maxUptimeDays) + L",\r\n"
        + L"  \"parallelChecks\": " + std::to_wstring(g_set.parallelChecks) + L",\r\n"
        + L"  \"remoteControlViewer\": \"" + JsonEscape(g_set.remoteControlViewer) + L"\"\r\n}\r\n";
    wstring tmp = file + L".tmp";
    if (WriteFileText(tmp, j, false)) MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_setTime = FileTimeOf(file);
}
static void LoadSettings() {
    wstring file = SettingsFile(), j;
    if (file.empty()) return;
    if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) { SaveSettings(); return; }   // first run
    g_setTime = FileTimeOf(file);
    g_setBroken = !(ReadFileText(file, j) && ApplySettings(j, g_set));
}

// ---------------------------------------------------------------------------
// What we learn about a PC, and what we conclude from it
// ---------------------------------------------------------------------------

struct Software { wstring name, version, publisher; };

enum class Tri { Unknown, No, Yes, Maybe };
enum class Svc { Unknown, Missing, Stopped, Running };

struct Facts {
    wstring pc;                             // as asked for
    bool resolved = false;
    wstring dnsError;
    vector<wstring> ips;
    wstring ip;                             // the address that answered
    wstring reverseName;
    int pingMs = -1;
    bool port135 = false, port445 = false, online = false;
    wstring route;                          // "WMI", "Port 445" or blank
    wstring wmiError, smbError;
    wstring actualName;                     // the name the PC gives for itself
    wstring windows, model, serial;
    bool userKnown = false, userLocked = false, userApprox = false;
    wstring user;
    bool diskKnown = false;
    unsigned long long freeBytes = 0, totalBytes = 0;
    bool uptimeKnown = false;
    long long uptimeSec = 0;
    Tri reboot = Tri::Unknown;
    wstring rebootWhy;
    bool installerBusy = false;
    wstring search;                         // software we looked for
    bool softwareKnown = false;
    vector<Software> exact, related;
    Svc ccmExec = Svc::Unknown, remoteCtl = Svc::Unknown;
    bool ccmWmiBroken = false;
    wstring ccmVersion, siteCode;
    SYSTEMTIME when = {};
};

enum class Verdict { None, Checking, Stopped, Ready, Check, NotReady, NoAccess, Offline, NoDns };
enum class Tone { Plain, Good, Warn, Bad, Muted };
struct Cell { wstring text; Tone tone = Tone::Plain; };

enum Col { cPc, cStatus, cWhy, cUser, cFree, cRestart, cUptime, cSoftware, cMecm, cWindows, cIp, cCount };
struct Outcome {
    Verdict verdict = Verdict::None;
    Cell cell[cCount];
};

static const wchar_t* VerdictText(Verdict v) {
    switch (v) {
    case Verdict::Checking: return L"Checking...";
    case Verdict::Stopped:  return L"Stopped";
    case Verdict::Ready:    return L"READY";
    case Verdict::Check:    return L"CHECK";
    case Verdict::NotReady: return L"NOT READY";
    case Verdict::NoAccess: return L"NO ACCESS";
    case Verdict::Offline:  return L"OFFLINE";
    case Verdict::NoDns:    return L"NOT IN DNS";
    default:                return L"";
    }
}
static Tone VerdictTone(Verdict v) {
    switch (v) {
    case Verdict::Ready: return Tone::Good;
    case Verdict::Check: return Tone::Warn;
    case Verdict::NotReady: case Verdict::NoAccess: return Tone::Bad;
    default: return Tone::Muted;
    }
}
static wstring GbText(unsigned long long bytes) {
    wchar_t b[32];
    double gb = static_cast<double>(bytes) / 1073741824.0;
    swprintf(b, 32, gb < 10 ? L"%.1f GB" : L"%.0f GB", gb);
    return b;
}
static wstring UptimeText(long long sec) {
    long long d = sec / 86400, h = sec / 3600 % 24, m = sec / 60 % 60;
    if (d) return std::to_wstring(d) + L"d " + std::to_wstring(h) + L"h";
    return std::to_wstring(h) + L"h " + std::to_wstring(m) + L"m";
}
static wstring SoftwareLabel(const Software& s) {
    if (s.version.empty() || s.name.find(s.version) != wstring::npos) return s.name;
    return s.name + L" (" + s.version + L")";
}

// Pure logic: turns facts into a verdict. No network calls here.
static Outcome Judge(const Facts& f, const Settings& set) {
    Outcome o;
    vector<wstring> bad, warn, unknown;
    auto put = [&](int c, const wstring& t, Tone tone) { o.cell[c].text = t; o.cell[c].tone = tone; };
    auto finish = [&](Verdict v, const wstring& why) {
        o.verdict = v;
        put(cStatus, VerdictText(v), VerdictTone(v));
        put(cWhy, why, Tone::Plain);
        return o;
    };
    put(cPc, f.pc, Tone::Plain);
    put(cIp, !f.ip.empty() ? f.ip : f.ips.empty() ? L"" : f.ips[0], Tone::Plain);

    if (!f.resolved) return finish(Verdict::NoDns, f.dnsError == L"no record found" ? wstring(L"No DNS record. Check the spelling.") : L"DNS lookup failed: " + f.dnsError);
    if (!f.online) {
        wstring why = L"No reply to ping or on ports 445 and 135";
        if (!f.reverseName.empty() && !NoNameCheck(f.pc) && !SamePc(f.reverseName, f.pc)) why += L". DNS may be stale: that address now belongs to " + ShortName(f.reverseName);
        return finish(Verdict::Offline, why);
    }
    if (!f.actualName.empty() && !NoNameCheck(f.pc) && !SamePc(f.actualName, f.pc)) {
        put(cIp, f.ip, Tone::Bad);
        return finish(Verdict::NotReady, L"Wrong PC: " + f.ip + L" is really " + Upper(f.actualName) + L" (stale DNS)");
    }
    if (f.route.empty()) {
        wstring why = !f.port135 && !f.port445 ? wstring(L"Ports 135 and 445 are both closed.") : !f.smbError.empty() ? f.smbError : f.wmiError;
        if (f.port135 && !f.port445) why += L" Port 445 is closed too.";
        return finish(Verdict::NoAccess, L"Online, but can't be read. " + why);
    }

    // Logged-on user (information only)
    if (!f.userKnown) put(cUser, L"?", Tone::Muted);
    else if (f.user.empty()) put(cUser, L"Nobody", Tone::Muted);
    else put(cUser, f.user + (f.userLocked ? L" (locked)" : f.userApprox ? L" (recent)" : L""), Tone::Plain);

    // Free space on C:
    if (!f.diskKnown) { put(cFree, L"?", Tone::Muted); unknown.push_back(L"free space"); }
    else if (f.freeBytes < static_cast<unsigned long long>(set.minFreeGB) * 1073741824ull) {
        put(cFree, GbText(f.freeBytes), Tone::Bad);
        bad.push_back(L"Only " + GbText(f.freeBytes) + L" free");
    } else put(cFree, GbText(f.freeBytes), Tone::Good);

    // Pending restart
    if (f.reboot == Tri::Unknown) { put(cRestart, L"?", Tone::Muted); unknown.push_back(L"pending restart"); }
    else if (f.reboot == Tri::No) put(cRestart, L"No", Tone::Good);
    else if (f.reboot == Tri::Yes) { put(cRestart, L"Pending", Tone::Warn); warn.push_back(L"Restart pending"); }
    else { put(cRestart, L"Maybe", Tone::Warn); warn.push_back(L"Restart may be pending"); }

    // Uptime
    if (!f.uptimeKnown) put(cUptime, L"?", Tone::Muted);
    else {
        bool lots = f.uptimeSec > static_cast<long long>(set.maxUptimeDays) * 86400;
        put(cUptime, UptimeText(f.uptimeSec), lots ? Tone::Warn : Tone::Plain);
        if (lots) warn.push_back(L"Up " + std::to_wstring(f.uptimeSec / 86400) + L" days");
    }
    if (f.installerBusy) warn.push_back(L"Another MSI install is running or unfinished");

    // Software
    if (f.search.empty()) put(cSoftware, L"-", Tone::Muted);
    else if (!f.softwareKnown && f.exact.empty()) { put(cSoftware, L"?", Tone::Muted); unknown.push_back(L"installed software"); }
    else {
        const bool ex = !f.exact.empty();
        const vector<Software>& v = ex ? f.exact : f.related;
        if (v.empty()) put(cSoftware, L"Not installed", Tone::Good);
        else {
            wstring more = v.size() > 1 ? L" +" + std::to_wstring(v.size() - 1) + L" more" : L"";
            put(cSoftware, SoftwareLabel(v[0]) + more, Tone::Warn);
            warn.push_back(ex ? L"Already installed" : L"Another version is installed");
        }
    }

    // MECM client
    {
        wstring v = f.ccmVersion;
        if (f.ccmExec == Svc::Unknown) { put(cMecm, v.empty() ? L"?" : v + L", service ?", Tone::Muted); unknown.push_back(L"MECM client"); }
        else if (f.ccmExec == Svc::Missing) { put(cMecm, L"Not installed", Tone::Bad); warn.push_back(L"No MECM client"); }
        else if (f.ccmExec == Svc::Stopped) { put(cMecm, L"Service stopped", Tone::Bad); warn.push_back(L"MECM client is stopped"); }
        else if (f.ccmWmiBroken) { put(cMecm, L"WMI damaged", Tone::Bad); warn.push_back(L"MECM client WMI is damaged"); }
        else if (f.remoteCtl == Svc::Stopped || f.remoteCtl == Svc::Missing) { put(cMecm, L"Remote Control off", Tone::Warn); warn.push_back(L"MECM Remote Control service is not running"); }
        else put(cMecm, v.empty() ? L"Running" : v, Tone::Good);
    }
    put(cWindows, f.windows.empty() ? L"?" : f.windows, f.windows.empty() ? Tone::Muted : Tone::Plain);

    auto join = [](const vector<wstring>& v, const wchar_t* sep) {
        wstring r;
        for (const wstring& s : v) r += (r.empty() ? L"" : sep) + s;
        return r;
    };
    vector<wstring> all = bad;
    all.insert(all.end(), warn.begin(), warn.end());
    if (!unknown.empty()) all.push_back(L"Couldn't read " + join(unknown, L", "));
    if (!bad.empty()) return finish(Verdict::NotReady, join(all, L"; "));
    if (!all.empty()) return finish(Verdict::Check, join(all, L"; "));
    return finish(Verdict::Ready, L"Nothing in the way");
}

static wstring SvcText(Svc s) {
    return s == Svc::Running ? L"running" : s == Svc::Stopped ? L"not running" : s == Svc::Missing ? L"not installed" : L"unknown";
}
// Plain-text report for one PC: used by the details pane, Copy and /report.
static wstring DetailsText(const Facts& f, const Outcome& o) {
    wstring r = f.pc + L": " + VerdictText(o.verdict) + L"\r\n";
    auto line = [&](const wchar_t* label, const wstring& v) {
        if (v.empty()) return;
        wstring l = wstring(L"  ") + label + L":";
        l.resize(std::max<size_t>(l.size() + 1, 20), L' ');
        r += l + v + L"\r\n";
    };
    line(L"Summary", o.cell[cWhy].text);
    if (f.when.wYear) line(L"Checked", TimeText(f.when));
    wstring ips;
    for (const wstring& s : f.ips) ips += (ips.empty() ? L"" : L", ") + s;
    line(L"DNS", f.resolved ? ips : f.dnsError);
    if (!f.reverseName.empty() && !NoNameCheck(f.pc) && !SamePc(f.reverseName, f.pc)) line(L"Reverse DNS", f.reverseName + L"  <- doesn't match");
    if (f.resolved) {
        wstring n = f.pingMs >= 0 ? L"ping " + (f.pingMs == 0 ? wstring(L"<1") : std::to_wstring(f.pingMs)) + L" ms" : wstring(L"no ping reply");
        n += wstring(L", port 445 ") + (f.port445 ? L"open" : L"closed") + L", port 135 " + (f.port135 ? L"open" : L"closed");
        line(L"Network", n);
    }
    if (!f.online) return r;
    line(L"Read using", f.route);
    line(L"WMI problem", f.wmiError);
    line(L"Port 445 problem", f.smbError);
    line(L"PC's own name", f.actualName);
    if (f.route.empty() || o.cell[cFree].text.empty()) return r;
    line(L"Windows", f.windows);
    line(L"Model", f.model);
    line(L"Serial", f.serial);
    line(L"Logged-on user", o.cell[cUser].text);
    if (f.diskKnown) line(L"Free space, C", GbText(f.freeBytes) + L" of " + GbText(f.totalBytes));
    line(L"Restart pending", o.cell[cRestart].text + (f.rebootWhy.empty() ? L"" : L" - " + f.rebootWhy));
    line(L"Uptime", o.cell[cUptime].text);
    if (f.installerBusy) line(L"Installer", L"another MSI install is running or unfinished");
    if (!f.search.empty()) {
        if (!f.softwareKnown) line(L"Software", L"couldn't read the whole list of installed software");
        else if (f.exact.empty() && f.related.empty()) line(L"Software", L"nothing matching \"" + f.search + L"\"");
        for (const Software& s : f.exact)   line(L"Installed", SoftwareLabel(s) + (s.publisher.empty() ? L"" : L" - " + s.publisher));
        for (const Software& s : f.related) line(L"Other version", SoftwareLabel(s) + (s.publisher.empty() ? L"" : L" - " + s.publisher));
    }
    wstring m = L"service " + SvcText(f.ccmExec);
    if (!f.ccmVersion.empty()) m = f.ccmVersion + L", " + m;
    if (!f.siteCode.empty()) m += L", site " + f.siteCode;
    if (f.ccmWmiBroken) m += L", root\\ccm is missing from WMI";
    line(L"MECM client", m);
    line(L"Remote Control", L"service " + SvcText(f.remoteCtl));
    return r;
}
static wstring CsvText(const vector<std::pair<Facts, Outcome>>& rows) {
    static const wchar_t* head[cCount] = { L"PC", L"Status", L"Why", L"Logged-on user", L"Free on C:", L"Restart", L"Uptime", L"Software", L"MECM client", L"Windows", L"IP address" };
    auto q = [](wstring s) {
        for (size_t i = 0; (i = s.find(L'"', i)) != wstring::npos; i += 2) s.insert(i, 1, L'"');
        return L"\"" + s + L"\"";
    };
    wstring r;
    for (int c = 0; c < cCount; ++c) r += q(head[c]) + L",";
    r += L"\"Checked\"\r\n";
    for (const auto& p : rows) {
        for (int c = 0; c < cCount; ++c) r += q(p.second.cell[c].text) + L",";
        r += q(p.first.when.wYear ? TimeText(p.first.when) : L"") + L"\r\n";
    }
    return r;
}

// Software matching. "AutoCAD 2017" matches a title containing both words.
// A title with "AutoCAD" but another number is reported as another version.
// Numbers must match from their start: "8" finds 8.6 but not 7.8 or 2018.
static bool HasWord(const wstring& text, const wstring& word, bool number) {
    auto digit = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
    for (size_t at = text.find(word); at != wstring::npos; at = text.find(word, at + 1)) {
        if (!number) return true;
        const size_t end = at + word.size();
        const bool startOk = at == 0 || !(digit(text[at - 1]) || (text[at - 1] == L'.' && at > 1 && digit(text[at - 2])));
        if (startOk && (end >= text.size() || !digit(text[end]))) return true;
    }
    return false;
}
static void MatchSoftware(const vector<Software>& all, const wstring& search, vector<Software>& exact, vector<Software>& related) {
    vector<wstring> names, numbers;
    wstring cur;
    for (wchar_t c : Lower(search) + L" ") {
        if (!iswspace(c)) { cur += c; continue; }
        if (cur.empty()) continue;
        size_t at = cur.size() > 1 && cur[0] == L'v' ? 1 : 0;       // v2.1 means 2.1
        if (cur.find_first_not_of(L"0123456789.", at) != wstring::npos) names.push_back(cur);
        else numbers.push_back(cur.substr(at));
        cur.clear();
    }
    if (names.empty() && numbers.empty()) return;
    auto has = [](const Software& s, const vector<wstring>& w, bool number) {
        wstring t = Lower(s.name + L" " + s.version);
        for (const wstring& x : w) if (!HasWord(t, x, number)) return false;
        return true;
    };
    for (const Software& s : all) {
        if (!has(s, names, false)) continue;
        if (has(s, numbers, true)) exact.push_back(s);
        else if (!names.empty()) related.push_back(s);
    }
    auto tidy = [](vector<Software>& v) {
        std::sort(v.begin(), v.end(), [](const Software& a, const Software& b) {
            if (a.name.size() != b.name.size()) return a.name.size() < b.name.size();   // main product first, add-ons after
            return a.name != b.name ? a.name < b.name : a.version < b.version;
        });
        v.erase(std::unique(v.begin(), v.end(), [](const Software& a, const Software& b) { return a.name == b.name && a.version == b.version; }), v.end());
    };
    tidy(exact);
    tidy(related);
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
// Registry on another PC, through WMI or through the Remote Registry service
// ---------------------------------------------------------------------------

enum Hive : DWORD { hMachine = 0x80000002u, hUsers = 0x80000003u };

// Every call returns a Win32 code: 0 = read, 2 = not there, kLost = the call never got through,
// anything else = couldn't tell.
static const DWORD kLost = 0xFFFFFFFFu;
class RegSource {
public:
    virtual ~RegSource() = default;
    virtual DWORD Keys(Hive h, const wstring& path, vector<wstring>& out) = 0;
    virtual DWORD Text(Hive h, const wstring& path, const wchar_t* value, wstring& out) = 0;
    virtual DWORD Number(Hive h, const wstring& path, const wchar_t* value, DWORD& out) = 0;
    virtual DWORD MultiCount(Hive h, const wstring& path, const wchar_t* value, size_t& count) = 0;
};

class WmiReg : public RegSource {
public:
    explicit WmiReg(Wmi& w) : w_(w) {}
    DWORD Keys(Hive h, const wstring& path, vector<wstring>& out) override {
        Com<IWbemClassObject> r;
        DWORD e = Run(L"EnumKey", h, path, nullptr, r);
        if (e == 0) Strings(r, L"sNames", &out);
        return e;
    }
    DWORD Text(Hive h, const wstring& path, const wchar_t* value, wstring& out) override {
        Com<IWbemClassObject> r;
        DWORD e = Run(L"GetStringValue", h, path, value, r);
        if (e != 0 && e != ERROR_FILE_NOT_FOUND && e != kLost) e = Run(L"GetExpandedStringValue", h, path, value, r);      // REG_EXPAND_SZ
        if (e == 0) { Variant v; if (SUCCEEDED(r->Get(L"sValue", 0, &v.v, nullptr, nullptr))) out = v.Text(); }
        return e;
    }
    DWORD Number(Hive h, const wstring& path, const wchar_t* value, DWORD& out) override {
        Com<IWbemClassObject> r;
        DWORD e = Run(L"GetDWORDValue", h, path, value, r);
        if (e == 0) { Variant v; if (SUCCEEDED(r->Get(L"uValue", 0, &v.v, nullptr, nullptr))) out = static_cast<DWORD>(v.v.lVal); }
        return e;
    }
    DWORD MultiCount(Hive h, const wstring& path, const wchar_t* value, size_t& count) override {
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

class RemoteReg : public RegSource {
public:
    ~RemoteReg() override { for (HKEY k : root_) if (k) RegCloseKey(k); }
    DWORD Connect(const wstring& pc) {
        LONG e = RegConnectRegistryW((L"\\\\" + pc).c_str(), HKEY_LOCAL_MACHINE, &root_[0]);
        if (e == 0) RegConnectRegistryW((L"\\\\" + pc).c_str(), HKEY_USERS, &root_[1]);
        return static_cast<DWORD>(e);
    }
    DWORD Keys(Hive h, const wstring& path, vector<wstring>& out) override {
        HKEY k = nullptr;
        DWORD e = Open(h, path, k);
        if (e) return e;
        for (DWORD i = 0;; ++i) {
            wchar_t n[256];
            DWORD c = 256;
            LONG r = RegEnumKeyExW(k, i, n, &c, nullptr, nullptr, nullptr, nullptr);
            if (r == ERROR_NO_MORE_ITEMS) break;
            if (r) { e = static_cast<DWORD>(r); break; }
            out.push_back(n);
        }
        RegCloseKey(k);
        return e;
    }
    DWORD Text(Hive h, const wstring& path, const wchar_t* value, wstring& out) override {
        vector<wchar_t> b;
        DWORD type = 0, e = Raw(h, path, value, type, b);
        if (e == 0 && (type == REG_SZ || type == REG_EXPAND_SZ)) out = b.data();
        return e;
    }
    DWORD Number(Hive h, const wstring& path, const wchar_t* value, DWORD& out) override {
        vector<wchar_t> b;
        DWORD type = 0, e = Raw(h, path, value, type, b);
        if (e == 0 && type == REG_DWORD) memcpy(&out, b.data(), sizeof out);
        return e;
    }
    DWORD MultiCount(Hive h, const wstring& path, const wchar_t* value, size_t& count) override {
        vector<wchar_t> b;
        DWORD type = 0, e = Raw(h, path, value, type, b);
        bool word = false;
        count = 0;
        if (e == 0) for (wchar_t c : b) { if (c && !word) { ++count; word = true; } else if (!c) word = false; }
        return e;
    }
private:
    DWORD Open(Hive h, const wstring& path, HKEY& k) {
        HKEY r = root_[h == hUsers ? 1 : 0];
        if (!r) return ERROR_INVALID_HANDLE;
        return static_cast<DWORD>(RegOpenKeyExW(r, path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k));
    }
    DWORD Raw(Hive h, const wstring& path, const wchar_t* value, DWORD& type, vector<wchar_t>& b) {
        HKEY k = nullptr;
        DWORD e = Open(h, path, k);
        if (e) return e;
        DWORD cb = 0;
        e = static_cast<DWORD>(RegQueryValueExW(k, value, nullptr, &type, nullptr, &cb));
        if (e == 0) {
            b.assign(cb / sizeof(wchar_t) + 4, L'\0');
            e = static_cast<DWORD>(RegQueryValueExW(k, value, nullptr, &type, reinterpret_cast<LPBYTE>(b.data()), &cb));
        }
        RegCloseKey(k);
        return e;
    }
    HKEY root_[2] = { nullptr, nullptr };
};

// ---------------------------------------------------------------------------
// The individual checks
// ---------------------------------------------------------------------------

// The connection itself failed, as opposed to one key or value being unreadable.
static bool ConnectionLost(DWORD e) {
    switch (e) {
    case kLost: case ERROR_BAD_NETPATH: case ERROR_UNEXP_NET_ERR: case ERROR_NETNAME_DELETED: case ERROR_BROKEN_PIPE: case ERROR_SEM_TIMEOUT:
    case ERROR_NO_DATA: case ERROR_PIPE_NOT_CONNECTED: case RPC_S_SERVER_UNAVAILABLE: case RPC_S_SERVER_TOO_BUSY: case RPC_S_CALL_FAILED: case RPC_S_CALL_FAILED_DNE:
        return true;
    default: return false;
    }
}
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
    char data[] = "PCReadyCheck";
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

static void CheckRegistry(RegSource& reg, Facts& f, ULONGLONG deadline) {
    // Windows version
    const wstring cv = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    wstring build, release, edition, product, type;
    DWORD ubr = 0;
    if (reg.Text(hMachine, cv, L"CurrentBuildNumber", build) == 0) {
        bool haveUbr = reg.Number(hMachine, cv, L"UBR", ubr) == 0;
        reg.Text(hMachine, cv, L"DisplayVersion", release);
        if (release.empty()) reg.Text(hMachine, cv, L"ReleaseId", release);
        reg.Text(hMachine, cv, L"EditionID", edition);
        reg.Text(hMachine, cv, L"ProductName", product);
        reg.Text(hMachine, cv, L"InstallationType", type);
        f.windows = DescribeWindows(wcstoul(build.c_str(), nullptr, 10), haveUbr ? std::to_wstring(ubr) : L"", release, edition, product, Lower(type).find(L"server") != wstring::npos);
    }

    // Pending restart
    const wstring win = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion";
    vector<wstring> none;
    bool yes = false, maybe = false, unknown = false;
    auto why = [&](const wchar_t* t) { f.rebootWhy += (f.rebootWhy.empty() ? L"" : L", ") + wstring(t); };
    auto key = [&](const wstring& p, const wchar_t* reason) {
        DWORD e = reg.Keys(hMachine, p, none);
        if (e == 0) { yes = true; why(reason); }
        else if (!Missing(e)) unknown = true;
    };
    key(win + L"\\Component Based Servicing\\RebootPending", L"Windows servicing");
    key(win + L"\\WindowsUpdate\\Auto Update\\RebootRequired", L"Windows Update");
    wstring now, next;
    if (reg.Text(hMachine, L"SYSTEM\\CurrentControlSet\\Control\\ComputerName\\ActiveComputerName", L"ComputerName", now) == 0 &&
        reg.Text(hMachine, L"SYSTEM\\CurrentControlSet\\Control\\ComputerName\\ComputerName", L"ComputerName", next) == 0 &&
        Upper(now) != Upper(next)) { yes = true; why((L"computer rename to " + next).c_str()); }
    size_t renames = 0;
    DWORD e = reg.MultiCount(hMachine, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager", L"PendingFileRenameOperations", renames);
    if (e == 0 && renames) { maybe = true; why(L"files waiting to be replaced"); }
    else if (e != 0 && !Missing(e)) unknown = true;
    f.reboot = yes ? Tri::Yes : maybe ? Tri::Maybe : unknown ? Tri::Unknown : Tri::No;

    f.installerBusy = reg.Keys(hMachine, win + L"\\Installer\\InProgress", none) == 0;

    // MECM client
    const wstring sms = L"SOFTWARE\\Microsoft\\SMS\\Mobile Client";
    reg.Text(hMachine, sms, L"SmsClientVersion", f.ccmVersion);
    if (f.ccmVersion.empty()) reg.Text(hMachine, sms, L"ProductVersion", f.ccmVersion);
    reg.Text(hMachine, sms, L"AssignedSiteCode", f.siteCode);

    // Installed software: 64-bit, 32-bit, and per-user for profiles that are loaded
    if (f.search.empty()) return;
    vector<std::pair<Hive, wstring>> roots;
    roots.push_back({ hMachine, win + L"\\Uninstall" });
    roots.push_back({ hMachine, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall" });
    vector<wstring> sids;
    bool complete = !ConnectionLost(reg.Keys(hUsers, L"", sids));
    for (const wstring& s : sids)
        if ((s.compare(0, 9, L"S-1-5-21-") == 0 || s.compare(0, 9, L"S-1-12-1-") == 0) && s.find(L"_Classes") == wstring::npos)
            roots.push_back({ hUsers, s + L"\\" + win + L"\\Uninstall" });
    vector<Software> all;
    for (size_t i = 0; i < roots.size() && complete; ++i) {
        vector<wstring> keys;
        e = reg.Keys(roots[i].first, roots[i].second, keys);
        if (e != 0 && !(Missing(e) && i > 0)) { if (i < 2 || ConnectionLost(e)) complete = false; continue; }
        for (const wstring& k : keys) {
            if (GetTickCount64() > deadline) { complete = false; break; }
            const wstring p = roots[i].second + L"\\" + k;
            Software s;
            e = reg.Text(roots[i].first, p, L"DisplayName", s.name);
            if (ConnectionLost(e)) { complete = false; break; }
            if (s.name.empty()) continue;
            reg.Text(roots[i].first, p, L"DisplayVersion", s.version);
            all.push_back(s);
            // Publisher is only fetched for titles that match, to keep this quick.
            vector<Software> a, b;
            MatchSoftware({ s }, f.search, a, b);
            if (!a.empty() || !b.empty()) reg.Text(roots[i].first, p, L"Publisher", all.back().publisher);
        }
    }
    f.softwareKnown = complete;
    MatchSoftware(all, f.search, f.exact, f.related);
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

static HRESULT CheckByWmi(Facts& f, const std::function<void(const wchar_t*)>& step) {
    Wmi w;
    HRESULT hr = w.Connect(f.pc, L"root\\cimv2");
    if (FAILED(hr)) return hr;
    vector<WmiRow> rows;
    hr = w.Query(L"SELECT Name, UserName, Manufacturer, Model FROM Win32_ComputerSystem", { L"Name", L"UserName", L"Manufacturer", L"Model" }, rows);
    if (FAILED(hr)) return hr;
    if (rows.empty()) return static_cast<HRESULT>(0x80041013);
    f.route = L"WMI";
    f.actualName = rows[0][0];
    f.user = rows[0][1];
    const bool atConsole = !f.user.empty();
    f.model = Trim(rows[0][2] + L" " + rows[0][3]);
    if (!NoNameCheck(f.pc) && !SamePc(f.actualName, f.pc)) return S_OK;        // wrong PC: nothing else is relevant

    step(L"Reading system...");
    rows.clear();
    if (SUCCEEDED(w.Query(L"SELECT SerialNumber FROM Win32_BIOS", { L"SerialNumber" }, rows)) && !rows.empty()) f.serial = Trim(rows[0][0]);

    rows.clear();
    if (SUCCEEDED(w.Query(L"SELECT LastBootUpTime, LocalDateTime FROM Win32_OperatingSystem", { L"LastBootUpTime", L"LocalDateTime" }, rows)) && !rows.empty()) {
        long long a = WmiSeconds(rows[0][0]), b = WmiSeconds(rows[0][1]);
        if (a && b >= a) { f.uptimeKnown = true; f.uptimeSec = b - a; }
    }
    rows.clear();
    if (SUCCEEDED(w.Query(L"SELECT FreeSpace, Size FROM Win32_LogicalDisk WHERE DeviceID='C:'", { L"FreeSpace", L"Size" }, rows)) && !rows.empty() && !rows[0][0].empty()) {
        f.diskKnown = true;
        f.freeBytes = _wcstoui64(rows[0][0].c_str(), nullptr, 10);
        f.totalBytes = _wcstoui64(rows[0][1].c_str(), nullptr, 10);
    }
    // Win32_ComputerSystem only knows the console user. Explorer's owner also covers RDP sessions.
    rows.clear();
    if (SUCCEEDED(w.Query(L"SELECT Handle, Name FROM Win32_Process WHERE Name='explorer.exe' OR Name='LogonUI.exe'", { L"Handle", L"Name" }, rows))) {
        f.userKnown = true;
        bool logonUi = false;
        for (const WmiRow& r : rows) {
            if (Lower(r[1]) == L"logonui.exe") { logonUi = true; continue; }
            if (!f.user.empty()) continue;
            Com<IWbemClassObject> out;
            if (FAILED(w.Call(L"Win32_Process", L"Win32_Process.Handle=\"" + r[0] + L"\"", L"GetOwner", nullptr, out)) || !out) continue;
            Variant d, u;
            out->Get(L"Domain", 0, &d.v, nullptr, nullptr);
            out->Get(L"User", 0, &u.v, nullptr, nullptr);
            if (!u.Text().empty()) f.user = (d.Text().empty() ? L"" : d.Text() + L"\\") + u.Text();
        }
        f.userLocked = logonUi && atConsole;        // with RDP, the console shows the sign-in screen anyway
    } else f.userKnown = !f.user.empty();

    rows.clear();
    if (SUCCEEDED(w.Query(L"SELECT Name, State FROM Win32_Service WHERE Name='CcmExec' OR Name='CmRcService'", { L"Name", L"State" }, rows))) {
        f.ccmExec = f.remoteCtl = Svc::Missing;
        for (const WmiRow& r : rows) (Lower(r[0]) == L"ccmexec" ? f.ccmExec : f.remoteCtl) = Lower(r[1]) == L"running" ? Svc::Running : Svc::Stopped;
    }

    step(f.search.empty() ? L"Reading registry..." : L"Reading installed software...");
    WmiReg reg(w);
    CheckRegistry(reg, f, GetTickCount64() + 90000);

    if (f.ccmExec == Svc::Running) {
        step(L"Checking MECM client...");
        Wmi c;
        hr = c.Connect(f.pc, L"root\\ccm\\ClientSDK");
        if (hr == static_cast<HRESULT>(WBEM_E_INVALID_NAMESPACE)) f.ccmWmiBroken = true;
        else if (SUCCEEDED(hr)) {
            Com<IWbemClassObject> out;
            if (SUCCEEDED(c.Call(L"CCM_ClientUtilities", L"CCM_ClientUtilities", L"DetermineIfRebootPending", nullptr, out)) && out) {
                Variant a, b;
                out->Get(L"RebootPending", 0, &a.v, nullptr, nullptr);
                out->Get(L"IsHardRebootPending", 0, &b.v, nullptr, nullptr);
                if (a.Text() == L"true" || b.Text() == L"true") { f.reboot = Tri::Yes; f.rebootWhy += (f.rebootWhy.empty() ? L"" : L", ") + wstring(L"MECM"); }
            }
        }
    }
    return S_OK;
}

static wstring FileVersion(const wstring& path, DWORD* build = nullptr) {
    DWORD z = 0, n = GetFileVersionInfoSizeW(path.c_str(), &z);
    if (!n) return wstring();
    vector<char> b(n);
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT cb = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, n, b.data()) || !VerQueryValueW(b.data(), L"\\", reinterpret_cast<void**>(&fi), &cb) || !fi) return wstring();
    if (build) *build = HIWORD(fi->dwFileVersionLS);
    wchar_t t[64];
    swprintf(t, 64, L"%u.%02u.%04u.%04u", static_cast<unsigned>(HIWORD(fi->dwFileVersionMS)), static_cast<unsigned>(LOWORD(fi->dwFileVersionMS)),
             static_cast<unsigned>(HIWORD(fi->dwFileVersionLS)), static_cast<unsigned>(LOWORD(fi->dwFileVersionLS)));
    return t;
}
static Svc ServiceState(SC_HANDLE scm, const wchar_t* name) {
    SC_HANDLE s = OpenServiceW(scm, name, SERVICE_QUERY_STATUS);
    if (!s) return GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST ? Svc::Missing : Svc::Unknown;
    SERVICE_STATUS st = {};
    Svc r = Svc::Unknown;
    if (QueryServiceStatus(s, &st)) r = st.dwCurrentState == SERVICE_RUNNING ? Svc::Running : Svc::Stopped;
    CloseServiceHandle(s);
    return r;
}

static void CheckByPort445(Facts& f, const std::function<void(const wchar_t*)>& step) {
    step(L"WMI failed, trying port 445...");
    const wstring host = L"\\\\" + f.pc;
    vector<wchar_t> hostBuf(host.c_str(), host.c_str() + host.size() + 1);
    LPBYTE buf = nullptr;
    if (NetWkstaGetInfo(hostBuf.data(), 100, &buf) == NERR_Success && buf) {
        f.actualName = reinterpret_cast<WKSTA_INFO_100*>(buf)->wki100_computername;
        NetApiBufferFree(buf);
        if (!NoNameCheck(f.pc) && !SamePc(f.actualName, f.pc)) { f.route = L"Port 445"; return; }
    }
    ULARGE_INTEGER avail = {}, total = {}, unused = {};
    if (!GetDiskFreeSpaceExW((host + L"\\C$\\").c_str(), &avail, &total, &unused)) {
        f.smbError = ErrorText(static_cast<HRESULT>(GetLastError()));
        return;
    }
    f.route = L"Port 445 (admin share, services, Remote Registry)";
    f.diskKnown = true;
    f.freeBytes = avail.QuadPart;
    f.totalBytes = total.QuadPart;

    if (SC_HANDLE scm = OpenSCManagerW(host.c_str(), nullptr, SC_MANAGER_CONNECT)) {
        f.ccmExec = ServiceState(scm, L"CcmExec");
        f.remoteCtl = ServiceState(scm, L"CmRcService");
        CloseServiceHandle(scm);
    }
    // Uptime. This counter restarts at zero every 49.7 days.
    buf = nullptr;
    if (NetRemoteTOD(host.c_str(), &buf) == NERR_Success && buf) {
        f.uptimeKnown = true;
        f.uptimeSec = reinterpret_cast<TIME_OF_DAY_INFO*>(buf)->tod_msecs / 1000;
        NetApiBufferFree(buf);
    }
    // Logged-on users. Windows keeps recently signed-out users in this list too.
    buf = nullptr;
    DWORD read = 0, count = 0;
    NET_API_STATUS ns = NetWkstaUserEnum(hostBuf.data(), 1, &buf, MAX_PREFERRED_LENGTH, &read, &count, nullptr);
    if ((ns == NERR_Success || ns == ERROR_MORE_DATA) && buf) {
        f.userKnown = f.userApprox = true;
        const WKSTA_USER_INFO_1* u = reinterpret_cast<WKSTA_USER_INFO_1*>(buf);
        wchar_t me[256] = L"";
        DWORD c = 256;
        GetUserNameW(me, &c);
        for (DWORD i = 0; i < read; ++i) {
            wstring n = u[i].wkui1_username ? u[i].wkui1_username : L"", d = u[i].wkui1_logon_domain ? u[i].wkui1_logon_domain : L"";
            if (n.empty() || n.back() == L'$' || Lower(n) == Lower(me) || Upper(d) == L"NT SERVICE" || Upper(d) == L"WINDOW MANAGER" || Upper(d) == L"FONT DRIVER HOST") continue;
            f.user = d.empty() ? n : d + L"\\" + n;
            break;
        }
    }
    if (buf) NetApiBufferFree(buf);

    RemoteReg reg;
    DWORD e = reg.Connect(f.pc);
    if (e == 0) CheckRegistry(reg, f, GetTickCount64() + 90000);
    else f.smbError = (e == ERROR_ACCESS_DENIED ? wstring(L"Remote Registry refused this account") : wstring(L"Remote Registry isn't available"))
        + L", so restart and software checks aren't possible this way.";
    if (f.windows.empty()) {
        DWORD build = 0;
        if (!FileVersion(host + L"\\C$\\Windows\\System32\\ntoskrnl.exe", &build).empty() && build)
            f.windows = wstring(build >= 22000 ? L"11" : L"10") + L" (" + std::to_wstring(build) + L" family)";
    }
    if (f.ccmVersion.empty()) f.ccmVersion = FileVersion(host + L"\\C$\\Windows\\CCM\\CcmExec.exe");
}

static Facts CheckPc(const wstring& pc, const wstring& search, const std::function<void(const wchar_t*)>& step) {
    Facts f;
    f.pc = pc;
    f.search = Trim(search);
    step(L"Looking for the PC...");
    CheckNetwork(f);
    if (f.online) {
        if (f.port135) {
            step(L"Connecting to WMI...");
            HRESULT hr = CheckByWmi(f, step);
            if (FAILED(hr)) f.wmiError = ErrorText(hr);
        } else f.wmiError = L"Port 135 is closed, so WMI can't be used.";
        if (f.route.empty() && f.port445) CheckByPort445(f, step);
    }
    GetLocalTime(&f.when);
    return f;
}

// ---------------------------------------------------------------------------
// Background workers
// ---------------------------------------------------------------------------

struct Job { int id; int run; wstring pc, search; };
struct Update { int id; int run; bool done; wstring step; Facts facts; };

class Pool {
public:
    void Start(const vector<Job>& jobs, int limit, std::function<void(std::unique_ptr<Update>)> sink) {
        std::lock_guard<std::mutex> g(m_);
        sink_ = sink;
        q_.insert(q_.end(), jobs.begin(), jobs.end());
        while (threads_ < limit && threads_ - idle_ < static_cast<int>(q_.size()) + busy_) {
            if (idle_ >= static_cast<int>(q_.size())) break;
            ++threads_;
            ++idle_;
            std::thread(&Pool::Work, this).detach();
        }
        cv_.notify_all();
    }
    void Clear() { std::lock_guard<std::mutex> g(m_); q_.clear(); }
private:
    void Work() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::unique_lock<std::mutex> l(m_);
        for (;;) {
            cv_.wait(l, [this] { return !q_.empty(); });
            Job j = q_.front();
            q_.pop_front();
            --idle_;
            ++busy_;
            auto sink = sink_;
            l.unlock();
            std::unique_ptr<Update> u(new Update{ j.id, j.run, true, L"", Facts() });
            u->facts = CheckPc(j.pc, j.search, [&](const wchar_t* t) { sink(std::unique_ptr<Update>(new Update{ j.id, j.run, false, t, Facts() })); });
            sink(std::move(u));
            l.lock();
            --busy_;
            ++idle_;
        }
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Job> q_;
    std::function<void(std::unique_ptr<Update>)> sink_;
    int threads_ = 0, idle_ = 0, busy_ = 0;
};
static Pool& ThePool() { static Pool* p = new Pool; return *p; }      // never destroyed: workers may outlive the window

// ---------------------------------------------------------------------------
// User interface
// ---------------------------------------------------------------------------

struct Theme { COLORREF bg, panel, text, muted, accent, onAccent, line, button, good, warn, bad; };
static const Theme kDark  = { RGB(30, 32, 36), RGB(39, 42, 47), RGB(230, 232, 235), RGB(155, 161, 170), RGB(86, 168, 245), RGB(12, 24, 38), RGB(62, 66, 73), RGB(52, 56, 63), RGB(110, 206, 130), RGB(240, 190, 90), RGB(250, 125, 120) };
static const Theme kLight = { RGB(243, 244, 246), RGB(255, 255, 255), RGB(28, 31, 35), RGB(94, 100, 109), RGB(0, 95, 184), RGB(255, 255, 255), RGB(208, 212, 218), RGB(229, 232, 236), RGB(20, 115, 50), RGB(145, 85, 0), RGB(185, 30, 30) };
static const Theme& T() { return g_set.dark ? kDark : kLight; }

struct Row {
    int id = 0;
    int run = 0;                    // which check the row is waiting for
    bool busy = false, quiet = false;
    bool have = false;              // facts and outcome are filled in
    Facts facts;
    Outcome out;
};

enum {
    idNames = 100, idSearch, idCheck, idStop, idWatch, idList, idDetails, idCopy, idExport, idTheme, idSettings, idAbout, idExit,
    idmRecheck = 200, idmCopyName, idmCopyReport, idmRemote, idmRdp, idmShare, idmTemp, idmRemove
};
enum { WM_APP_UPDATE = WM_APP + 1, WM_APP_TRAY };
enum { timerWatch = 1 };

static HINSTANCE g_inst;
static HWND g_wnd, g_names, g_search, g_check, g_stop, g_watch, g_list, g_details, g_copy, g_export, g_theme, g_settings, g_about, g_exit;
static HFONT g_font, g_bold, g_mono;
static HBRUSH g_bgBrush, g_panelBrush;
static int g_dpi = 96;
static vector<Row> g_rows;
static int g_nextId = 1, g_nextRun = 1;
static wstring g_status = L"Paste PC names on the left, then press Check (F5).";
static wstring g_notice;            // shown after the summary until the next check
static int g_sortCol = -1;
static bool g_sortDown = false;
static bool g_trayShown = false;
static HWND g_lastFocus;

static const wchar_t* kHead[cCount] = { L"PC", L"Status", L"Why", L"Logged-on user", L"Free on C:", L"Restart", L"Uptime", L"Software", L"MECM client", L"Windows", L"IP address" };
static const int kWide[cCount] = { 130, 100, 290, 165, 85, 75, 75, 190, 150, 215, 115 };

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
    switch (t) {
    case Tone::Good: return T().good;
    case Tone::Warn: return T().warn;
    case Tone::Bad: return T().bad;
    case Tone::Muted: return T().muted;
    default: return T().text;
    }
}
static void SetStatus(const wstring& s) {
    g_status = s;
    RECT r;
    GetClientRect(g_wnd, &r);
    r.top = r.bottom - S(30);
    InvalidateRect(g_wnd, &r, FALSE);
}
static int BusyCount() {
    return static_cast<int>(std::count_if(g_rows.begin(), g_rows.end(), [](const Row& r) { return r.busy; }));
}
static bool Absent(const Row& r) { return r.have && (r.out.verdict == Verdict::Offline || r.out.verdict == Verdict::NoDns); }

// Disabling the button that has the focus would leave the keyboard dead, F5 included.
static void Enable(HWND button, bool on) {
    if (!on && GetFocus() == button) SetFocus(g_list);
    if (!on && g_lastFocus == button) g_lastFocus = g_list;
    EnableWindow(button, on);
    InvalidateRect(button, nullptr, FALSE);
}
static void ShowSummary() {
    int busy = BusyCount(), n[4] = { 0, 0, 0, 0 };
    for (const Row& r : g_rows) {
        if (!r.have) continue;
        switch (r.out.verdict) {
        case Verdict::Ready: ++n[0]; break;
        case Verdict::Check: ++n[1]; break;
        case Verdict::NotReady: case Verdict::NoAccess: ++n[2]; break;
        case Verdict::Offline: case Verdict::NoDns: ++n[3]; break;
        default: break;
        }
    }
    wstring s;
    auto add = [&](int c, const wchar_t* t) { if (c) s += (s.empty() ? L"" : L",  ") + std::to_wstring(c) + L" " + t; };
    add(n[0], L"ready");
    add(n[1], L"to check");
    add(n[2], L"not ready");
    add(n[3], L"offline");
    if (busy) s = L"Checking " + std::to_wstring(busy) + (busy == 1 ? L" PC" : L" PCs") + (s.empty() ? L"..." : L"...   " + s);
    if (g_set.watchOffline && n[3]) s += L"   (watching offline PCs every " + std::to_wstring(g_set.watchMinutes) + L" min)";
    SetStatus((s.empty() ? wstring(L"Paste PC names on the left, then press Check (F5).") : s) + g_notice);
    const bool results = std::any_of(g_rows.begin(), g_rows.end(), [](const Row& r) { return r.have; });
    Enable(g_stop, busy > 0);
    Enable(g_copy, results);
    Enable(g_export, results);
}
static vector<int> SelectedRows() {
    vector<int> v;
    for (int i = -1; (i = ListView_GetNextItem(g_list, i, LVNI_SELECTED)) >= 0;)
        if (i < static_cast<int>(g_rows.size())) v.push_back(i);
    return v;
}
static wstring ReportText(const vector<int>& idx) {
    wstring t;
    for (int i : idx) {
        const Row& r = g_rows[static_cast<size_t>(i)];
        if (!r.have) continue;
        if (!t.empty()) t += L"\r\n";
        t += DetailsText(r.facts, r.out);
    }
    return t;
}
static void ShowDetails() {
    vector<int> sel = SelectedRows();
    if (sel.empty() && g_rows.size() == 1) sel.push_back(0);
    wstring t = ReportText(sel);
    if (t.empty()) t = g_rows.empty() ? L"" : L"Select a PC above to see its details.";
    if (WindowText(g_details) != t) SetWindowTextW(g_details, t.c_str());
}
static void RedrawList() {                                      // the heading too, for the sort arrow
    InvalidateRect(g_list, nullptr, TRUE);
    InvalidateRect(ListView_GetHeader(g_list), nullptr, TRUE);
}
static void RefreshRow(int i) { ListView_RedrawItems(g_list, i, i); }

static void PostUpdate(std::unique_ptr<Update> u) {
    if (PostMessageW(g_wnd, WM_APP_UPDATE, 0, reinterpret_cast<LPARAM>(u.get()))) (void)u.release();
}
static void Enqueue(const vector<int>& idx, bool quiet) {
    vector<Job> jobs;
    wstring search = Trim(WindowText(g_search));
    for (int i : idx) {
        Row& r = g_rows[static_cast<size_t>(i)];
        if (r.busy && !(r.quiet && !quiet)) continue;           // a real check takes over from a background one
        r.busy = true;
        r.quiet = quiet && r.have;
        r.run = g_nextRun++;
        if (!r.quiet) {
            r.have = false;
            r.out = Outcome();
            r.out.verdict = Verdict::Checking;
            r.out.cell[cPc].text = r.facts.pc;
            r.out.cell[cStatus] = { VerdictText(Verdict::Checking), Tone::Muted };
            r.out.cell[cWhy] = { L"Waiting...", Tone::Muted };
        }
        jobs.push_back({ r.id, r.run, r.facts.pc, search });
        RefreshRow(i);
    }
    if (!jobs.empty()) ThePool().Start(jobs, g_set.parallelChecks, PostUpdate);
    ShowSummary();
    ShowDetails();
}
static void StartCheck() {
    vector<wstring> rejected, names = ParsePcNames(WindowText(g_names), &rejected);
    if (names.empty()) {
        SetStatus(rejected.empty() ? L"Type or paste at least one PC name first." : L"\"" + rejected[0] + L"\" isn't a valid PC name.");
        SetFocus(g_names);
        return;
    }
    ThePool().Clear();                  // start over, in case the software title changed mid-check
    for (Row& r : g_rows) { r.busy = r.quiet = false; r.run = 0; }
    g_notice.clear();
    if (!rejected.empty()) g_notice = L"   Skipped " + std::to_wstring(rejected.size()) + (rejected.size() == 1 ? L" invalid name: \"" : L" invalid names, such as \"") + rejected[0] + L"\"";
    vector<Row> rows;                   // the list always matches the names box
    for (const wstring& n : names) {
        auto it = std::find_if(g_rows.begin(), g_rows.end(), [&](const Row& r) { return r.facts.pc == n; });
        if (it != g_rows.end()) rows.push_back(*it);
        else { Row r; r.id = g_nextId++; r.facts.pc = n; rows.push_back(r); }
    }
    g_rows.swap(rows);
    g_sortCol = -1;
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(g_list, static_cast<int>(g_rows.size()), 0);
    vector<int> all;
    for (int i = 0; i < static_cast<int>(g_rows.size()); ++i) all.push_back(i);
    Enqueue(all, false);
    RedrawList();
}
static void StopAll() {
    ThePool().Clear();
    for (size_t i = 0; i < g_rows.size(); ++i) {
        Row& r = g_rows[i];
        if (!r.busy) continue;
        r.busy = false;
        r.run = 0;                      // a late answer will be ignored
        if (!r.have) {
            r.out.verdict = Verdict::Stopped;
            r.out.cell[cStatus] = { VerdictText(Verdict::Stopped), Tone::Muted };
            r.out.cell[cWhy] = { L"Not checked", Tone::Muted };
        }
        RefreshRow(static_cast<int>(i));
    }
    ShowSummary();
}
static void Notify(const wstring& title, const wstring& text) {
    NOTIFYICONDATAW n = {};
    n.cbSize = sizeof n;
    n.hWnd = g_wnd;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    n.uCallbackMessage = WM_APP_TRAY;
    n.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
    lstrcpynW(n.szTip, kAppName, ARRAYSIZE(n.szTip));
    if (!g_trayShown) g_trayShown = Shell_NotifyIconW(NIM_ADD, &n) != FALSE;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_INFO;
    lstrcpynW(n.szInfoTitle, title.c_str(), ARRAYSIZE(n.szInfoTitle));
    lstrcpynW(n.szInfo, text.c_str(), ARRAYSIZE(n.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &n);
    if (GetForegroundWindow() != g_wnd) {
        FLASHWINFO fi = { sizeof fi, g_wnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0 };
        FlashWindowEx(&fi);
    }
}
static void OnUpdate(Update* raw) {
    std::unique_ptr<Update> u(raw);
    for (size_t i = 0; i < g_rows.size(); ++i) {
        Row& r = g_rows[i];
        if (r.id != u->id || r.run != u->run || !r.busy) continue;
        if (!u->done) {
            if (!r.quiet) { r.out.cell[cWhy] = { u->step, Tone::Muted }; RefreshRow(static_cast<int>(i)); }
            return;
        }
        bool wasAbsent = r.quiet && Absent(r);
        r.busy = r.quiet = false;
        r.have = true;
        r.facts = u->facts;
        r.out = Judge(r.facts, g_set);
        RefreshRow(static_cast<int>(i));
        ShowSummary();
        ShowDetails();
        if (wasAbsent && !Absent(r)) Notify(r.facts.pc + L" is online", wstring(VerdictText(r.out.verdict)) + L": " + r.out.cell[cWhy].text);
        return;
    }
}
static void WatchTick() {
    if (!g_set.watchOffline) return;
    vector<int> idx;
    for (int i = 0; i < static_cast<int>(g_rows.size()); ++i)
        if (!g_rows[static_cast<size_t>(i)].busy && Absent(g_rows[static_cast<size_t>(i)])) idx.push_back(i);
    if (!idx.empty()) Enqueue(idx, true);
}
static void ResetWatchTimer() {
    KillTimer(g_wnd, timerWatch);
    if (g_set.watchOffline) SetTimer(g_wnd, timerWatch, static_cast<UINT>(g_set.watchMinutes) * 60000u, nullptr);
}

static void SortBy(int col) {
    g_sortDown = g_sortCol == col && !g_sortDown;
    g_sortCol = col;
    vector<int> selIds;
    for (int i : SelectedRows()) selIds.push_back(g_rows[static_cast<size_t>(i)].id);
    auto num = [col](const Row& r, double& v) -> bool {
        if (!r.have) return false;
        if (col == cFree && r.facts.diskKnown) { v = static_cast<double>(r.facts.freeBytes); return true; }
        if (col == cUptime && r.facts.uptimeKnown) { v = static_cast<double>(r.facts.uptimeSec); return true; }
        if (col == cStatus) { v = static_cast<double>(r.out.verdict); return true; }
        return false;
    };
    std::stable_sort(g_rows.begin(), g_rows.end(), [&](const Row& a, const Row& b) {
        const Row& x = g_sortDown ? b : a;
        const Row& y = g_sortDown ? a : b;
        double p = 0, q = 0;
        bool hp = num(x, p), hq = num(y, q);
        if (hp && hq) return p < q;
        if (hp != hq) return hp;
        return _wcsicmp(x.out.cell[col].text.c_str(), y.out.cell[col].text.c_str()) < 0;
    });
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    for (int i = 0; i < static_cast<int>(g_rows.size()); ++i)
        if (std::find(selIds.begin(), selIds.end(), g_rows[static_cast<size_t>(i)].id) != selIds.end()) ListView_SetItemState(g_list, i, LVIS_SELECTED, LVIS_SELECTED);
    RedrawList();
}

static bool CopyText(const wstring& t) {
    if (t.empty() || !OpenClipboard(g_wnd)) return false;
    EmptyClipboard();
    size_t cb = (t.size() + 1) * sizeof(wchar_t);
    bool ok = false;
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, cb)) {
        if (void* p = GlobalLock(h)) {
            memcpy(p, t.c_str(), cb);
            GlobalUnlock(h);
            ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
        }
        if (!ok) GlobalFree(h);
    }
    CloseClipboard();
    return ok;
}
static void CopyReport() {
    vector<int> idx = SelectedRows();
    if (idx.empty()) for (int i = 0; i < static_cast<int>(g_rows.size()); ++i) idx.push_back(i);
    idx.erase(std::remove_if(idx.begin(), idx.end(), [](int i) { return !g_rows[static_cast<size_t>(i)].have; }), idx.end());
    if (CopyText(ReportText(idx))) SetStatus(L"Copied the report for " + std::to_wstring(idx.size()) + (idx.size() == 1 ? L" PC." : L" PCs."));
    else SetStatus(L"Nothing was copied.");
}
static void ExportCsv() {
    wchar_t file[MAX_PATH] = L"PCReadyCheck.csv";
    OPENFILENAMEW o = {};
    o.lStructSize = sizeof o;
    o.hwndOwner = g_wnd;
    o.lpstrFilter = L"CSV file (*.csv)\0*.csv\0";
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.lpstrDefExt = L"csv";
    o.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&o)) return;
    vector<std::pair<Facts, Outcome>> rows;
    for (const Row& r : g_rows) if (r.have) rows.push_back({ r.facts, r.out });
    SetStatus(WriteFileText(file, CsvText(rows), true) ? L"Saved " + wstring(file) : L"Couldn't save " + wstring(file) + L": " + ErrorText(static_cast<HRESULT>(GetLastError())));
}

static bool FileExists(const wstring& f) {
    DWORD a = GetFileAttributesW(f.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static wstring FindRemoteControl() {
    if (!g_set.remoteControlViewer.empty()) return FileExists(g_set.remoteControlViewer) ? g_set.remoteControlViewer : wstring();
    vector<wstring> dirs;
    wchar_t b[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"SMS_ADMIN_UI_PATH", b, MAX_PATH);      // set by the console installer
    if (n && n < MAX_PATH) dirs.push_back(b);
    n = GetEnvironmentVariableW(L"ProgramFiles(x86)", b, MAX_PATH);
    if (n && n < MAX_PATH)
        for (const wchar_t* p : { L"Microsoft Endpoint Manager", L"Microsoft Configuration Manager", L"Microsoft Endpoint Configuration Manager" })
            dirs.push_back(wstring(b) + L"\\" + p + L"\\AdminConsole\\bin\\i386");
    for (const wstring& d : dirs) if (FileExists(d + L"\\CmRcViewer.exe")) return d + L"\\CmRcViewer.exe";
    return wstring();
}
static void Launch(const wstring& file, const wstring& args) {
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(g_wnd, L"open", file.c_str(), args.empty() ? nullptr : args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32)
        SetStatus(L"Couldn't open " + file + L": " + ErrorText(static_cast<HRESULT>(GetLastError())));
}
static void RemoveRows(const vector<int>& sel) {
    if (sel.empty()) return;
    vector<wstring> gone;
    for (size_t k = sel.size(); k-- > 0;) { gone.push_back(g_rows[static_cast<size_t>(sel[k])].facts.pc); g_rows.erase(g_rows.begin() + sel[k]); }
    wstring t;                          // keep names that were typed but not checked yet
    for (const wstring& n : ParsePcNames(WindowText(g_names)))
        if (std::find(gone.begin(), gone.end(), n) == gone.end()) t += n + L"\r\n";
    SetWindowTextW(g_names, t.c_str());
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(g_list, static_cast<int>(g_rows.size()), 0);
    RedrawList();
    ShowSummary();
    ShowDetails();
}
static void RowMenu(POINT pt) {
    vector<int> sel = SelectedRows();
    if (sel.empty()) return;
    if (pt.x == -1 && pt.y == -1) {                     // opened from the keyboard
        RECT r = {};
        ListView_GetItemRect(g_list, sel[0], &r, LVIR_LABEL);
        pt = { r.left + S(20), r.bottom };
        ClientToScreen(g_list, &pt);
    }
    const bool one = sel.size() == 1;
    const wstring pc = g_rows[static_cast<size_t>(sel[0])].facts.pc, viewer = FindRemoteControl();
    const UINT only = one ? MF_STRING : MF_STRING | MF_GRAYED;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, idmRecheck, L"Check again");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, idmCopyName, one ? L"Copy PC name" : L"Copy PC names");
    AppendMenuW(m, MF_STRING, idmCopyReport, L"Copy report\tCtrl+C");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, viewer.empty() ? MF_STRING | MF_GRAYED : only, idmRemote, viewer.empty() ? L"MECM Remote Control (CmRcViewer.exe not found)" : L"MECM Remote Control");
    AppendMenuW(m, only, idmRdp, L"Remote Desktop");
    AppendMenuW(m, only, idmShare, L"Open C$");
    AppendMenuW(m, only, idmTemp, L"Open C$\\TEMP");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, idmRemove, L"Remove from list\tDel");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    sel = SelectedRows();                               // results may have arrived while the menu was open
    if (sel.empty()) return;
    switch (cmd) {
    case idmRecheck: Enqueue(sel, false); break;
    case idmCopyName: {
        wstring t;
        for (int i : sel) t += (t.empty() ? L"" : L"\r\n") + g_rows[static_cast<size_t>(i)].facts.pc;
        if (CopyText(t)) SetStatus(L"Copied.");
        break;
    }
    case idmCopyReport: CopyReport(); break;
    case idmRemote: Launch(viewer, pc); break;
    case idmRdp:    Launch(L"mstsc.exe", L"/v:" + pc); break;
    case idmShare:  Launch(L"\\\\" + pc + L"\\C$", L""); break;
    case idmTemp:   Launch(L"\\\\" + pc + L"\\C$\\TEMP", L""); break;
    case idmRemove: RemoveRows(sel); break;
    default: break;
    }
}

static void Layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    const int w = rc.right, h = rc.bottom, pad = S(12), left = S(210), foot = S(30), btn = S(30), lab = S(20), edit = S(26);
    const int x2 = pad + left + pad, bottom = h - foot;
    int y = bottom - S(6) - btn;
    HDWP d = BeginDeferWindowPos(13);
    auto place = [&](HWND c, int x, int yy, int cw, int ch) { if (d) d = DeferWindowPos(d, c, nullptr, x, yy, std::max(cw, 1), std::max(ch, 1), SWP_NOZORDER | SWP_NOACTIVATE); };
    const int half = (left - S(6)) / 2;
    place(g_about, pad, y, half, btn);
    place(g_exit, pad + half + S(6), y, left - half - S(6), btn);
    y -= S(6) + btn;
    place(g_theme, pad, y, half, btn);
    place(g_settings, pad + half + S(6), y, left - half - S(6), btn);
    y -= S(14) + btn;
    place(g_copy, pad, y, (left - S(6)) / 2, btn);
    place(g_export, pad + (left - S(6)) / 2 + S(6), y, left - (left - S(6)) / 2 - S(6), btn);
    y -= S(12) + S(24);
    place(g_watch, pad, y, left, S(24));
    y -= S(8) + S(34);
    place(g_check, pad, y, left - S(76), S(34));
    place(g_stop, pad + left - S(70), y, S(70), S(34));
    y -= S(12) + edit;
    place(g_search, pad, y, left, edit);
    y -= lab + S(10);
    place(g_names, pad, pad + lab, left, y - pad - lab);
    const int detailsH = std::max(S(120), (bottom - pad) * 36 / 100);
    place(g_list, x2, pad, w - x2 - pad, bottom - S(6) - detailsH - S(8) - pad);
    place(g_details, x2, bottom - S(6) - detailsH, w - x2 - pad, detailsH);
    if (d) EndDeferWindowPos(d);
    InvalidateRect(g_wnd, nullptr, TRUE);
}
static void MakeFonts() {
    for (HFONT f : { g_font, g_bold, g_mono }) if (f) DeleteObject(f);
    auto make = [](int px, int weight, const wchar_t* face) {
        return CreateFontW(-MulDiv(px, g_dpi, 96), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
    };
    g_font = make(13, FW_NORMAL, L"Segoe UI");
    g_bold = make(13, FW_SEMIBOLD, L"Segoe UI");
    g_mono = make(13, FW_NORMAL, L"Consolas");
    for (HWND c : { g_names, g_search, g_check, g_stop, g_watch, g_list, g_copy, g_export, g_theme, g_settings, g_about, g_exit }) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), FALSE);
    SendMessageW(g_details, WM_SETFONT, reinterpret_cast<WPARAM>(g_mono), FALSE);
    for (HWND c : { g_names, g_search, g_details }) SendMessageW(c, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(6), S(6)));
}
static void ApplyTheme() {
    if (g_bgBrush) DeleteObject(g_bgBrush);
    if (g_panelBrush) DeleteObject(g_panelBrush);
    g_bgBrush = CreateSolidBrush(T().bg);
    g_panelBrush = CreateSolidBrush(T().panel);
    BOOL dark = g_set.dark;
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    const wchar_t* th = g_set.dark ? L"DarkMode_Explorer" : L"Explorer";
    for (HWND c : { g_list, g_names, g_details }) SetWindowTheme(c, th, nullptr);
    ListView_SetBkColor(g_list, T().panel);
    ListView_SetTextBkColor(g_list, CLR_NONE);
    ListView_SetTextColor(g_list, T().text);
    SetWindowTextW(g_theme, g_set.dark ? L"Light" : L"Dark");
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}
static void ToggleTheme() { g_set.dark = !g_set.dark; ApplyTheme(); SaveSettings(); }

static void ReloadIfEdited() {
    if (!SettingsFileChanged()) return;
    int w = g_set.width, h = g_set.height;
    bool mx = g_set.maximized;
    LoadSettings();
    g_set.width = w; g_set.height = h; g_set.maximized = mx;
    if (g_setBroken) { SetStatus(L"PCReadyCheck.json has a typo, so it was ignored. In paths, use \\\\ for each \\."); return; }
    for (Row& r : g_rows) if (r.have) r.out = Judge(r.facts, g_set);
    ApplyTheme();
    InvalidateRect(g_watch, nullptr, FALSE);
    ResetWatchTimer();
    ShowSummary();
    ShowDetails();
}

static void DrawButton(const DRAWITEMSTRUCT* d) {
    RECT r = d->rcItem;
    const bool off = (d->itemState & ODS_DISABLED) != 0, down = (d->itemState & ODS_SELECTED) != 0, focus = (d->itemState & ODS_FOCUS) != 0;
    wstring t = WindowText(d->hwndItem);
    FillRect(d->hDC, &r, g_bgBrush);
    SetBkMode(d->hDC, TRANSPARENT);
    HGDIOBJ old = SelectObject(d->hDC, g_font);
    if (d->CtlID == idWatch) {
        const int b = S(16);
        RECT box = { r.left + S(1), (r.top + r.bottom - b) / 2, r.left + S(1) + b, (r.top + r.bottom - b) / 2 + b };
        HBRUSH in = CreateSolidBrush(g_set.watchOffline ? T().accent : T().panel), edge = CreateSolidBrush(g_set.watchOffline ? T().accent : T().muted);
        FillRect(d->hDC, &box, in);
        FrameRect(d->hDC, &box, edge);
        DeleteObject(in);
        DeleteObject(edge);
        if (g_set.watchOffline) {
            HPEN pen = CreatePen(PS_SOLID, std::max(2, S(2)), T().onAccent);
            HGDIOBJ op = SelectObject(d->hDC, pen);
            MoveToEx(d->hDC, box.left + S(3), box.top + S(8), nullptr);
            LineTo(d->hDC, box.left + S(7), box.top + S(12));
            LineTo(d->hDC, box.left + S(13), box.top + S(4));
            SelectObject(d->hDC, op);
            DeleteObject(pen);
        }
        r.left = box.right + S(8);
        SetTextColor(d->hDC, T().text);
        DrawTextW(d->hDC, t.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    } else {
        const bool main = d->CtlID == idCheck;
        COLORREF fill = main ? T().accent : T().button;
        if (down) fill = RGB(GetRValue(fill) * 85 / 100, GetGValue(fill) * 85 / 100, GetBValue(fill) * 85 / 100);
        HBRUSH b = CreateSolidBrush(fill);
        HPEN p = CreatePen(PS_SOLID, 1, main ? fill : T().line);
        HGDIOBJ ob = SelectObject(d->hDC, b), op = SelectObject(d->hDC, p);
        RoundRect(d->hDC, r.left, r.top, r.right, r.bottom, S(6), S(6));
        SelectObject(d->hDC, ob);
        SelectObject(d->hDC, op);
        DeleteObject(b);
        DeleteObject(p);
        if (main) SelectObject(d->hDC, g_bold);
        SetTextColor(d->hDC, off ? T().muted : main ? T().onAccent : T().text);
        DrawTextW(d->hDC, t.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        r = d->rcItem;
        InflateRect(&r, -S(3), -S(3));
    }
    if (focus && !(d->itemState & ODS_NOFOCUSRECT)) { SetTextColor(d->hDC, T().text); SetBkColor(d->hDC, T().bg); DrawFocusRect(d->hDC, &r); }
    SelectObject(d->hDC, old);
}

static LRESULT ListDraw(NMLVCUSTOMDRAW* c) {
    switch (c->nmcd.dwDrawStage) {
    case CDDS_PREPAINT: return CDRF_NOTIFYITEMDRAW;
    case CDDS_ITEMPREPAINT: return CDRF_NOTIFYSUBITEMDRAW;
    case CDDS_ITEMPREPAINT | CDDS_SUBITEM: {
        size_t i = c->nmcd.dwItemSpec;
        if (HighContrast() || i >= g_rows.size() || c->iSubItem < 0 || c->iSubItem >= cCount) return CDRF_DODEFAULT;
        c->clrText = ToneColor(g_rows[i].out.cell[c->iSubItem].tone);
        SelectObject(c->nmcd.hdc, c->iSubItem <= cStatus ? g_bold : g_font);
        return CDRF_NEWFONT;
    }
    default: return CDRF_DODEFAULT;
    }
}
// Paints the column headings in the current theme.
static LRESULT CALLBACK ListProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_NOTIFY) {
        const NMHDR* n = reinterpret_cast<NMHDR*>(l);
        if (n->code == NM_CUSTOMDRAW && n->hwndFrom == ListView_GetHeader(h) && !HighContrast()) {
            const NMCUSTOMDRAW* c = reinterpret_cast<NMCUSTOMDRAW*>(l);
            if (c->dwDrawStage == CDDS_PREPAINT) {
                RECT r;
                GetClientRect(n->hwndFrom, &r);
                HBRUSH b = CreateSolidBrush(T().button);
                FillRect(c->hdc, &r, b);
                DeleteObject(b);
                return CDRF_NOTIFYITEMDRAW;
            }
            if (c->dwDrawStage == CDDS_ITEMPREPAINT) {
                int i = static_cast<int>(c->dwItemSpec);
                RECT r = c->rc;
                HBRUSH b = CreateSolidBrush(T().button), e = CreateSolidBrush(T().line);
                FillRect(c->hdc, &r, b);
                RECT edge = { r.right - 1, r.top + S(4), r.right, r.bottom - S(4) };
                FillRect(c->hdc, &edge, e);
                DeleteObject(b);
                DeleteObject(e);
                wstring t = i >= 0 && i < cCount ? kHead[i] : L"";
                if (i == g_sortCol) t += g_sortDown ? L" \x25BC" : L" \x25B2";
                r.left += S(7);
                r.right -= S(4);
                SetBkMode(c->hdc, TRANSPARENT);
                SetTextColor(c->hdc, T().muted);
                HGDIOBJ old = SelectObject(c->hdc, g_font);
                DrawTextW(c->hdc, t.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                SelectObject(c->hdc, old);
                return CDRF_SKIPDEFAULT;
            }
        }
    }
    return DefSubclassProc(h, m, w, l);
}
// Ctrl+A and Esc in the text boxes, and Enter in the software box.
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_KEYDOWN && w == 'A' && GetKeyState(VK_CONTROL) < 0) { SendMessageW(h, EM_SETSEL, 0, -1); return 0; }
    if (m == WM_CHAR && w == 1) return 0;
    if ((m == WM_KEYDOWN || m == WM_CHAR) && w == VK_ESCAPE) return 0;      // a multi-line box would close the whole window
    if (h == g_search) {
        if (m == WM_GETDLGCODE && w == VK_RETURN) return DLGC_WANTALLKEYS | DefSubclassProc(h, m, w, l);
        if (m == WM_KEYDOWN && w == VK_RETURN) { StartCheck(); return 0; }
        if (m == WM_CHAR && w == VK_RETURN) return 0;
    }
    return DefSubclassProc(h, m, w, l);
}

static void AboutBox() {
    wstring t = wstring(kAppName) + L" " + kVersion + L"\n\nAuthor: " + kAuthor + L"\nBuilt: " + FromUtf8(__DATE__ " " __TIME__)
        + L"\n\nChecks whether a PC is ready for a manual install.\nRead-only: it doesn't change anything on the PCs it checks.\n\nSettings: " + SettingsFile();
    MessageBoxW(g_wnd, t.c_str(), L"About PC Ready Check", MB_OK | MB_ICONINFORMATION);
}

static void CreateControls() {
    auto make = [](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, 0, 0, 10, 10, g_wnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_inst, nullptr);
    };
    g_names    = make(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL, idNames);
    g_search   = make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, idSearch);
    g_check    = make(L"BUTTON", L"Check  (F5)", BS_OWNERDRAW, idCheck);
    g_stop     = make(L"BUTTON", L"Stop", BS_OWNERDRAW, idStop);
    g_watch    = make(L"BUTTON", L"Watch for offline PCs", BS_OWNERDRAW, idWatch);
    g_copy     = make(L"BUTTON", L"Copy report", BS_OWNERDRAW, idCopy);
    g_export   = make(L"BUTTON", L"Save CSV", BS_OWNERDRAW, idExport);
    g_theme    = make(L"BUTTON", L"Light", BS_OWNERDRAW, idTheme);
    g_settings = make(L"BUTTON", L"Settings", BS_OWNERDRAW, idSettings);
    g_about    = make(L"BUTTON", L"About", BS_OWNERDRAW, idAbout);
    g_exit     = make(L"BUTTON", L"Exit", BS_OWNERDRAW, idExit);
    g_list     = make(WC_LISTVIEWW, L"PCs", WS_BORDER | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS, idList);
    g_details  = make(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, idDetails);
    SendMessageW(g_names, EM_SETLIMITTEXT, 1024 * 1024, 0);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP | LVS_EX_HEADERDRAGDROP);
    for (int i = 0; i < cCount; ++i) {
        LVCOLUMNW c = {};
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        c.cx = S(kWide[i]);
        c.pszText = const_cast<wchar_t*>(kHead[i]);
        c.iSubItem = i;
        ListView_InsertColumn(g_list, i, &c);
    }
    SetWindowSubclass(g_list, ListProc, 1, 0);
    for (HWND e : { g_names, g_search, g_details }) SetWindowSubclass(e, EditProc, 1, 0);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        g_wnd = h;
        g_dpi = static_cast<int>(GetDpiForWindow(h));
        CreateControls();
        MakeFonts();
        ApplyTheme();
        ResetWatchTimer();
        ShowSummary();
        return 0;
    case WM_SIZE:
        if (w != SIZE_MINIMIZED) Layout();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* i = reinterpret_cast<MINMAXINFO*>(l);
        i->ptMinTrackSize = { S(720), S(460) };
        return 0;
    }
    case WM_DPICHANGED: {
        int old = g_dpi;
        g_dpi = HIWORD(w);
        MakeFonts();
        for (int i = 0; i < cCount; ++i) ListView_SetColumnWidth(g_list, i, MulDiv(ListView_GetColumnWidth(g_list, i), g_dpi, old));
        const RECT* r = reinterpret_cast<RECT*>(l);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Layout();
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) g_lastFocus = GetFocus();
        else { ReloadIfEdited(); if (g_lastFocus) SetFocus(g_lastFocus); }
        return 0;
    case WM_SETFOCUS:
        SetFocus(g_lastFocus ? g_lastFocus : g_names);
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
        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ old = SelectObject(dc, g_font);
        SetTextColor(dc, T().muted);
        RECT r = { S(12), foot.top, rc.right - S(12), foot.bottom };
        DrawTextW(dc, g_status.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        SetTextColor(dc, T().text);
        for (HWND c : { g_names, g_search }) {
            RECT e;
            GetWindowRect(c, &e);
            MapWindowPoints(nullptr, h, reinterpret_cast<POINT*>(&e), 2);
            RECT t = { e.left, e.top - S(20), e.right, e.top - S(2) };
            DrawTextW(dc, c == g_names ? L"PC names" : L"Software to look for (optional)", -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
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
        if (n->idFrom != idList) break;
        switch (n->code) {
        case LVN_GETDISPINFOW: {
            LVITEMW& it = reinterpret_cast<NMLVDISPINFOW*>(l)->item;
            if ((it.mask & LVIF_TEXT) && it.iItem >= 0 && it.iItem < static_cast<int>(g_rows.size()) && it.iSubItem >= 0 && it.iSubItem < cCount)
                lstrcpynW(it.pszText, g_rows[static_cast<size_t>(it.iItem)].out.cell[it.iSubItem].text.c_str(), it.cchTextMax);
            return 0;
        }
        case LVN_ITEMCHANGED:
        case LVN_ODSTATECHANGED: ShowDetails(); return 0;
        case LVN_COLUMNCLICK: SortBy(reinterpret_cast<NMLISTVIEW*>(l)->iSubItem); return 0;
        case LVN_KEYDOWN: {
            WORD k = reinterpret_cast<NMLVKEYDOWN*>(l)->wVKey;
            const bool ctrl = GetKeyState(VK_CONTROL) < 0;
            if (k == VK_DELETE) RemoveRows(SelectedRows());
            else if (ctrl && k == 'C') CopyReport();
            else if (ctrl && k == 'A') ListView_SetItemState(g_list, -1, LVIS_SELECTED, LVIS_SELECTED);
            return 0;
        }
        case NM_CUSTOMDRAW: return ListDraw(reinterpret_cast<NMLVCUSTOMDRAW*>(l));
        default: break;
        }
        break;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(w) == g_list) { RowMenu({ GET_X_LPARAM(l), GET_Y_LPARAM(l) }); return 0; }
        break;
    case WM_COMMAND:
        if (HIWORD(w) > 1) break;                       // button clicks and accelerators only
        switch (LOWORD(w)) {
        case idCheck: StartCheck(); return 0;
        case idStop: StopAll(); SetFocus(g_names); return 0;
        case idWatch:
            g_set.watchOffline = !g_set.watchOffline;
            InvalidateRect(g_watch, nullptr, FALSE);
            ResetWatchTimer();
            SaveSettings();
            ShowSummary();
            return 0;
        case idCopy: CopyReport(); return 0;
        case idExport: ExportCsv(); return 0;
        case idTheme: ToggleTheme(); return 0;
        case idSettings:
            if (!g_setBroken) SaveSettings();
            Launch(L"notepad.exe", L"\"" + SettingsFile() + L"\"");
            return 0;
        case idAbout: AboutBox(); return 0;
        case idExit: PostMessageW(h, WM_CLOSE, 0, 0); return 0;
        default: break;
        }
        break;
    case WM_TIMER:
        if (w == timerWatch) WatchTick();
        return 0;
    case WM_APP_UPDATE:
        OnUpdate(reinterpret_cast<Update*>(l));
        return 0;
    case WM_APP_TRAY:
        if (LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == NIN_BALLOONUSERCLICK) {
            if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
            SetForegroundWindow(h);
        }
        return 0;
    case WM_CLOSE: {
        ReloadIfEdited();                               // keep edits made in Notepad
        WINDOWPLACEMENT p = {};
        p.length = sizeof p;
        if (GetWindowPlacement(h, &p)) {
            g_set.maximized = p.showCmd == SW_SHOWMAXIMIZED || (p.showCmd == SW_SHOWMINIMIZED && (p.flags & WPF_RESTORETOMAXIMIZED));
            g_set.width = MulDiv(p.rcNormalPosition.right - p.rcNormalPosition.left, 96, g_dpi);
            g_set.height = MulDiv(p.rcNormalPosition.bottom - p.rcNormalPosition.top, 96, g_dpi);
        }
        SaveSettings();
        DestroyWindow(h);
        return 0;
    }
    case WM_DESTROY:
        if (g_trayShown) {
            NOTIFYICONDATAW n = {};
            n.cbSize = sizeof n;
            n.hWnd = h;
            n.uID = 1;
            Shell_NotifyIconW(NIM_DELETE, &n);
        }
        PostQuitMessage(0);
        return 0;
    default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------------------
// Start-up
// ---------------------------------------------------------------------------

struct Options { vector<wstring> pcs, rejected; wstring search, report, error; };

static Options ParseCommandLine() {
    Options o;
    int n = 0;
    LPWSTR* a = CommandLineToArgvW(GetCommandLineW(), &n);
    wstring names;
    for (int i = 1; a && i < n; ++i) {
        wstring k = Lower(a[i]);
        if (k == L"/software" || k == L"/report" || k == L"/list") {
            if (i + 1 >= n) { o.error = k + L" needs a value after it."; break; }
            wstring v = a[++i], t;
            if (k == L"/software") o.search = v;
            else if (k == L"/report") o.report = v;
            else if (ReadFileText(v, t)) names += L" " + t;
            else o.error = L"Couldn't read " + v;
        } else if (k[0] == L'/') o.error = L"Unknown option: " + wstring(a[i]);
        else names += L" " + wstring(a[i]);
    }
    if (a) LocalFree(a);
    o.pcs = ParsePcNames(names, &o.rejected);
    return o;
}
// Exit code: 0 = every PC is ready, 1 = at least one isn't, 2 = couldn't run.
static int RunReport(const Options& o) {
    if (o.pcs.empty()) return 2;
    std::mutex m;
    std::condition_variable cv;
    vector<Facts> got(o.pcs.size());
    size_t left = o.pcs.size();
    vector<Job> jobs;
    for (size_t i = 0; i < o.pcs.size(); ++i) jobs.push_back({ static_cast<int>(i), 0, o.pcs[i], o.search });
    ThePool().Start(jobs, g_set.parallelChecks, [&](std::unique_ptr<Update> u) {
        if (!u->done) return;
        std::lock_guard<std::mutex> g(m);
        got[static_cast<size_t>(u->id)] = u->facts;
        --left;
        cv.notify_all();
    });
    {
        std::unique_lock<std::mutex> l(m);
        cv.wait(l, [&] { return left == 0; });
    }
    vector<std::pair<Facts, Outcome>> rows;
    wstring text;
    bool ready = o.rejected.empty();
    for (const Facts& f : got) {
        rows.push_back({ f, Judge(f, g_set) });
        ready = ready && rows.back().second.verdict == Verdict::Ready;
        text += (text.empty() ? L"" : L"\r\n") + DetailsText(f, rows.back().second);
    }
    for (const wstring& n : o.rejected) {
        Facts f;
        f.pc = n;
        Outcome x;
        x.cell[cPc].text = n;
        x.cell[cStatus].text = L"SKIPPED";
        x.cell[cWhy].text = L"Not a valid PC name";
        rows.push_back({ f, x });
        text += (text.empty() ? L"" : L"\r\n") + n + L": SKIPPED\r\n  Not a valid PC name\r\n";
    }
    const bool csv = o.report.size() > 4 && Lower(o.report.substr(o.report.size() - 4)) == L".csv";
    if (!WriteFileText(o.report, csv ? CsvText(rows) : text, true)) return 2;
    return ready ? 0 : 1;
}

static int RunApp(HINSTANCE inst, int show) {
    g_inst = inst;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { MessageBoxW(nullptr, L"Windows networking couldn't be started.", kAppName, MB_ICONERROR); return 2; }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    LoadSettings();
    Options o = ParseCommandLine();
    if (!o.report.empty()) return o.error.empty() ? RunReport(o) : 2;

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
    c.lpszClassName = L"PCReadyCheckWindow";
    RegisterClassExW(&c);
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int w = std::min(S(g_set.width), static_cast<int>(wa.right - wa.left)), h = std::min(S(g_set.height), static_cast<int>(wa.bottom - wa.top));
    HWND wnd = CreateWindowExW(0, c.lpszClassName, kAppName, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, w, h, nullptr, nullptr, inst, nullptr);
    if (!wnd) return 2;
    ShowWindow(wnd, g_set.maximized ? SW_SHOWMAXIMIZED : show);
    UpdateWindow(wnd);
    if (g_setBroken) SetStatus(L"PCReadyCheck.json has a typo, so default settings are in use. In paths, use \\\\ for each \\.");
    if (!o.error.empty()) SetStatus(o.error);
    SetWindowTextW(g_search, o.search.c_str());
    if (!o.pcs.empty()) {
        wstring t;
        for (const wstring& p : o.pcs) t += p + L"\r\n";
        for (const wstring& p : o.rejected) t += p + L"\r\n";      // shown, so they can be corrected
        SetWindowTextW(g_names, t.c_str());
        StartCheck();
    }
    ACCEL keys[] = { { FVIRTKEY, VK_F5, idCheck } };
    HACCEL acc = CreateAcceleratorTableW(keys, 1);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (TranslateAcceleratorW(wnd, acc, &msg) || IsDialogMessageW(wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

#ifndef PCRC_NO_MAIN
int WINAPI wWinMain(_In_ HINSTANCE inst, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int show) {
    int code = RunApp(inst, show);
    // Settings are already saved. Leave at once, even if a check is still waiting on a slow PC.
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
    return code;
}
#endif
