// ready.cpp - The Ready check page: is this PC ready for a manual software install?
//
// Checks one or many PCs for: DNS, reachability, logged-on user, free disk space, pending
// restart, uptime, installed software and MECM client health.
// It is READ-ONLY. It never starts services or changes anything on a target.
//
// How it reads a PC, always with the account the program is running under:
//   1. WMI (DCOM: port 135 plus dynamic RPC ports) - everything.
//   2. If WMI fails: port 445 (admin share, service control, Remote Registry),
//      the same port used by Robocopy to \\PC\C$ and by PsExec. Less detail.

#include "common.h"

#include <condition_variable>
#include <deque>
#include <lm.h>

namespace {

// ---------------------------------------------------------------------------
// What we learn about a PC, and what we conclude from it
// ---------------------------------------------------------------------------

struct Software { wstring name, version, publisher; };
struct Facts : Net {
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
Tone VerdictTone(Verdict v) {
    switch (v) {
    case Verdict::Ready: return Tone::Good;
    case Verdict::Check: return Tone::Warn;
    case Verdict::NotReady: case Verdict::NoAccess: return Tone::Bad;
    default: return Tone::Muted;
    }
}
wstring UptimeText(long long sec) {
    long long d = sec / 86400, h = sec / 3600 % 24, m = sec / 60 % 60;
    if (d) return std::to_wstring(d) + L"d " + std::to_wstring(h) + L"h";
    return std::to_wstring(h) + L"h " + std::to_wstring(m) + L"m";
}
wstring SoftwareLabel(const Software& s) {
    if (s.version.empty() || s.name.find(s.version) != wstring::npos) return s.name;
    return s.name + L" (" + s.version + L")";
}

// Pure logic: turns facts into a verdict. No network calls here.
Outcome Judge(const Facts& f, const Settings& set) {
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
    else if (f.freeBytes < static_cast<U64>(set.ready.minFreeGB) * 1073741824ull) {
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
        bool lots = f.uptimeSec > static_cast<long long>(set.ready.maxUptimeDays) * 86400;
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

wstring SvcText(Svc s) {
    return s == Svc::Running ? L"running" : s == Svc::Stopped ? L"not running" : s == Svc::Missing ? L"not installed" : L"unknown";
}
// Plain-text report for one PC: used by the details pane, Copy and /report.
wstring DetailsText(const Facts& f, const Outcome& o) {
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
wstring CsvText(const vector<std::pair<Facts, Outcome>>& rows) {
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
bool HasWord(const wstring& text, const wstring& word, bool number) {
    auto digit = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
    for (size_t at = text.find(word); at != wstring::npos; at = text.find(word, at + 1)) {
        if (!number) return true;
        const size_t end = at + word.size();
        const bool startOk = at == 0 || !(digit(text[at - 1]) || (text[at - 1] == L'.' && at > 1 && digit(text[at - 2])));
        if (startOk && (end >= text.size() || !digit(text[end]))) return true;
    }
    return false;
}
void MatchSoftware(const vector<Software>& all, const wstring& search, vector<Software>& exact, vector<Software>& related) {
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
// The individual checks
// ---------------------------------------------------------------------------

void CheckRegistry(RegSource& reg, Facts& f, ULONGLONG deadline) {
    f.windows = ReadWindows(reg);
    f.reboot = PendingRestart(reg, f.rebootWhy);
    const wstring win = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion";
    vector<wstring> none;
    f.installerBusy = reg.Keys(hMachine, win + L"\\Installer\\InProgress", none) == 0;
    ReadClient(reg, f.ccmVersion, f.siteCode);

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
        DWORD e = reg.Keys(roots[i].first, roots[i].second, keys);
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

HRESULT CheckByWmi(Facts& f, const std::function<void(const wchar_t*)>& step) {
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
            const wstring domain = PropText(out.Get(), L"Domain"), user = PropText(out.Get(), L"User");
            if (!user.empty()) f.user = (domain.empty() ? L"" : domain + L"\\") + user;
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
                if (PropText(out.Get(), L"RebootPending") == L"true" || PropText(out.Get(), L"IsHardRebootPending") == L"true") { f.reboot = Tri::Yes; f.rebootWhy += (f.rebootWhy.empty() ? L"" : L", ") + wstring(L"MECM"); }
            }
        }
    }
    return S_OK;
}

void CheckByPort445(Facts& f, const std::function<void(const wchar_t*)>& step) {
    step(L"WMI failed, trying port 445...");
    const wstring host = L"\\\\" + f.pc;
    vector<wchar_t> hostBuf(host.c_str(), host.c_str() + host.size() + 1);
    f.actualName = RealName(f.pc);
    if (!f.actualName.empty() && !NoNameCheck(f.pc) && !SamePc(f.actualName, f.pc)) { f.route = L"Port 445"; return; }
    ULARGE_INTEGER avail = {}, total = {}, unused = {};
    if (!GetDiskFreeSpaceExW((host + L"\\C$\\").c_str(), &avail, &total, &unused)) {
        f.smbError = LastError();
        return;
    }
    f.route = L"Port 445 (admin share, services, Remote Registry)";
    f.diskKnown = true;
    f.freeBytes = avail.QuadPart;
    f.totalBytes = total.QuadPart;

    if (SC_HANDLE scm = OpenServices(f.pc)) {
        f.ccmExec = ReadService(scm, L"CcmExec").state;
        f.remoteCtl = ReadService(scm, L"CmRcService").state;
        CloseServiceHandle(scm);
    }
    // Uptime. This counter restarts at zero every 49.7 days.
    LPBYTE buf = nullptr;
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

Facts CheckPc(const wstring& pc, const wstring& search, const std::function<void(const wchar_t*)>& step) {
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
Pool& ThePool() { static Pool* p = new Pool; return *p; }      // never destroyed: workers may outlive the window

// ---------------------------------------------------------------------------
// The page
// ---------------------------------------------------------------------------

struct Row {
    int id = 0;
    int run = 0;                    // which check the row is waiting for
    bool busy = false, quiet = false;
    bool have = false;              // facts and outcome are filled in
    Facts facts;
    Outcome out;
};

enum { idNames = 100, idSearch, idCheck, idStop, idWatch, idList, idDetails, idCopy, idExport, idmRecheck = 200, idmCopyReport, idmRemove };
enum { WM_APP_UPDATE = WM_APP + 1 };
enum { timerWatch = 1 };

HWND g_wnd, g_names, g_search, g_check, g_stop, g_watch, g_list, g_details, g_copy, g_export;
vector<Row> g_rows;
int g_nextId = 1, g_nextRun = 1;
wstring g_notice;                   // shown after the summary until the next check
int g_sortCol = -1;
bool g_sortDown = false;

const Column kCols[cCount] = { { L"PC", 130, false }, { L"Status", 100, false }, { L"Why", 290, false }, { L"Logged-on user", 165, false }, { L"Free on C:", 85, false }, { L"Restart", 75, false },
    { L"Uptime", 75, false }, { L"Software", 190, false }, { L"MECM client", 150, false }, { L"Windows", 215, false }, { L"IP address", 115, false } };

void SetStatus(const wstring& s) { PageStatus(pgReady, s); }
int BusyCount() {
    return static_cast<int>(std::count_if(g_rows.begin(), g_rows.end(), [](const Row& r) { return r.busy; }));
}
bool Absent(const Row& r) { return r.have && (r.out.verdict == Verdict::Offline || r.out.verdict == Verdict::NoDns); }
void ShowSummary() {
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
    if (g_set.ready.watchOffline && n[3]) s += L"   (watching offline PCs every " + std::to_wstring(g_set.ready.watchMinutes) + L" min)";
    SetStatus((s.empty() ? wstring(L"Paste PC names on the left, then press Check (F5).") : s) + g_notice);
    PageBusy(pgReady, busy > 0);
    const bool results = std::any_of(g_rows.begin(), g_rows.end(), [](const Row& r) { return r.have; });
    Enable(g_stop, busy > 0, g_list);
    Enable(g_copy, results, g_list);
    Enable(g_export, results, g_list);
}
wstring ReportText(const vector<int>& idx) {
    wstring t;
    for (int i : idx) {
        const Row& r = g_rows[static_cast<size_t>(i)];
        if (!r.have) continue;
        if (!t.empty()) t += L"\r\n";
        t += DetailsText(r.facts, r.out);
    }
    return t;
}
void ShowDetails() {
    vector<int> sel = SelectedRows(g_list, g_rows.size());
    if (sel.empty() && g_rows.size() == 1) sel.push_back(0);
    wstring t = ReportText(sel);
    if (t.empty()) t = g_rows.empty() ? L"" : L"Select a PC above to see its details.";
    if (WindowText(g_details) != t) SetWindowTextW(g_details, t.c_str());
}
void RedrawList() { InvalidateRect(g_list, nullptr, TRUE); }
void RefreshRow(int i) { ListView_RedrawItems(g_list, i, i); }

void PostUpdate(std::unique_ptr<Update> u) {
    if (PostMessageW(g_wnd, WM_APP_UPDATE, 0, reinterpret_cast<LPARAM>(u.get()))) (void)u.release();
}
void Enqueue(const vector<int>& idx, bool quiet) {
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
    if (!jobs.empty()) ThePool().Start(jobs, g_set.ready.parallelChecks, PostUpdate);
    ShowSummary();
    ShowDetails();
}
void StartCheck() {
    vector<wstring> rejected;
    const vector<wstring> names = ParsePcNames(WindowText(g_names), &rejected);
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
    SetSortArrow(g_list, -1, false);
    ClearSelection(g_list);
    ListView_SetItemCountEx(g_list, static_cast<int>(g_rows.size()), 0);
    vector<int> all;
    for (int i = 0; i < static_cast<int>(g_rows.size()); ++i) all.push_back(i);
    Enqueue(all, false);
    RedrawList();
}
void StopAll() {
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
void OnUpdate(Update* raw) {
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
        if (wasAbsent && !Absent(r)) Notify(pgReady, r.facts.pc + L" is online", wstring(VerdictText(r.out.verdict)) + L": " + r.out.cell[cWhy].text);
        return;
    }
}
void WatchTick() {
    if (!g_set.ready.watchOffline) return;
    vector<int> idx;
    for (int i = 0; i < static_cast<int>(g_rows.size()); ++i)
        if (!g_rows[static_cast<size_t>(i)].busy && Absent(g_rows[static_cast<size_t>(i)])) idx.push_back(i);
    if (!idx.empty()) Enqueue(idx, true);
}
void ResetWatchTimer() {
    KillTimer(g_wnd, timerWatch);
    if (g_set.ready.watchOffline) SetTimer(g_wnd, timerWatch, static_cast<UINT>(g_set.ready.watchMinutes) * 60000u, nullptr);
}
void SortBy(int col) {
    g_sortDown = g_sortCol == col && !g_sortDown;
    g_sortCol = col;
    vector<int> selIds;
    for (int i : SelectedRows(g_list, g_rows.size())) selIds.push_back(g_rows[static_cast<size_t>(i)].id);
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
    ClearSelection(g_list);
    for (int i = 0; i < static_cast<int>(g_rows.size()); ++i)
        if (std::find(selIds.begin(), selIds.end(), g_rows[static_cast<size_t>(i)].id) != selIds.end()) ListView_SetItemState(g_list, i, LVIS_SELECTED, LVIS_SELECTED);
    SetSortArrow(g_list, col, g_sortDown);
    RedrawList();
}
void CopyReport() {
    vector<int> idx = SelectedRows(g_list, g_rows.size());
    if (idx.empty()) for (int i = 0; i < static_cast<int>(g_rows.size()); ++i) idx.push_back(i);
    idx.erase(std::remove_if(idx.begin(), idx.end(), [](int i) { return !g_rows[static_cast<size_t>(i)].have; }), idx.end());
    if (!idx.empty() && CopyText(ReportText(idx))) SetStatus(L"Copied the report for " + CountText(idx.size(), L"PC") + L".");
    else SetStatus(L"Nothing was copied.");
}
void ExportCsv() {
    wstring file;
    if (!SaveAs(L"CSV file (*.csv)\0*.csv\0", L"csv", L"PCReadyCheck.csv", file)) return;
    vector<std::pair<Facts, Outcome>> rows;
    for (const Row& r : g_rows) if (r.have) rows.push_back({ r.facts, r.out });
    SetStatus(WriteText(file, CsvText(rows), CREATE_ALWAYS, true) ? L"Saved " + file : L"Couldn't save " + file + L": " + LastError());
}
void RemoveRows(const vector<int>& sel) {
    if (sel.empty()) return;
    vector<wstring> gone;
    for (size_t k = sel.size(); k-- > 0;) { gone.push_back(g_rows[static_cast<size_t>(sel[k])].facts.pc); g_rows.erase(g_rows.begin() + sel[k]); }
    wstring t;                          // keep names that were typed but not checked yet
    for (const wstring& n : ParsePcNames(WindowText(g_names)))
        if (std::find(gone.begin(), gone.end(), n) == gone.end()) t += n + L"\r\n";
    SetWindowTextW(g_names, t.c_str());
    ClearSelection(g_list);
    ListView_SetItemCountEx(g_list, static_cast<int>(g_rows.size()), 0);
    RedrawList();
    ShowSummary();
    ShowDetails();
}
void RowMenu(POINT pt) {
    vector<int> sel = SelectedRows(g_list, g_rows.size());
    if (sel.empty()) return;
    pt = MenuPoint(g_list, sel[0], pt);
    vector<wstring> pcs;
    for (int i : sel) pcs.push_back(g_rows[static_cast<size_t>(i)].facts.pc);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, idmRecheck, L"Check again");
    AppendMenuW(m, MF_STRING, idmCopyReport, L"Copy report\tCtrl+C");
    AppendMenuW(m, MF_STRING, idmRemove, L"Remove from list\tDel");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendPcMenu(m, pcs, pgReady);
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (PcMenuCommand(cmd, pcs)) return;
    sel = SelectedRows(g_list, g_rows.size());          // results may have arrived while the menu was open
    if (sel.empty()) return;
    switch (cmd) {
    case idmRecheck: Enqueue(sel, false); break;
    case idmCopyReport: CopyReport(); break;
    case idmRemove: RemoveRows(sel); break;
    default: break;
    }
}

void Layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    const int w = rc.right, pad = S(12), left = S(210), gap = S(6), btn = S(30), lab = S(20), x2 = pad + left + pad, bottom = rc.bottom - pad, half = (left - gap) / 2;
    Placer put;
    int y = bottom - btn;
    put(g_copy, pad, y, half, btn);
    put(g_export, pad + half + gap, y, left - half - gap, btn);
    y -= S(12) + S(24);
    put(g_watch, pad, y, left, S(24));
    y -= S(8) + S(34);
    put(g_check, pad, y, left - S(76), S(34));
    put(g_stop, pad + left - S(70), y, S(70), S(34));
    y -= S(12) + S(26);
    put(g_search, pad, y, left, S(26));
    y -= lab + S(10);
    put(g_names, pad, pad + lab, left, y - pad - lab);
    const int details = std::max(S(120), (bottom - pad) * 36 / 100);
    put(g_list, x2, pad, w - x2 - pad, bottom - details - S(8) - pad);
    put(g_details, x2, bottom - details, w - x2 - pad, details);
    InvalidateRect(g_wnd, nullptr, TRUE);
}
void Look(int oldDpi) {
    SendMessageW(g_details, WM_SETFONT, reinterpret_cast<WPARAM>(g_mono), FALSE);
    SendMessageW(g_details, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(6), S(6)));
    ScaleColumns(g_list, oldDpi);
    ThemeList(g_list);
    for (HWND c : { g_names, g_details }) ThemeScroll(c);
}
void SettingsChanged() {
    for (Row& r : g_rows) if (r.have) r.out = Judge(r.facts, g_set);
    SetChecked(g_watch, g_set.ready.watchOffline);
    ResetWatchTimer();
    ShowSummary();
    ShowDetails();
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        g_wnd = h;
        g_names    = MakeControl(h, L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL, idNames);
        g_search   = MakeControl(h, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, idSearch);
        g_check    = MakeButton(h, L"Check  (F5)", idCheck, btPrimary);
        g_stop     = MakeButton(h, L"Stop", idStop);
        g_watch    = MakeButton(h, L"Watch for offline PCs", idWatch, btCheck);
        g_copy     = MakeButton(h, L"Copy report", idCopy);
        g_export   = MakeButton(h, L"Save CSV", idExport);
        g_list     = MakeList(h, L"PCs", WS_BORDER, idList, kCols, cCount);
        g_details  = MakeControl(h, L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, idDetails);
        SendMessageW(g_names, EM_SETLIMITTEXT, 1024 * 1024, 0);
        ListView_SetExtendedListViewStyleEx(g_list, LVS_EX_HEADERDRAGDROP, LVS_EX_HEADERDRAGDROP);
        SetUpEdit(g_names);
        SetUpEdit(g_search, idCheck);
        SetUpEdit(g_details);
        g_page[pgReady].lastFocus = g_names;
        SettingsChanged();
        return 0;
    case WM_SIZE: Layout(); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        HGDIOBJ old = SelectObject(dc, g_font);
        for (HWND c : { g_names, g_search }) {
            const RECT e = InParent(c);
            DrawTextIn(dc, c == g_names ? L"PC names" : L"Software to look for (optional)", { e.left, e.top - S(20), e.right, e.top - S(2) }, T().text);
        }
        SelectObject(dc, old);
        EndPaint(h, &ps);
        return 0;
    }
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
            const WORD k = reinterpret_cast<NMLVKEYDOWN*>(l)->wVKey;
            const bool ctrl = GetKeyState(VK_CONTROL) < 0;
            if (k == VK_DELETE) RemoveRows(SelectedRows(g_list, g_rows.size()));
            else if (ctrl && k == 'C') CopyReport();
            else if (ctrl && k == 'A') ListView_SetItemState(g_list, -1, LVIS_SELECTED, LVIS_SELECTED);
            return 0;
        }
        case NM_CUSTOMDRAW:
            return DrawListRow(reinterpret_cast<NMLVCUSTOMDRAW*>(l), g_rows.size(), [](size_t row, int col, bool& bold) {
                bold = col <= cStatus;
                return col >= 0 && col < cCount ? g_rows[row].out.cell[col].tone : Tone::Plain;
            });
        default: break;
        }
        break;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(w) == g_list) { RowMenu({ GET_X_LPARAM(l), GET_Y_LPARAM(l) }); return 0; }
        break;
    case WM_COMMAND:
        if (LOWORD(w) == idWatch && (HIWORD(w) == BN_CLICKED || HIWORD(w) == BN_DOUBLECLICKED)) {
            g_set.ready.watchOffline = !g_set.ready.watchOffline;
            SetChecked(g_watch, g_set.ready.watchOffline);
            ResetWatchTimer();
            SaveSettings();
            ShowSummary();
            return 0;
        }
        if (HIWORD(w) > 1) break;                       // button clicks and shortcuts only
        switch (LOWORD(w)) {
        case idCheck: StartCheck(); return 0;
        case idStop: StopAll(); SetFocus(g_names); return 0;
        case idCopy: CopyReport(); return 0;
        case idExport: ExportCsv(); return 0;
        default: break;
        }
        break;
    case WM_TIMER:
        if (w == timerWatch) WatchTick();
        return 0;
    case WM_APP_UPDATE: OnUpdate(reinterpret_cast<Update*>(l)); return 0;
    default: break;
    }
    LRESULT r = 0;
    return PageMessage(pgReady, h, m, w, l, r) ? r : DefWindowProcW(h, m, w, l);
}
HWND Create(HWND parent) { return MakePageWindow(parent, L"PCToolkitReady", WndProc); }
bool Key(MSG& m) {
    if (m.message != WM_KEYDOWN || m.wParam != VK_F5) return false;
    StartCheck();
    return true;
}
}

