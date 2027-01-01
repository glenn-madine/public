// doctor.cpp - The Client doctor page: examines the MECM (SCCM/ConfigMgr) client on a PC and helps repair it.
//
// Examining is read-only. A fix only runs after you confirm it, and only on the
// PC that was just examined. Everything done is added to History.log.
//
// How it connects, always with the account it is running under:
//   - WMI (port 135 plus dynamic RPC ports): most checks, and running repairs.
//   - Port 445: services, the client's log files, and command output.
//   - PsExec, if you have it: runs repairs when WMI itself is broken.

#include "cmlog.h"

namespace {

// ---------------------------------------------------------------------------
// What an examination finds
// ---------------------------------------------------------------------------

enum { sCcmExec, sWinmgmt, sBits, sUpdate, sRemote, sCount };
static const wchar_t* const kSvcName[sCount]  = { L"CcmExec", L"Winmgmt", L"BITS", L"wuauserv", L"CmRcService" };
static const wchar_t* const kSvcLabel[sCount] = { L"MECM client (CcmExec)", L"WMI (Winmgmt)", L"BITS", L"Windows Update", L"MECM Remote Control" };

struct LogError { wstring when, log, path, component, text; int count = 1; };
enum class WmiState { Unknown, Ok, Blocked, Denied, Broken };

struct Facts : Net {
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
    wstring rebootWhy;
    wstring busy;                           // something that must not be interrupted
    wstring ccmDir = L"C:\\Windows\\CCM", logDir = L"C:\\Windows\\CCM\\Logs";      // as the PC itself sees them
    wstring setupResult;                    // last line of interest in ccmsetup.log
    vector<LogError> errors;
    wstring logProblem;
    SYSTEMTIME when = {};

    bool WrongPc() const { return !actualName.empty() && !NoNameCheck(pc) && !SamePc(actualName, pc); }
    bool Readable() const { return online && !WrongPc() && (wmi == WmiState::Ok || share); }
};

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
wstring AgoText(long long sec) {
    if (sec < 0) sec = 0;
    if (sec < 5400) return std::to_wstring(sec / 60) + L" min ago";
    if (sec < 172800) return std::to_wstring(sec / 3600) + L" hours ago";
    return std::to_wstring(sec / 86400) + L" days ago";
}
bool ServicesNeedStart(const Facts& f) {
    return f.svc[sCcmExec].state == Svc::Stopped || f.svc[sWinmgmt].state == Svc::Stopped || (f.svc[sRemote].state == Svc::Stopped && !f.svc[sRemote].disabled);
}

struct Diagnosis {
    wstring headline;
    Tone tone = Tone::Muted;
    vector<Finding> findings;
    vector<Fix> suggested;                  // in the order to try them
};
// Pure logic: no network calls here. 'repository' is the result of the last WMI repository check, if any.
Diagnosis Diagnose(const Facts& f, Tri repository, const Settings& set) {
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
        const bool low = f.freeBytes < static_cast<U64>(set.doctor.minFreeGB) * 1073741824ull;
        add(L"Free on C", GbText(f.freeBytes), low ? Tone::Bad : Tone::Good, low ? L"Too little space can stop downloads and damage WMI. Free some space first." : L"");
        attention = attention || low;
    }
    if (f.clockKnown) {
        const long long off = f.clockSec < 0 ? -f.clockSec : f.clockSec;
        add(L"Clock", off < 60 ? wstring(L"Correct") : std::to_wstring(off / 60) + L" min " + (f.clockSec > 0 ? L"ahead" : L"behind"), off > 300 ? Tone::Bad : Tone::Good,
            off > 300 ? L"More than 5 minutes off breaks sign-in and secure connections to the site servers." : L"");
        attention = attention || off > 300;
    }
    if (f.reboot == Tri::Yes) { add(L"Restart", L"Pending", Tone::Warn, L"Restart the PC before trying the stronger fixes. Waiting: " + f.rebootWhy + L"."); attention = true; }
    else if (f.reboot == Tri::Maybe) add(L"Restart", L"May be pending", Tone::Plain, L"Some " + f.rebootWhy + L".");
    else if (f.reboot == Tri::No) add(L"Restart", L"Not pending", Tone::Good);

    if (!f.busy.empty()) d.suggested.clear();
    else std::sort(d.suggested.begin(), d.suggested.end());
    if (broken) return done(L"CLIENT PROBLEM", Tone::Bad);
    if (attention) return done(L"NEEDS A LOOK", Tone::Warn);
    return done(L"HEALTHY", Tone::Good);
}

