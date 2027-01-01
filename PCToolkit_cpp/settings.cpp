// settings.cpp - The Settings window. It changes PCToolkit.json, so nobody has to edit it by hand.
//
// Each row below names a setting by its key in the file. Its limits come from the same table
// in common.cpp that reads the file, so the two always agree.

#include "common.h"

namespace {

enum RowKind { rNumber, rCheck, rText, rFile, rChoice };
struct Row { int section; RowKind kind; const wchar_t* key; const wchar_t* label; const wchar_t* unit; const wchar_t* hint; };

enum { scGeneral = pgCount, kSections };            // the others are the pages themselves
const int kOrder[] = {                              // a page without settings of its own isn't listed
    scGeneral, pgReady, pgStage, pgDoctor, pgLogs, pgFolders };

const Row kRows[] = {
    { scGeneral, rChoice, L"theme", L"Theme", L"", L"" },
    { scGeneral, rFile,   L"remoteControlViewer", L"MECM Remote Control", L"", L"CmRcViewer.exe. Leave blank to find it automatically." },
    { scGeneral, rFile,   L"psexecPath", L"PsExec", L"", L"Used for client fixes when WMI is broken. Leave blank to find it automatically." },

    { pgReady, rNumber, L"ready.minFreeGB", L"Free space needed on C:", L"GB", L"A PC with less is NOT READY." },
    { pgReady, rNumber, L"ready.maxUptimeDays", L"Flag PCs running for over", L"days", L"" },
    { pgReady, rNumber, L"ready.parallelChecks", L"PCs to check at once", L"", L"" },
    { pgReady, rCheck,  L"ready.watchOffline", L"Watch for offline PCs, and say when one comes online", L"", L"" },
    { pgReady, rNumber, L"ready.watchMinutes", L"Look for them every", L"minutes", L"" },

    { pgStage, rText,   L"stage.destFolder", L"Copy to this folder", L"", L"On each PC, such as C:\\TEMP. It's made if it isn't there." },
    { pgStage, rCheck,  L"stage.verify", L"Verify every file (SHA-256)", L"", L"" },
    { pgStage, rCheck,  L"stage.unzip", L"Unzip ZIP files on the PC", L"", L"" },
    { pgStage, rCheck,  L"stage.deleteZip", L"Then delete the ZIP from the PC", L"", L"" },
    { pgStage, rNumber, L"stage.keepFreeGB", L"Always leave free on the PC", L"GB", L"" },
    { pgStage, rNumber, L"stage.parallelPCs", L"PCs to copy to at once", L"", L"" },
    { pgStage, rNumber, L"stage.filesAtOnce", L"Files at once, per PC", L"", L"" },
    { pgStage, rNumber, L"stage.recentCount", L"Recent sources to remember", L"0 means none", L"" },
    { pgStage, rNumber, L"stage.limitMBps", L"Speed limit for everything", L"MB per second", L"0 means no limit." },

    { pgDoctor, rNumber, L"doctor.logDays", L"Show log errors from the last", L"days", L"" },
    { pgDoctor, rNumber, L"doctor.minFreeGB", L"Warn if free space is under", L"GB", L"" },
    { pgDoctor, rText,   L"doctor.reinstallCommand", L"Reinstall command", L"", L"Runs on the PC. Ask your MECM team for it. {SITE} becomes the PC's site code. Blank turns this fix off." },

    { pgLogs, rCheck, L"logs.tail", L"Tail: follow logs as they grow", L"", L"" },
    { pgLogs, rCheck, L"logs.utcTimes", L"Show times in UTC", L"", L"" },
    { pgLogs, rCheck, L"logs.tintKeywordRows", L"Tint rows that mention an error, failure or HRESULT", L"", L"" },

    { pgFolders, rChoice, L"folders.units", L"Show sizes in", L"", L"" },
    { pgFolders, rNumber, L"folders.recentCount", L"Recent folders to remember", L"0 means none", L"" },
    { pgFolders, rCheck,  L"folders.showFilesRow", L"Show \"[Files in this folder]\" rows", L"", L"" },
};
const int kCount = ARRAYSIZE(kRows);

enum { idSave = IDOK, idCancel = IDCANCEL, idDefaults = 10, idFile, idNote, idSection = 100, idLabel = 200, idControl = 300, idUnit = 400, idHint = 500, idBrowse = 600 };

HWND g_form, g_sections[kSections], g_label[kCount], g_control[kCount], g_unit[kCount], g_hint[kCount], g_browse[kCount], g_defaults, g_file, g_note, g_save, g_cancel;
HICON g_icons[kSections];
int g_section = scGeneral;
bool g_bad = false;                                 // the note is about a mistake
int g_result = 0;                                   // 0 cancelled, 1 saved, 2 open the file instead

bool IsTheme(const Row& r) { return r.section == scGeneral; }
const wchar_t* SectionName(int s) { return s == scGeneral ? L"General" : g_page[s].name; }

void Note(const wstring& s, bool bad) {
    g_bad = bad;
    SetWindowTextW(g_note, s.c_str());
    InvalidateRect(g_note, nullptr, TRUE);
}
// Fills the form in from 'from'. section -1 = all of it.
void Show(Settings from, int section) {
    for (int i = 0; i < kCount; ++i) {
        const Row& r = kRows[i];
        if (section >= 0 && r.section != section) continue;
        void* p = r.kind == rChoice ? nullptr : FindSetting(from, r.key).p;
        switch (r.kind) {
        case rNumber: SetWindowTextW(g_control[i], std::to_wstring(*static_cast<int*>(p)).c_str()); break;
        case rCheck:  SetChecked(g_control[i], *static_cast<bool*>(p)); break;
        case rText: case rFile: SetWindowTextW(g_control[i], static_cast<wstring*>(p)->c_str()); break;
        case rChoice: SendMessageW(g_control[i], CB_SETCURSEL, static_cast<WPARAM>(IsTheme(r) ? (from.dark ? 0 : 1) : from.folders.units), 0); break;
        }
    }
}
// Reads one row into 's'. Returns what is wrong with it, or blank.
wstring Take(int i, Settings& s) {
    const Row& r = kRows[i];
    if (r.kind == rChoice) {
        const int n = static_cast<int>(SendMessageW(g_control[i], CB_GETCURSEL, 0, 0));
        if (n >= 0) { if (IsTheme(r)) s.dark = n == 0; else s.folders.units = n; }
        return wstring();
    }
    const SettingRef f = FindSetting(s, r.key);
    if (r.kind == rCheck) { *static_cast<bool*>(f.p) = Checked(g_control[i]); return wstring(); }
    wstring t = Trim(WindowText(g_control[i]));
    if (r.kind == rNumber) {
        const bool digits = !t.empty() && t.size() < 10 && t.find_first_not_of(L"0123456789") == wstring::npos;
        const int n = digits ? _wtoi(t.c_str()) : -1;
        if (!digits || n < f.lo || n > f.hi) return wstring(r.label) + L": type a number from " + std::to_wstring(f.lo) + L" to " + FormatCount(static_cast<U64>(f.hi)) + L".";
        *static_cast<int*>(f.p) = n;
        return wstring();
    }
    if (r.kind == rFile && t.size() > 1 && t.front() == L'"' && t.back() == L'"') t = Trim(t.substr(1, t.size() - 2));     // pasted with "Copy as path"
    if (r.kind == rFile && !t.empty() && !FileExists(t)) return wstring(r.label) + L": that file wasn't found. Leave it blank to find it automatically.";
    if (f.p == &s.stage.destFolder) {
        while (t.size() > 3 && t.back() == L'\\') t.pop_back();
        if (!GoodDestFolder(t)) return L"That folder can't be used. It has to be a folder of its own on a drive of the PC, such as C:\\TEMP.";
    }
    *static_cast<wstring*>(f.p) = t;
    return wstring();
}

void Layout() {
    RECT rc;
    GetClientRect(g_form, &rc);
    const int side = S(170), x = side + S(24), right = rc.right - S(20), box = x + S(210), foot = rc.bottom - S(50);
    {
        Placer put;
        for (int i = 0; i < static_cast<int>(ARRAYSIZE(kOrder)); ++i) put(g_sections[kOrder[i]], 0, S(12) + i * S(40), side, S(40));
        put(g_file, S(12), foot, side - S(24), S(30));
        put(g_defaults, x, foot, S(130), S(30));
        put(g_cancel, right - S(90), foot, S(90), S(30));
        put(g_save, right - S(190), foot, S(94), S(30));
        put(g_note, x, foot - S(46), right - x, S(38));
    }
    Placer put;
    int y = S(20);
    for (int i = 0; i < kCount; ++i) {
        const Row& r = kRows[i];
        const bool on = r.section == g_section;
        for (HWND c : { g_label[i], g_control[i], g_unit[i], g_hint[i], g_browse[i] }) if (c) ShowWindow(c, on ? SW_SHOWNA : SW_HIDE);
        if (!on) continue;
        if (r.kind == rCheck) { put(g_control[i], x, y, right - x, S(26)); y += S(32); continue; }
        put(g_label[i], x, y + S(5), box - x - S(8), S(20));
        const int w = r.kind == rNumber ? S(80) : r.kind == rChoice ? S(120) : right - box - (r.kind == rFile ? S(90) : 0);
        put(g_control[i], box, y, w, r.kind == rChoice ? S(200) : S(26));
        if (g_unit[i]) put(g_unit[i], box + w + S(8), y + S(5), S(110), S(20));
        if (g_browse[i]) put(g_browse[i], right - S(82), y - S(1), S(82), S(28));
        y += S(28);
        if (g_hint[i]) { put(g_hint[i], box, y + S(2), right - box, S(34)); y += S(36); }
        y += S(8);
    }
}
void ShowSection(int s) {
    g_section = s;
    Layout();
    for (HWND b : g_sections) if (b) InvalidateRect(b, nullptr, FALSE);
    InvalidateRect(g_form, nullptr, TRUE);
}
void Save() {
    if (SettingsEdited() && !g_setBroken) ReloadSettings();      // keep anything else that was changed in the file meanwhile
    Settings s = g_set;
    for (int k : kOrder)
        for (int i = 0; i < kCount; ++i) {
            if (kRows[i].section != k) continue;
            const wstring wrong = Take(i, s);
            if (wrong.empty()) continue;
            ShowSection(kRows[i].section);
            Note(wrong, true);
            SetFocus(g_control[i]);
            SendMessageW(g_control[i], EM_SETSEL, 0, -1);
            return;
        }
    const Settings was = g_set;
    g_set = s;
    if (!ReplaceSettings()) {
        const wstring why = LastError();
        g_set = was;
        Note(L"The settings couldn't be saved. " + why, true);
        return;
    }
    g_result = 1;
    DestroyWindow(g_form);
}
void DrawSection(const DRAWITEMSTRUCT* d) {
    const int s = static_cast<int>(d->CtlID) - idSection;
    RECT r = d->rcItem;
    const bool on = s == g_section;
    Fill(d->hDC, r, on ? T().bg : T().button);
    if (on) Fill(d->hDC, { r.left, r.top, r.left + S(3), r.bottom }, T().accent);
    if (g_icons[s]) DrawIconEx(d->hDC, r.left + S(16), (r.top + r.bottom - S(16)) / 2, g_icons[s], S(16), S(16), 0, nullptr, DI_NORMAL);
    HGDIOBJ old = SelectObject(d->hDC, on ? g_bold : g_font);
    DrawTextIn(d->hDC, SectionName(s), { r.left + S(42), r.top, r.right, r.bottom }, on ? T().text : T().muted);
    SelectObject(d->hDC, old);
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) { InflateRect(&r, -S(6), -S(5)); SetTextColor(d->hDC, T().text); SetBkColor(d->hDC, T().bg); DrawFocusRect(d->hDC, &r); }
}
void Create(HWND h) {
    g_form = h;
    auto label = [&](const wchar_t* text, int id) {
        return CreateWindowExW(0, L"STATIC", text, WS_CHILD | SS_NOPREFIX, 0, 0, 10, 10, h, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_inst, nullptr);
    };
    for (int s : kOrder) {
        g_sections[s] = MakeButton(h, SectionName(s), idSection + s);
        g_icons[s] = static_cast<HICON>(LoadImageW(g_inst, MAKEINTRESOURCEW(s == scGeneral ? IDI_APP : g_page[s].icon), IMAGE_ICON, S(16), S(16), 0));
    }
    for (int i = 0; i < kCount; ++i) {              // in Tab order
        const Row& r = kRows[i];
        g_label[i] = g_unit[i] = g_hint[i] = g_browse[i] = nullptr;
        if (r.kind == rCheck) { g_control[i] = MakeButton(h, r.label, idControl + i, btCheck); continue; }
        g_label[i] = label(r.label, idLabel + i);
        if (r.kind == rChoice) {
            g_control[i] = MakeControl(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, idControl + i);
            if (IsTheme(r)) for (const wchar_t* t : { L"Dark", L"Light" }) SendMessageW(g_control[i], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
            else for (const wchar_t* t : kUnitNames) SendMessageW(g_control[i], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
            SetWindowTheme(g_control[i], g_set.dark ? L"DarkMode_CFD" : nullptr, nullptr);
        } else {
            g_control[i] = MakeControl(h, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | (r.kind == rNumber ? ES_NUMBER : 0), idControl + i);
            SendMessageW(g_control[i], EM_SETLIMITTEXT, r.kind == rNumber ? 6 : 2000, 0);
            SetUpEdit(g_control[i]);
        }
        if (r.kind == rFile) {
            g_browse[i] = MakeButton(h, L"Browse...", idBrowse + i);
            SendMessageW(g_control[i], EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Automatic"));
        }
        if (*r.unit) g_unit[i] = label(r.unit, idUnit + i);
        if (*r.hint) g_hint[i] = label(r.hint, idHint + i);
    }
    g_note     = label(L"", idNote);
    ShowWindow(g_note, SW_SHOWNA);
    g_defaults = MakeButton(h, L"Use defaults", idDefaults);
    g_file     = MakeButton(h, L"Edit the file...", idFile);
    g_save     = MakeButton(h, L"Save", idSave, btPrimary);
    g_cancel   = MakeButton(h, L"Cancel", idCancel);
    SetFonts(h);
    Show(g_set, -1);
    if (g_setBroken) Note(L"PCToolkit.json has a mistake in it, so these are the defaults. Saving replaces the file and keeps a copy of the old one.", true);
}

const DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
LRESULT CALLBACK FormProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: Create(h); return 0;
    case WM_SIZE: Layout(); return 0;
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(h, &r);
        Fill(reinterpret_cast<HDC>(w), r, T().bg);
        Fill(reinterpret_cast<HDC>(w), { 0, 0, S(170), r.bottom }, T().button);
        return 1;
    }
    case WM_CTLCOLORSTATIC: {
        const int id = GetDlgCtrlID(reinterpret_cast<HWND>(l));
        if (id != idNote && (id < idUnit || id >= idHint + kCount)) break;
        SetTextColor(reinterpret_cast<HDC>(w), id == idNote ? (g_bad ? T().bad : T().muted) : T().muted);
        SetBkColor(reinterpret_cast<HDC>(w), T().bg);
        return reinterpret_cast<LRESULT>(g_bgBrush);
    }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT* d = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (d->CtlID < idSection || d->CtlID >= idSection + kSections) break;
        DrawSection(d);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w), code = HIWORD(w);
        if (id >= idControl && id < idControl + kCount) {
            if (kRows[id - idControl].kind == rCheck && (code == BN_CLICKED || code == BN_DOUBLECLICKED)) SetChecked(g_control[id - idControl], !Checked(g_control[id - idControl]));
            return 0;
        }
        if (code > 1) return 0;
        if (id >= idSection && id < idSection + kSections) { Note(L"", false); ShowSection(id - idSection); }
        else if (id >= idBrowse && id < idBrowse + kCount) {
            wstring p;
            if (BrowseFor(false, kRows[id - idBrowse].label, L"", p)) SetWindowTextW(g_control[id - idBrowse], p.c_str());
        }
        else if (id == idDefaults) { Show(Settings(), g_section); Note(wstring(SectionName(g_section)) + L" is back to its defaults. Nothing changes until you press Save.", false); }
        else if (id == idFile) { g_result = 2; DestroyWindow(h); }
        else if (id == idSave) Save();
        else if (id == idCancel) DestroyWindow(h);
        return 0;
    }
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY:
        EnableWindow(g_main, TRUE);                 // before this window goes, or Windows activates another program
        for (HICON& i : g_icons) { if (i) DestroyIcon(i); i = nullptr; }
        g_form = nullptr;
        return 0;
    case WM_DPICHANGED: return 0;                   // follows the main window, see SettingsRescaled
    case WM_SETFOCUS: return 0;
    default: break;
    }
    LRESULT r = 0;
    return PageMessage(CurrentPage(), h, m, w, l, r) ? r : DefWindowProcW(h, m, w, l);
}
}