const Page kReady = { L"Ready check", IDI_READY, Create, Look, SettingsChanged, Key, nullptr, nullptr, nullptr, nullptr, nullptr, wstring(), false };

void ReadyOpen(const vector<wstring>& pcs, const wstring& software, const vector<wstring>& rejected) {
    ShowPage(pgReady);
    if (!software.empty()) SetWindowTextW(g_search, software.c_str());
    if (pcs.empty() && rejected.empty()) return;
    wstring t;
    for (const wstring& p : pcs) t += p + L"\r\n";
    for (const wstring& p : rejected) t += p + L"\r\n";         // shown, so they can be corrected
    SetWindowTextW(g_names, t.c_str());
    if (!pcs.empty()) StartCheck();
}

// Exit code: 0 = every PC is ready, 1 = at least one isn't, 2 = couldn't run.
int ReadyReport(const vector<wstring>& pcs, const vector<wstring>& rejected, const wstring& software, const wstring& file) {
    std::mutex m;
    std::condition_variable cv;
    vector<Facts> got(pcs.size());
    size_t left = pcs.size();
    vector<Job> jobs;
    for (size_t i = 0; i < pcs.size(); ++i) jobs.push_back({ static_cast<int>(i), 0, pcs[i], software });
    ThePool().Start(jobs, g_set.ready.parallelChecks, [&](std::unique_ptr<Update> u) {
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
    bool ready = rejected.empty();
    for (const Facts& f : got) {
        rows.push_back({ f, Judge(f, g_set) });
        ready = ready && rows.back().second.verdict == Verdict::Ready;
        text += (text.empty() ? L"" : L"\r\n") + DetailsText(f, rows.back().second);
    }
    for (const wstring& n : rejected) {
        Facts f;
        f.pc = n;
        Outcome x;
        x.cell[cPc].text = n;
        x.cell[cStatus].text = L"SKIPPED";
        x.cell[cWhy].text = L"Not a valid PC name";
        rows.push_back({ f, x });
        text += (text.empty() ? L"" : L"\r\n") + n + L": SKIPPED\r\n  Not a valid PC name\r\n";
    }
    if (!WriteText(file, EndsWith(file, L".csv") ? CsvText(rows) : text, CREATE_ALWAYS, true)) return 2;
    return ready ? 0 : 1;
}