// Whether a fix may run at all. Returns blank, or the reason it can't.
wstring WhyNot(Fix x, const Facts& f, Tri repository, bool psexec, const Settings& set) {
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
        if (set.doctor.reinstallCommand.empty()) return L"Set reinstallCommand in Settings first. Your MECM team can give you the right command.";
        if (set.doctor.reinstallCommand.find(L"{SITE}") != wstring::npos && f.site.empty()) return L"The site code isn't known, so {SITE} can't be filled in.";
        return runner ? L"" : noRunner;
    default: return L"Unknown fix.";
    }
}
wstring ReinstallCommand(const Settings& set, const wstring& site) {
    wstring c = set.doctor.reinstallCommand;
    for (size_t at; (at = c.find(L"{SITE}")) != wstring::npos;) c.replace(at, 6, site);
    return c;
}

// ---------------------------------------------------------------------------
// Client logs
// ---------------------------------------------------------------------------

struct LogLine { wstring when, component, text; int type = 0; };

vector<LogLine> ParseLog(const wstring& s) {
    vector<LogLine> out;
    ScanCcm(s, true, [&](CcmRecord& r) {
        LogLine l;
        l.text = Trim(r.text);
        l.component = r.component;
        l.type = r.type;
        const size_t d1 = r.date.find(L'-'), d2 = d1 == wstring::npos ? d1 : r.date.find(L'-', d1 + 1);
        if (d2 != wstring::npos && r.time.size() >= 8) {
            wchar_t b[48];
            swprintf(b, 48, L"%04d-%02d-%02d ", _wtoi(r.date.substr(d2 + 1).c_str()), _wtoi(r.date.c_str()), _wtoi(r.date.substr(d1 + 1).c_str()));
            l.when = b + r.time.substr(0, 8);
        }
        out.push_back(l);
    });
    return out;
}
// Keeps errors since 'since' (yyyy-mm-dd), newest first, with repeats counted.
void CollectErrors(const vector<LogLine>& lines, const wstring& log, const wstring& path, const wstring& since, vector<LogError>& out) {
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
wstring SetupLog() { return L"C:\\Windows\\ccmsetup\\Logs\\ccmsetup.log"; }

// What ccmsetup.log says about how setup ended. 'code' is its return code, or -1 if it hasn't ended.
wstring SetupEnding(const vector<LogLine>& lines, int& code) {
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
// Examining a PC (read-only)
// ---------------------------------------------------------------------------

typedef std::function<void(const wstring&)> Step;

WmiState ClassifyWmi(HRESULT hr) {
    switch (static_cast<DWORD>(hr)) {
    case 0: return WmiState::Ok;
    case 0x80070005: case 0x80041003: case 0x8007052E: case 0x80090322: case 0x80070574: return WmiState::Denied;
    case 0x800706BA: case 0x800706BB: case 0x800706BE: case 0x800706BF: case 0x80070035: case 0x800705B4: case 0x80010108: return WmiState::Blocked;
    default: return WmiState::Broken;                       // it answered, but it doesn't work
    }
}
bool LocalPath(const wstring& s) { return s.size() > 3 && iswalpha(s[0]) && s[1] == L':' && s[2] == L'\\' && s.find_first_of(L"\"<>|*?\r\n") == wstring::npos; }
// Something that a repair must not interrupt.
wstring FindBusy(Wmi& w) {
    vector<WmiRow> rows;
    if (FAILED(w.Query(L"SELECT Name FROM Win32_Process WHERE Name='ccmsetup.exe' OR Name='ccmrepair.exe' OR Name='TSManager.exe' OR Name='SetupHost.exe'", { L"Name" }, rows)) || rows.empty()) return wstring();
    const wstring n = Lower(rows[0][0]);
    return n == L"ccmsetup.exe" ? L"MECM client setup is running" : n == L"ccmrepair.exe" ? L"A client repair is running" : n == L"tsmanager.exe" ? L"A task sequence is running" : L"A Windows upgrade is running";
}

void ExamineWmi(Facts& f, const Step& step) {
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
        if (there) { f.clockKnown = true; f.clockSec = there - NowSeconds(); }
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
    f.windows = ReadWindows(reg);
    wstring s;
    step(L"Reading the client...");
    if (reg.Text(hMachine, L"SOFTWARE\\Microsoft\\SMS\\Client\\Configuration\\Client Properties", L"Local SMS Path", s) == 0 && LocalPath(s)) {
        while (s.size() > 3 && s.back() == L'\\') s.pop_back();
        f.ccmDir = s;
        f.logDir = s + L"\\Logs";
    }
    if (reg.Text(hMachine, L"SOFTWARE\\Microsoft\\CCM\\Logging\\@Global", L"LogDirectory", s) == 0 && LocalPath(s)) f.logDir = s;
    ReadClient(reg, f.version, f.site);
    if (f.site.size() != 3 || std::any_of(f.site.begin(), f.site.end(), [](wchar_t c) { return c > 127 || !iswalnum(c); })) f.site.clear();    // it ends up in a command
    s.clear();
    if (reg.Text(hMachine, L"SOFTWARE\\Microsoft\\CCM\\CcmExec", L"ProvisioningMode", s) == 0) f.provisioning = Lower(Trim(s)) == L"true" ? Tri::Yes : Tri::No;
    f.reboot = PendingRestart(reg, f.rebootWhy);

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
        if (at) { f.heartbeatKnown = true; f.heartbeatSec = NowSeconds() + f.clockSec - at; }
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

void ExamineFiles(Facts& f, int logDays, const Step& step) {
    step(L"Reading the client's logs...");
    const DWORD a = Attributes(FromHere(f.pc, L"C:\\Windows"));
    if (a == INVALID_FILE_ATTRIBUTES) { f.shareError = LastError(); f.logProblem = f.shareError; return; }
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
    u.QuadPart -= static_cast<ULONGLONG>(logDays) * 864000000000ull;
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

Facts Examine(const wstring& pc, int logDays, const Step& step) {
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
            ExamineFiles(f, logDays, step);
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

struct Ran { bool started = false; bool finished = false; bool haveCode = false; DWORD code = 0; wstring output, error; };

// Runs a program here, hidden, and collects what it prints.
Ran RunHere(const wstring& commandLine, DWORD timeoutMs, const std::atomic<bool>& stop) {
    Ran r;
    SECURITY_ATTRIBUTES sa = { sizeof sa, nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) { r.error = LastError(); return r; }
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
    if (!ok) r.error = LastError();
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
bool ProcessThere(Wmi& w, const wstring& pid, bool& gone) {
    vector<WmiRow> rows;
    if (FAILED(w.Query((L"SELECT ProcessId FROM Win32_Process WHERE ProcessId=" + pid).c_str(), { L"ProcessId" }, rows))) return false;
    gone = rows.empty();
    return true;
}
// Runs a command on the PC and waits for it: through WMI, or PsExec when WMI is down.
// 'wantOutput' is only used with fixed commands, never with text from the settings file.
Ran RunThere(const Facts& f, const wstring& psexec, const wstring& command, bool wantOutput, DWORD timeoutMs, const std::atomic<bool>& stop) {
    Ran r;
    if (f.wmi != WmiState::Ok) {
        const wstring ps = FindPsExec(psexec);
        if (ps.empty()) { r.error = L"PsExec wasn't found."; return r; }
        // Without this PsExec would wait, unseen, for someone to accept its license.
        if (!PsExecAccepted()) { r.error = L"PsExec hasn't been used on this account yet. Run " + ps + L" once, accept its license, then try again."; return r; }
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
        there = TempFileOnPc();
        full = L"C:\\Windows\\System32\\cmd.exe /v:on /c \"" + command + L" > " + there + L" 2>&1 & echo EXIT=!errorlevel!>> " + there + L"\"";
    }
    wstring pid;
    if (!StartOnPc(w, full, pid, r.error)) return r;
    r.started = true;
    const ULONGLONG end = GetTickCount64() + timeoutMs;
    int misses = 0;
    while (GetTickCount64() < end && !stop) {
        Sleep(1000);
        bool gone = false;
        if (!ProcessThere(w, pid, gone)) { if (++misses > 5) { r.error = L"Lost the connection while waiting."; break; } continue; }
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
Tri RepositoryState(const wstring& output) {
    const wstring l = Lower(output);
    if (l.find(L"inconsistent") != wstring::npos || l.find(L"not consistent") != wstring::npos) return Tri::No;
    if (l.find(L"is consistent") != wstring::npos) return Tri::Yes;
    return Tri::Unknown;
}

bool WaitService(SC_HANDLE s, DWORD want, DWORD timeoutMs, const std::atomic<bool>& stop) {
    const ULONGLONG end = GetTickCount64() + timeoutMs;
    SERVICE_STATUS st = {};
    while (QueryServiceStatus(s, &st)) {
        if (st.dwCurrentState == want) return true;
        if (GetTickCount64() > end || stop) return false;
        Sleep(500);
    }
    return false;
}
wstring StartOne(SC_HANDLE scm, int which, bool enable, const std::atomic<bool>& stop, bool& ok) {
    SC_HANDLE s = OpenServiceW(scm, kSvcName[which], SERVICE_START | SERVICE_QUERY_STATUS | (enable ? SERVICE_CHANGE_CONFIG : 0));
    ok = false;
    if (!s) return wstring(kSvcLabel[which]) + L": " + LastError();
    wstring r;
    if (enable) {
        if (!ChangeServiceConfigW(s, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr)) {
            r = wstring(kSvcLabel[which]) + L": couldn't be enabled. " + LastError();
            CloseServiceHandle(s);
            return r;
        }
        if (which == sCcmExec) { SERVICE_DELAYED_AUTO_START_INFO d = { TRUE }; ChangeServiceConfig2W(s, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &d); }
        r = L"set to start automatically and ";
    }
    if (!StartServiceW(s, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) r = wstring(kSvcLabel[which]) + L": couldn't be started. " + LastError();
    else {
        ok = WaitService(s, SERVICE_RUNNING, 60000, stop);
        r = wstring(kSvcLabel[which]) + L": " + r + (ok ? L"started" : L"told to start, but it wasn't running after a minute");
    }
    CloseServiceHandle(s);
    return r;
}
bool Trigger(Wmi& c, const wchar_t* id) {
    Com<IWbemClassObject> out;
    return SUCCEEDED(c.Call(L"SMS_Client", L"SMS_Client", L"TriggerSchedule", [&](IWbemClassObject* in) {
        PutText(in, L"sScheduleID", id);
    }, out));
}

// Follows ccmsetup.log until setup ends. ccmsetup can log "exiting with return code 0" when it hands
// over to its own service, so that line only counts once no ccmsetup process is left. Without WMI,
// it counts once the log has been quiet for a minute.
Outcome WatchSetup(const Facts& f, long long from, const Step& step, const std::atomic<bool>& stop) {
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

Outcome DoFix(Fix x, const Facts& f, const Settings& set, const Step& step, const std::atomic<bool>& stop) {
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
        Ran r = RunThere(f, set.psexecPath, cmd, false, minutes * 60000, stop);
        if (!r.started) o.text = L"Couldn't run it. " + r.error;
        else if (!r.finished) o.text = r.error.empty() ? wstring(sent) : r.error + L" The command may still be running on the PC.";
        else { o.ok = !r.haveCode || r.code == 0; o.text = !r.haveCode ? wstring(L"Finished.") : r.code == 0 ? wstring(L"Finished without errors.") : L"Ended with code " + std::to_wstring(r.code) + L"."; }
    };
    switch (x) {
    case fxStart: {
        SC_HANDLE scm = OpenServices(f.pc);
        if (!scm) { o.text = L"Couldn't reach the services. " + LastError(); break; }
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
        if (!s) o.text = L"Couldn't reach the service. " + LastError();
        else {
            step(L"Stopping the client service. This can take a minute or two...");
            SERVICE_STATUS st = {};
            if (!ControlService(s, SERVICE_CONTROL_STOP, &st) && GetLastError() != ERROR_SERVICE_NOT_ACTIVE) o.text = L"Couldn't stop the service. " + LastError();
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
        const Ran r = RunThere(f, set.psexecPath, x == fxWmiCheck ? L"C:\\Windows\\System32\\wbem\\winmgmt.exe /verifyrepository" : L"C:\\Windows\\System32\\wbem\\winmgmt.exe /salvagerepository", true, 10 * 60000, stop);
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
        const Ran r = RunThere(f, set.psexecPath, ReinstallCommand(set, f.site), false, f.wmi == WmiState::Ok ? 0 : 30000, stop);     // its log is followed instead
        if (!r.started) { o.text = L"Couldn't run it. " + r.error; break; }
        if (!f.share) { o.text = L"Setup was started, but its log can't be read from here. Examine the PC again in about 10 minutes."; o.ok = true; break; }
        o = WatchSetup(f, from, step, stop);
        break;
    }
    default: o.text = L"Unknown fix."; break;
    }
    return o;
}

wstring ReportText(const Facts& f, const Diagnosis& d, const wstring& doneHere) {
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
// The page
// ---------------------------------------------------------------------------

enum { idPc = 100, idExamine, idStop, idFindings, idErrors, idDone, idCopy, idLogs, idMore, idFix = 200 };

HWND g_wnd, g_pcBox, g_examine, g_stop, g_findings, g_errors, g_done, g_copy, g_logs, g_more, g_fix[fxCount];
RECT g_headAt, g_findAt, g_errAt, g_fixAt, g_doneAt;
Facts g_facts;                              // the PC that was examined last
bool g_have = false;
Diagnosis g_diag;
Tri g_repository = Tri::Unknown;
wstring g_doneText;                         // for the current PC
int g_run = 0;
bool g_busy = false, g_fixing = false;
Fix g_curFix = fxStart;
wstring g_afterFix;
std::shared_ptr<std::atomic<bool>> g_stopFlag;

const Column kFindCols[3] = { { L"Check", 155, false }, { L"Result", 215, false }, { L"What it means", 640, false } };
const Column kErrCols[3] = { { L"Time", 130, false }, { L"Log", 175, false }, { L"Error", 900, false } };

wstring HistoryFile() { return DataFolder() + L"\\History.log"; }
void SetStatus(const wstring& s) { PageStatus(pgDoctor, s); }
wstring TypedPc() { return CleanPcName(WindowText(g_pcBox)); }
// Fixes only apply to the PC on screen. If another name has been typed, they are off.
bool SameAsTyped() { return g_have && TypedPc() == g_facts.pc; }

void UpdateButtons() {
    const bool ps = !PsExecForNow().empty(), same = SameAsTyped();
    for (int i = 0; i < fxCount; ++i) Enable(g_fix[i], !g_busy && same && WhyNot(static_cast<Fix>(i), g_facts, g_repository, ps, g_set).empty(), g_findings);
    Enable(g_examine, !g_busy, g_findings);
    Enable(g_stop, g_busy, g_findings);
    Enable(g_copy, g_have && !g_busy, g_findings);
    Enable(g_logs, g_have && !g_busy && g_facts.share, g_findings);
    for (HWND b : g_fix) InvalidateRect(b, nullptr, FALSE);      // "Try first" can move without a button turning on or off
    InvalidateRect(g_wnd, &g_headAt, FALSE);
    InvalidateRect(g_wnd, &g_fixAt, FALSE);
}
// The first suggested fix that can run now.
bool FirstFix(Fix& x) {
    for (Fix y : g_diag.suggested) if (IsWindowEnabled(g_fix[y])) { x = y; return true; }
    return false;
}
void ShowDone() {
    if (WindowText(g_done) == g_doneText) return;
    SetWindowTextW(g_done, g_doneText.c_str());
    SendMessageW(g_done, EM_SETSEL, g_doneText.size(), static_cast<LPARAM>(g_doneText.size()));
    SendMessageW(g_done, EM_SCROLLCARET, 0, 0);
}
void ShowFacts() {
    g_diag = g_have ? Diagnose(g_facts, g_repository, g_set) : Diagnosis();
    ClearSelection(g_findings);
    ClearSelection(g_errors);
    ListView_SetItemCountEx(g_findings, static_cast<int>(g_diag.findings.size()), 0);
    ListView_SetItemCountEx(g_errors, g_have ? static_cast<int>(g_facts.errors.size()) : 0, 0);
    InvalidateRect(g_findings, nullptr, TRUE);
    InvalidateRect(g_errors, nullptr, TRUE);
    InvalidateRect(g_wnd, nullptr, TRUE);
    ShowDone();
    UpdateButtons();
}
void Post(Message* m) { if (!PostMessageW(g_wnd, WM_APP_MESSAGE, 0, reinterpret_cast<LPARAM>(m))) delete m; }

void StartWork(bool fixing, Fix x, const wstring& pc) {
    g_busy = true;
    g_fixing = fixing;
    g_curFix = x;
    PageBusy(pgDoctor, true);
    const int run = ++g_run;
    g_stopFlag = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> stop = g_stopFlag;
    const Facts facts = g_facts;
    const Settings set = g_set;             // the thread's own copy: the file can be edited meanwhile
    std::thread([=] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        Step step = [run](const wstring& t) { Message* m = new Message; m->run = run; m->step = t; Post(m); };
        Message* m = new Message;
        m->run = run;
        m->done = true;
        m->wasFix = fixing;
        m->fix = x;
        if (fixing) m->outcome = DoFix(x, facts, set, step, *stop);
        else m->facts = Examine(pc, set.doctor.logDays, step);
        Post(m);
        CoUninitialize();
    }).detach();
    UpdateButtons();
}
void StartExamine() {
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
wstring UserName() {
    wchar_t u[256] = L"";
    DWORD n = 256;
    GetUserNameW(u, &n);
    return u;
}
void Record(const wstring& pc, Fix x, const wstring& result) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    const wstring line = TimeText(t) + L"  " + kFix[x].name + L": " + result + L"\r\n";
    if (pc == g_facts.pc) g_doneText += line;
    if (!WriteText(HistoryFile(), TimeText(t) + L"\t" + pc + L"\t" + UserName() + L"\t" + kFix[x].name + L"\t" + result + L"\r\n", OPEN_ALWAYS)) SetStatus(L"Couldn't write to " + HistoryFile());
}
void StartFix(Fix x) {
    if (g_busy || !SameAsTyped()) return;
    const wstring why = WhyNot(x, g_facts, g_repository, !PsExecForNow().empty(), g_set);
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
void StopWork() {
    if (!g_busy) return;
    *g_stopFlag = true;
    if (g_fixing) { SetStatus(L"Stopping. A step that has already been sent to the PC can't be taken back..."); Enable(g_stop, false, g_findings); return; }
    ++g_run;                                // a late answer will be ignored
    g_busy = false;
    PageBusy(pgDoctor, false);
    ShowFacts();
    SetStatus(L"Stopped.");
}
void OnMessage(Message* raw) {
    std::unique_ptr<Message> m(raw);
    if (m->run != g_run || !g_busy) return;
    if (!m->done) { SetStatus((g_afterFix.empty() ? L"" : g_afterFix + L"  ") + m->step); return; }
    g_busy = false;
    PageBusy(pgDoctor, false);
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
        else if (!g_diag.suggested.empty()) next = wstring(kFix[g_diag.suggested[0]].name) + L" is needed, but it's off. " + WhyNot(g_diag.suggested[0], g_facts, g_repository, !PsExecForNow().empty(), g_set);
        s += (s.empty() || next.empty() ? L"" : L"  ") + next;
    }
    SetStatus(s.empty() ? L"Examined " + g_facts.pc + L"." : s);
}
void OpenSelectedLog() {
    const int i = ListView_GetNextItem(g_errors, -1, LVNI_SELECTED);
    if (g_have && i >= 0 && i < static_cast<int>(g_facts.errors.size())) LogsOpen({ g_facts.errors[static_cast<size_t>(i)].path });
}
void MoreMenu() {
    const wstring pc = TypedPc();
    if (!ValidPcName(pc)) { SetStatus(pc.empty() ? L"Type a PC name first." : L"\"" + pc + L"\" isn't a valid PC name."); SetFocus(g_pcBox); return; }
    RECT r;
    GetWindowRect(g_more, &r);
    HMENU m = CreatePopupMenu();
    AppendPcMenu(m, { pc }, pgDoctor);
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_BOTTOMALIGN, r.left, r.top, 0, g_wnd, nullptr);
    DestroyMenu(m);
    PcMenuCommand(cmd, { pc });
}

void Layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    const int w = rc.right, pad = S(12), gap = S(6), btn = S(30), lab = S(22);
    Placer put;
    put(g_pcBox, pad + S(24), pad + S(2), S(190), S(26));
    put(g_examine, pad + S(222), pad, S(120), btn);
    put(g_stop, pad + S(348), pad, S(64), btn);
    g_headAt = { pad + S(430), pad, w - pad, pad + btn };
    const int last = rc.bottom - pad - btn, top = pad + btn + S(10), bottom = last - S(10), right = std::min(S(380), w * 34 / 100), left = w - 2 * pad - right - S(14), x2 = pad + left + S(14);
    int x = pad;
    for (HWND c : { g_copy, g_logs, g_more }) { put(c, x, last, S(110), btn); x += S(110) + gap; }
    g_findAt = { pad, top, pad + left, top + lab };
    const int body = bottom - top - 2 * lab - S(10), fh = body * 62 / 100;
    put(g_findings, pad, top + lab, left, fh);
    int y = top + lab + fh + S(10);
    g_errAt = { pad, y, pad + left, y + lab };
    put(g_errors, pad, y + lab, left, bottom - y - lab);
    g_fixAt = { x2, top, w - pad, top + lab };
    // On a low screen the buttons get smaller, so that the box below them stays usable.
    y = top + lab;
    const int step = std::max(S(28), std::min<int>(S(46), (rc.bottom - pad - y - S(6) - lab - S(56)) / static_cast<int>(fxCount))), each = step - S(4);
    for (HWND c : g_fix) { put(c, x2, y, right, each); y += step; }
    y += S(6);
    g_doneAt = { x2, y, w - pad, y + lab };
    put(g_done, x2, y + lab, right, rc.bottom - pad - y - lab);
    InvalidateRect(g_wnd, nullptr, TRUE);
}
void Look(int oldDpi) {
    ThemeScroll(g_done);
    for (HWND l : { g_findings, g_errors }) { ScaleColumns(l, oldDpi); ThemeList(l); }
}
void SettingsChanged() { if (!g_busy) ShowFacts(); }

// A fix is a two-line button: its name, what it does, and whether to try it first.
void DrawFix(const DRAWITEMSTRUCT* d) {
    const RECT r = d->rcItem;
    const bool off = (d->itemState & ODS_DISABLED) != 0, down = (d->itemState & ODS_SELECTED) != 0;
    const Fix x = static_cast<Fix>(d->CtlID - idFix);
    Fix lead = fxStart;
    const bool wanted = g_have && !off && std::find(g_diag.suggested.begin(), g_diag.suggested.end(), x) != g_diag.suggested.end(), first = wanted && FirstFix(lead) && lead == x;
    FillRect(d->hDC, &r, g_bgBrush);
    HBRUSH b = CreateSolidBrush(down ? T().line : T().button);
    HPEN p = CreatePen(PS_SOLID, first ? S(2) : 1, wanted ? T().accent : T().line);
    HGDIOBJ ob = SelectObject(d->hDC, b), op = SelectObject(d->hDC, p), of = SelectObject(d->hDC, g_bold);
    RoundRect(d->hDC, r.left, r.top, r.right, r.bottom, S(6), S(6));
    SelectObject(d->hDC, ob);
    SelectObject(d->hDC, op);
    DeleteObject(b);
    DeleteObject(p);
    const bool low = r.bottom - r.top < S(38);      // room for one line only: the explanation goes beside the name
    RECT name = { r.left + S(10), low ? r.top : r.top + S(4), r.right - S(10), low ? r.bottom : r.top + S(22) };
    if (wanted) { DrawTextIn(d->hDC, first ? L"Try first" : L"Then", name, T().accent, DT_RIGHT); name.right -= S(62); }
    DrawTextIn(d->hDC, kFix[x].name, name, off ? T().muted : T().text);
    RECT brief = { r.left + S(10), r.top + S(21), r.right - S(10), r.bottom - S(3) };
    if (low) {
        SIZE z = {};
        GetTextExtentPoint32W(d->hDC, kFix[x].name, lstrlenW(kFix[x].name), &z);
        brief = { name.left + z.cx + S(10), r.top, name.right, r.bottom };
    }
    SelectObject(d->hDC, g_font);
    DrawTextIn(d->hDC, x == fxReinstall && g_set.doctor.reinstallCommand.empty() ? L"Off until doctor.reinstallCommand is set in Settings" : kFix[x].brief,
               brief, T().muted);
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) {
        RECT f = r;
        InflateRect(&f, -S(3), -S(3));
        SetTextColor(d->hDC, T().text);
        SetBkColor(d->hDC, T().bg);
        DrawFocusRect(d->hDC, &f);
    }
    SelectObject(d->hDC, of);
}
wstring CellText(bool finding, size_t row, int col, Tone& tone) {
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
    const wstring why = KnownProblem(e.text);
    return (e.count > 1 ? L"(" + std::to_wstring(e.count) + L" times) " : L"") + (why.empty() ? L"" : L"[" + why + L"] ") + e.text;
}
void Command(int id) {
    if (id >= idFix && id < idFix + fxCount) { StartFix(static_cast<Fix>(id - idFix)); return; }
    switch (id) {
    case idExamine: StartExamine(); break;
    case idStop: StopWork(); break;
    case idCopy: if (g_have) SetStatus(CopyText(ReportText(g_facts, g_diag, g_doneText)) ? L"Copied the report." : L"The clipboard is busy. Try again."); break;
    case idLogs: if (g_have) LogsOpenPc(g_facts.pc, g_facts.logDir); break;
    case idMore: MoreMenu(); break;
    default: break;
    }
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        g_wnd = h;
        g_pcBox    = MakeControl(h, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | ES_UPPERCASE, idPc);
        g_examine  = MakeButton(h, L"Examine  (F5)", idExamine, btPrimary);
        g_stop     = MakeButton(h, L"Stop", idStop);
        const DWORD list = WS_BORDER | LVS_NOSORTHEADER | LVS_SINGLESEL;
        g_findings = MakeList(h, L"Findings", list, idFindings, kFindCols, 3);
        g_errors   = MakeList(h, L"Log errors", list, idErrors, kErrCols, 3);
        for (int i = 0; i < fxCount; ++i) g_fix[i] = MakeButton(h, kFix[i].name, idFix + i);
        g_done     = MakeControl(h, L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, idDone);
        g_copy     = MakeButton(h, L"Copy report", idCopy);
        g_logs     = MakeButton(h, L"Client logs...", idLogs);
        g_more     = MakeButton(h, L"This PC", idMore, btMenu);
        SendMessageW(g_pcBox, EM_SETLIMITTEXT, 253, 0);
        SetUpEdit(g_pcBox, idExamine);
        SetUpEdit(g_done);
        g_page[pgDoctor].lastFocus = g_pcBox;
        SetStatus(L"Type a PC name, then press Examine (F5).");
        ShowFacts();
        return 0;
    }
    case WM_SIZE: Layout(); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        FillRect(dc, &g_headAt, g_bgBrush);
        FillRect(dc, &g_fixAt, g_bgBrush);
        HGDIOBJ old = SelectObject(dc, g_big);
        if (g_have) DrawTextIn(dc, g_facts.pc + L"   " + g_diag.headline, g_headAt, ToneColor(g_diag.tone));
        SelectObject(dc, g_font);
        DrawTextIn(dc, L"PC", { S(12), S(12), S(36), S(42) }, T().text);
        DrawTextIn(dc, L"Findings", g_findAt, T().text);
        const int days = g_set.doctor.logDays;
        DrawTextIn(dc, L"Errors in the client's logs, last " + CountText(static_cast<size_t>(days), L"day") + (g_have && !g_facts.logProblem.empty() ? L" (can't read them: " + g_facts.logProblem + L")" : g_have && !g_facts.errors.empty() ? L"  (double-click to open the log; some are normal)" : L""), g_errAt, T().text);
        DrawTextIn(dc, g_have && !SameAsTyped() && !g_busy ? L"Fixes  (examine this PC first)" : L"Fixes, gentlest first", g_fixAt, T().text);
        DrawTextIn(dc, L"What was done", g_doneAt, T().text);
        SelectObject(dc, old);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT* d = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (d->CtlID < idFix || d->CtlID >= idFix + fxCount) break;
        DrawFix(d);
        return TRUE;
    }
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
        if (n->code == NM_CUSTOMDRAW)
            return DrawListRow(reinterpret_cast<NMLVCUSTOMDRAW*>(l), finding ? g_diag.findings.size() : g_facts.errors.size(), [&](size_t row, int col, bool& bold) {
                Tone t;
                CellText(finding, row, col, t);
                bold = finding && col == 1;
                return t;
            });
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
        if (LOWORD(w) == idPc && HIWORD(w) == EN_CHANGE) { if (g_more) UpdateButtons(); return 0; }
        if (HIWORD(w) <= 1) Command(LOWORD(w));
        return 0;
    case WM_APP_MESSAGE: OnMessage(reinterpret_cast<Message*>(l)); return 0;
    default: break;
    }
    LRESULT r = 0;
    return PageMessage(pgDoctor, h, m, w, l, r) ? r : DefWindowProcW(h, m, w, l);
}
HWND Create(HWND parent) {
    CopyFileW((OldFolder(L"MECMClientDoctor") + L"\\History.log").c_str(), HistoryFile().c_str(), TRUE);      // carries the record on. Never overwrites
    return MakePageWindow(parent, L"PCToolkitDoctor", WndProc);
}
bool Key(MSG& m) {
    if (m.message != WM_KEYDOWN || m.wParam != VK_F5) return false;
    StartExamine();
    return true;
}
bool Working() { return g_busy && g_fixing; }
bool CanClose() {
    if (!Working()) return true;
    ShowPage(pgDoctor);
    return Ask(L"A fix is still running on " + g_facts.pc + L". If you exit now, you won't see how it ends, and a service restart could be left half done.\n\nExit anyway?", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}
void Close() { if (Working()) Record(g_facts.pc, g_curFix, L"the program was closed before this finished"); }
}

const Page kDoctor = { L"Client doctor", IDI_DOCTOR, Create, Look, SettingsChanged, Key, CanClose, Working, Close, nullptr, nullptr, wstring(), false };

void DoctorOpen(const wstring& pc) {
    ShowPage(pgDoctor);
    if (g_busy) { SetStatus(L"Still busy with " + g_facts.pc + L". Examine " + pc + L" when that has finished."); return; }
    SetWindowTextW(g_pcBox, pc.c_str());
    StartExamine();
}