void SettingsRescaled() {
    if (!g_form) return;
    RECT r = { 0, 0, S(760), S(500) };
    AdjustWindowRectExForDpi(&r, kStyle, FALSE, WS_EX_CONTROLPARENT, static_cast<UINT>(g_dpi));
    SetFonts(g_form);                               // the old ones are gone
    SetWindowPos(g_form, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    Layout();
    RedrawWindow(g_form, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}
int EditSettings() {
    if (g_form) { SetForegroundWindow(g_form); return 0; }
    WNDCLASSEXW c = {};
    c.cbSize = sizeof c;
    c.lpfnWndProc = FormProc;
    c.hInstance = g_inst;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
    c.lpszClassName = L"PCToolkitSettings";
    RegisterClassExW(&c);
    RECT r = { 0, 0, S(760), S(500) }, m;
    AdjustWindowRectExForDpi(&r, kStyle, FALSE, WS_EX_CONTROLPARENT, static_cast<UINT>(g_dpi));
    GetWindowRect(g_main, &m);
    const int w = r.right - r.left, h = r.bottom - r.top;
    MONITORINFO mi = {};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST), &mi);
    const int x = std::max<int>(mi.rcWork.left, std::min<int>((m.left + m.right - w) / 2, mi.rcWork.right - w)), y = std::max<int>(mi.rcWork.top, std::min<int>((m.top + m.bottom - h) / 2, mi.rcWork.bottom - h));
    g_result = 0;
    g_section = scGeneral;
    if (!CreateWindowExW(WS_EX_CONTROLPARENT, c.lpszClassName, L"Settings", kStyle, x, y, w, h, g_main, nullptr, g_inst, nullptr)) return 0;
    DarkTitle(g_form);
    ShowSection(g_sections[CurrentPage()] ? CurrentPage() : scGeneral);                     // starts with the page you are on
    EnableWindow(g_main, FALSE);
    ShowWindow(g_form, SW_SHOW);
    SetFocus(g_sections[g_section]);
    MSG msg;
    while (g_form) {
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got <= 0) { PostQuitMessage(static_cast<int>(msg.wParam)); break; }
        if (g_form && msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN && IsChild(g_form, msg.hwnd) && (SendMessageW(msg.hwnd, WM_GETDLGCODE, 0, 0) & DLGC_BUTTON)) { SendMessageW(msg.hwnd, BM_CLICK, 0, 0); continue; }
        if (g_form && IsDialogMessageW(g_form, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return g_result;
}
