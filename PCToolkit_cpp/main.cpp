// main.cpp - The main window of PC Toolkit: tabs for the pages, one status line, settings, start-up.
//
//   PCToolkit.exe                                               opens the page you used last
//   PCToolkit.exe [PC1 PC2 ...] [/list pcs.txt] [/software "title"]        checks PCs
//   PCToolkit.exe [...] /report out.txt|out.csv                 the same without a window
//   PCToolkit.exe /stage "source" [PC1 PC2 ...]                 fills in the Stage page
//   PCToolkit.exe /doctor PC                                    examines a MECM client
//   PCToolkit.exe [/logs] file.log [...]                        opens logs
//   PCToolkit.exe [/inspect] package.msi|setup.exe [/transform fix.mst]    inspects an installer
//   PCToolkit.exe package.msi [/transform fix.mst] [/compare other.msi] /report out.txt
//   PCToolkit.exe /snapshot before.pisnap                       records this PC, without a window
//   PCToolkit.exe /diff before.pisnap after.pisnap /report out.txt
//   PCToolkit.exe /media                                        opens the list of software media
//   PCToolkit.exe [/folders] folder [/export out.csv|out.txt]   scans a folder, or exports without a window
//
// Build: open PCToolkit.vcxproj, or run build.bat from an "x64 Native Tools Command Prompt for VS".

#include "common.h"

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "wbemuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "netapi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "bcrypt.lib")
#endif

Page g_page[pgCount];

enum { idTab = 100, idTheme = 120, idSettings, idAbout, idExit };
enum { WM_APP_TRAY = WM_APP + 1, WM_APP_SAY, WM_APP_MERGED };
static HWND g_tab[pgCount], g_theme, g_settings, g_about, g_exit;
static HICON g_icon[pgCount];
static int g_current = -1;
static bool g_tabIcons = true;
static bool g_trayShown = false;
static int g_trayPage = 0;

static int Top() { return S(44); }
static int Foot() { return S(28); }

// ---------------------------------------------------------------------------
// Pages
// ---------------------------------------------------------------------------

int CurrentPage() { return g_current; }
void PageStatus(int page, const wstring& s) {
    if (page < 0 || g_page[page].status == s) return;
    g_page[page].status = s;
    if (page != g_current) return;
    RECT r;
    GetClientRect(g_main, &r);
    r.top = r.bottom - Foot();
    InvalidateRect(g_main, &r, FALSE);
}
void Say(const wstring& s) {
    wstring* p = new wstring(s);
    if (!PostMessageW(g_main, WM_APP_SAY, 0, reinterpret_cast<LPARAM>(p))) delete p;
}
void SettingsMerged() { PostMessageW(g_main, WM_APP_MERGED, 0, 0); }
void PageBusy(int page, bool on) {
    if (g_page[page].busy == on) return;
    g_page[page].busy = on;
    InvalidateRect(g_tab[page], nullptr, FALSE);
}
HWND MakePageWindow(HWND parent, const wchar_t* cls, WNDPROC proc) {
    WNDCLASSEXW c = {};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = g_inst;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.lpszClassName = cls;
    RegisterClassExW(&c);
    return CreateWindowExW(WS_EX_CONTROLPARENT, cls, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 10, 10, parent, nullptr, g_inst, nullptr);
}
static void PlacePage() {
    if (g_current < 0) return;
    RECT r;
    GetClientRect(g_main, &r);
    SetWindowPos(g_page[g_current].wnd, nullptr, 0, Top(), r.right, std::max(0L, r.bottom - Top() - Foot()), SWP_NOZORDER | SWP_NOACTIVATE);
}
static void RememberFocus() {
    HWND f = GetFocus();
    if (g_current >= 0 && f && IsChild(g_page[g_current].wnd, f)) g_page[g_current].lastFocus = f;
}
static void FocusPage() {
    if (g_current >= 0 && g_page[g_current].lastFocus) SetFocus(g_page[g_current].lastFocus);
}
void ShowPage(int page) {
    if (page == g_current) return;
    Page& p = g_page[page];
    RememberFocus();
    if (!p.wnd) {                                   // pages are made when first needed
        p.wnd = p.create(g_main);
        SetFonts(p.wnd);
        p.look(g_dpi);
    }
    const int old = g_current;
    g_current = g_set.page = page;
    PlacePage();
    ShowWindow(p.wnd, SW_SHOW);
    if (old >= 0) { ShowWindow(g_page[old].wnd, SW_HIDE); InvalidateRect(g_tab[old], nullptr, FALSE); }
    InvalidateRect(g_tab[page], nullptr, FALSE);
    SetWindowTextW(g_main, (wstring(p.name) + L" - " + TEXT(APP_NAME) + (IsElevated() ? L" (Administrator)" : L"")).c_str());
    RECT r;
    GetClientRect(g_main, &r);
    r.top = r.bottom - Foot();
    InvalidateRect(g_main, &r, FALSE);
    FocusPage();
}
bool PageMessage(int page, HWND h, UINT m, WPARAM w, LPARAM l, LRESULT& r) {
    HDC dc = reinterpret_cast<HDC>(w);
    switch (m) {
    case WM_SETFOCUS: if (g_page[page].lastFocus) SetFocus(g_page[page].lastFocus); r = 0; return true;
    case WM_ERASEBKGND: { RECT rc; GetClientRect(h, &rc); FillRect(dc, &rc, g_bgBrush); r = 1; return true; }
    case WM_CTLCOLORSTATIC: {
        wchar_t cls[16] = L"";                      // read-only text boxes ask this way too
        GetClassNameW(reinterpret_cast<HWND>(l), cls, 16);
        if (_wcsicmp(cls, L"Edit") != 0) { SetTextColor(dc, T().text); SetBkColor(dc, T().bg); r = reinterpret_cast<LRESULT>(g_bgBrush); return true; }
    }   // fall through
    [[fallthrough]];
    case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX:
        SetTextColor(dc, T().text);
        SetBkColor(dc, T().panel);
        r = reinterpret_cast<LRESULT>(g_panelBrush);
        return true;
    case WM_CTLCOLORBTN: r = reinterpret_cast<LRESULT>(g_bgBrush); return true;
    case WM_DRAWITEM: DrawButton(reinterpret_cast<DRAWITEMSTRUCT*>(l)); r = TRUE; return true;
    default: return false;
    }
}

void Notify(int page, const wstring& title, const wstring& text) {
    g_trayPage = page;
    NOTIFYICONDATAW n = {};
    n.cbSize = sizeof n;
    n.hWnd = g_main;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    n.uCallbackMessage = WM_APP_TRAY;
    n.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
    lstrcpynW(n.szTip, TEXT(APP_NAME), ARRAYSIZE(n.szTip));
    if (!g_trayShown) g_trayShown = Shell_NotifyIconW(NIM_ADD, &n) != FALSE;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_INFO;
    lstrcpynW(n.szInfoTitle, title.c_str(), ARRAYSIZE(n.szInfoTitle));
    lstrcpynW(n.szInfo, text.c_str(), ARRAYSIZE(n.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &n);
    if (GetForegroundWindow() != g_main) {
        FLASHWINFO fi = { sizeof fi, g_main, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0 };
        FlashWindowEx(&fi);
    }
}

// ---------------------------------------------------------------------------
// Settings, theme, window place
// ---------------------------------------------------------------------------

static void Look(int oldDpi) {                      // after a theme or scaling change
    SetWindowTextW(g_theme, g_set.dark ? L"Light" : L"Dark");
    for (Page& p : g_page) if (p.wnd) p.look(oldDpi);
    RedrawWindow(g_main, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}
static void ToggleTheme() { g_set.dark = !g_set.dark; ApplyColours(); Look(g_dpi); SaveSettings(); }
static void ReloadIfEdited();
static const wchar_t kBroken[] = L"PCToolkit.json has a mistake, so it was ignored. In paths, use \\\\ for each \\.";

static void SettingsApplied(const wstring& say) {
    ApplyColours();
    for (Page& p : g_page) if (p.wnd && p.settings) p.settings();
    Look(g_dpi);
    PageStatus(g_current, say);
}
static void ChangeSettings() {
    ReloadIfEdited();
    const int r = EditSettings();
    if (r == 1) SettingsApplied(L"Settings saved.");
    if (r == 2) { SaveSettings(); Launch(L"notepad.exe", L"\"" + SettingsFile() + L"\""); }
}
static void ReloadIfEdited() {
    if (!SettingsEdited() && !g_setMerged) return;
    if (SettingsEdited()) ReloadSettings();
    g_setMerged = false;
    SettingsApplied(g_setBroken ? kBroken : L"Settings reloaded.");
}

// Remembers where the window is and how big. The size is kept in 96-DPI units.
static void SavePlace() {
    WINDOWPLACEMENT p = {};
    p.length = sizeof p;
    if (!GetWindowPlacement(g_main, &p)) return;
    RECT r = p.rcNormalPosition;
    g_set.maximized = p.showCmd == SW_SHOWMAXIMIZED || (p.showCmd == SW_SHOWMINIMIZED && (p.flags & WPF_RESTORETOMAXIMIZED));
    if (IsIconic(g_main) || IsZoomed(g_main)) {     // this rectangle doesn't count a taskbar at the top or left
        MONITORINFO m = {};
        m.cbSize = sizeof m;
        if (GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &m)) OffsetRect(&r, m.rcWork.left - m.rcMonitor.left, m.rcWork.top - m.rcMonitor.top);
    } else GetWindowRect(g_main, &r);               // also right when the window is snapped to a side
    g_set.left = r.left;
    g_set.top = r.top;
    g_set.width = MulDiv(r.right - r.left, 96, g_dpi);
    g_set.height = MulDiv(r.bottom - r.top, 96, g_dpi);
}
// Keeps a window inside a monitor's work area, in case a screen is gone or smaller than before.
static RECT FitTo(RECT r, const RECT& area) {
    const LONG w = std::min(r.right - r.left, area.right - area.left), h = std::min(r.bottom - r.top, area.bottom - area.top);
    const LONG x = std::max(area.left, std::min(r.left, area.right - w)), y = std::max(area.top, std::min(r.top, area.bottom - h));
    return { x, y, x + w, y + h };
}
static void RestorePlace(HWND wnd) {
    if (g_set.left == kNoPlace || g_set.top == kNoPlace) return;
    RECT r = { g_set.left, g_set.top, g_set.left + S(g_set.width), g_set.top + S(g_set.height) };
    HMONITOR on = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    MONITORINFO m = {};
    m.cbSize = sizeof m;
    if (!GetMonitorInfoW(on, &m)) return;
    SetWindowPos(wnd, nullptr, m.rcWork.left, m.rcWork.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);      // picks up that screen's scaling
    r.right = r.left + S(g_set.width);
    r.bottom = r.top + S(g_set.height);
    // Windows leaves a thin invisible border around a window, so a snapped one may hang over the edge a little.
    RECT area = m.rcWork;
    InflateRect(&area, S(8), S(8));
    r = FitTo(r, area);
    SetWindowPos(wnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
}
static void AboutBox() {
    const wstring ps = PsExecForNow(), rc = FindRemoteControl();
    MessageBoxW(g_main, (wstring(TEXT(APP_NAME)) + L" " + TEXT(APP_VERSION) + L"\n\nAuthor: " + TEXT(APP_AUTHOR) + L"\nBuilt: " + FromUtf8(__DATE__ " " __TIME__)
        + L"\n\nReady check, Client examinations, Logs, Folder sizes and Package Inspector only read.\nStage copies to and deletes from " + g_set.stage.destFolder + L" on the PCs you choose.\nEvery client fix asks first and is recorded."
        + L"\n\nSettings and records: " + DataFolder()
        + L"\nPsExec: " + (ps.empty() ? L"not found" : ps) + L"\nMECM Remote Control: " + (rc.empty() ? L"not found" : rc)
        + L"\n\nCtrl+1 to Ctrl+7 switch pages. Ctrl+D switches light and dark.").c_str(), L"About " TEXT(APP_NAME), MB_OK | MB_ICONINFORMATION);
}

// ---------------------------------------------------------------------------
// Closing
// ---------------------------------------------------------------------------

static bool MayClose() {
    for (Page& p : g_page) if (p.wnd && p.canClose && !p.canClose()) return false;
    return true;
}
static void CloseDown() {
    ReloadIfEdited();                               // or saving would undo changes made in Notepad
    for (Page& p : g_page) if (p.wnd && p.close) p.close();
    SavePlace();
    SaveSettings();
    DestroyWindow(g_main);
}
bool RestartAsAdmin(const wstring& args) {
    if (!MayClose()) return false;
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH || reinterpret_cast<INT_PTR>(ShellExecuteW(g_main, L"runas", exe, args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32) return false;
    CloseDown();
    return true;
}

// ---------------------------------------------------------------------------
// The window
// ---------------------------------------------------------------------------

static void Layout() {
    RECT r;
    GetClientRect(g_main, &r);
    HDC dc = GetDC(g_main);
    HGDIOBJ old = SelectObject(dc, g_bold);
    {
        Placer put;
        int x = S(8), text[pgCount], all = 0;
        for (int i = 0; i < pgCount; ++i) {
            SIZE z = {};
            GetTextExtentPoint32W(dc, g_page[i].name, lstrlenW(g_page[i].name), &z);
            all += text[i] = z.cx;
        }
        // In a narrow window the tabs move closer together, so they never run under the buttons.
        const int room = (r.right - S(10) - 4 * S(74) - S(8) - x - all) / pgCount, pad = std::max(S(17), std::min(S(52), room));
        g_tabIcons = pad >= S(39);                  // with very little room the icons go
        for (int i = 0; i < pgCount; ++i) {
            const int w = text[i] + pad;
            put(g_tab[i], x, 0, w, Top());
            x += w;
        }
        x = r.right - S(10);
        for (HWND b : { g_exit, g_about, g_settings, g_theme }) { x -= S(74); put(b, x, S(8), S(70), S(28)); }
    }
    SelectObject(dc, old);
    ReleaseDC(g_main, dc);
    PlacePage();
    InvalidateRect(g_main, nullptr, TRUE);
}
static void DrawTab(const DRAWITEMSTRUCT* d) {
    const int i = static_cast<int>(d->CtlID) - idTab;
    const Page& p = g_page[i];
    const bool on = i == g_current;
    RECT r = d->rcItem;
    Fill(d->hDC, r, on ? T().bg : T().button);
    if (on) Fill(d->hDC, { r.left, r.top, r.right, r.top + S(3) }, T().accent);
    if (g_icon[i] && g_tabIcons) DrawIconEx(d->hDC, r.left + S(12), (r.top + r.bottom - S(16)) / 2, g_icon[i], S(16), S(16), 0, nullptr, DI_NORMAL);
    HGDIOBJ old = SelectObject(d->hDC, on ? g_bold : g_font);
    RECT t = { r.left + S(g_tabIcons ? 34 : 8), r.top, r.right - S(4), r.bottom };
    DrawTextIn(d->hDC, p.name, t, on ? T().text : T().muted);
    SelectObject(d->hDC, old);
    if (p.busy) {                                   // something is running on that page
        HBRUSH b = CreateSolidBrush(T().accent);
        HGDIOBJ ob = SelectObject(d->hDC, b), op = SelectObject(d->hDC, GetStockObject(NULL_PEN));
        Ellipse(d->hDC, r.right - S(13), r.top + S(9), r.right - S(5), r.top + S(17));
        SelectObject(d->hDC, ob);
        SelectObject(d->hDC, op);
        DeleteObject(b);
    }
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) { InflateRect(&r, -S(4), -S(6)); SetTextColor(d->hDC, T().text); SetBkColor(d->hDC, T().bg); DrawFocusRect(d->hDC, &r); }
}
static void LoadIcons() {
    for (int i = 0; i < pgCount; ++i) {
        if (g_icon[i]) DestroyIcon(g_icon[i]);
        g_icon[i] = static_cast<HICON>(LoadImageW(g_inst, MAKEINTRESOURCEW(g_page[i].icon), IMAGE_ICON, S(16), S(16), 0));
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        g_main = h;
        g_dpi = static_cast<int>(GetDpiForWindow(h));
        for (int i = 0; i < pgCount; ++i) g_tab[i] = MakeButton(h, g_page[i].name, idTab + i);
        g_theme    = MakeButton(h, L"", idTheme);
        g_settings = MakeButton(h, L"Settings", idSettings);
        g_about    = MakeButton(h, L"About", idAbout);
        g_exit     = MakeButton(h, L"Exit", idExit);
        LoadIcons();
        MakeFonts();
        ApplyColours();
        Look(g_dpi);
        return 0;
    case WM_SIZE:
        if (w != SIZE_MINIMIZED) Layout();
        return 0;
    case WM_GETMINMAXINFO: {
        POINT least = { S(1020), S(740) };
        MONITORINFO mi = {};                        // with large scaling the screen itself may be smaller than that
        mi.cbSize = sizeof mi;
        if (GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi))
            least = { std::min(least.x, mi.rcWork.right - mi.rcWork.left), std::min(least.y, mi.rcWork.bottom - mi.rcWork.top) };
        reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = least;
        return 0;
    }
    case WM_DPICHANGED: {
        const int old = g_dpi;
        g_dpi = HIWORD(w);
        MakeFonts();
        LoadIcons();
        for (Page& p : g_page) if (p.wnd) SetFonts(p.wnd);
        const RECT* r = reinterpret_cast<RECT*>(l);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Look(old);
        Layout();
        SettingsRescaled();
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) RememberFocus();
        else { ReloadIfEdited(); FocusPage(); }
        return 0;
    case WM_SETFOCUS: FocusPage(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        Fill(dc, { 0, 0, r.right, Top() }, T().button);
        const RECT foot = { 0, r.bottom - Foot(), r.right, r.bottom };
        Fill(dc, foot, T().button);
        Fill(dc, { 0, foot.top, r.right, foot.top + 1 }, T().line);
        HGDIOBJ old = SelectObject(dc, g_font);
        if (g_current >= 0) DrawTextIn(dc, g_page[g_current].status, { S(12), foot.top, r.right - S(12), foot.bottom }, T().text);
        SelectObject(dc, old);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT* d = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (d->CtlID >= idTab && d->CtlID < idTab + pgCount) DrawTab(d);
        else DrawButton(d);
        return TRUE;
    }
    case WM_CTLCOLORBTN: return reinterpret_cast<LRESULT>(g_bgBrush);
    case WM_COMMAND: {
        if (HIWORD(w) > 1) return 0;                // clicks and shortcuts only
        const int id = LOWORD(w);
        if (id >= idTab && id < idTab + pgCount) { ShowPage(id - idTab); FocusPage(); }
        else if (id == idTheme) { ToggleTheme(); FocusPage(); }
        else if (id == idSettings) ChangeSettings();
        else if (id == idAbout) AboutBox();
        else if (id == idExit) PostMessageW(h, WM_CLOSE, 0, 0);      // asks first if something is still running
        return 0;
    }
    case WM_APP_TRAY:
        if (LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == NIN_BALLOONUSERCLICK) {
            if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
            if (!IsWindowEnabled(h)) { SetForegroundWindow(GetLastActivePopup(h)); return 0; }     // finish that first
            SetForegroundWindow(h);
            ShowPage(g_trayPage);
        }
        return 0;
    case WM_APP_MERGED: if (IsWindowEnabled(h)) ReloadIfEdited(); return 0;      // otherwise once that window has closed
    case WM_APP_SAY: {
        const std::unique_ptr<wstring> s(reinterpret_cast<wstring*>(l));
        PageStatus(g_current, *s);
        return 0;
    }
    case WM_QUERYENDSESSION:
        for (Page& p : g_page) if (p.wnd && p.working && p.working()) return FALSE;
        return TRUE;
    case WM_ENDSESSION:                             // signing out or shutting down
        if (w) { if (g_page[pgLogs].wnd) g_page[pgLogs].close(); SavePlace(); SaveSettings(); }
        return 0;
    case WM_CLOSE:
        if (!IsWindowEnabled(h)) { SetForegroundWindow(GetLastActivePopup(h)); return 0; }     // Settings or a question is open
        if (MayClose()) CloseDown();
        return 0;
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
    default: return DefWindowProcW(h, m, w, l);
    }
}

// ---------------------------------------------------------------------------
// Start-up
// ---------------------------------------------------------------------------

// Quotes only group words and backslashes are always literal. The usual C rules read "D:\Data\"
// as an escaped quote and swallow what follows; a path can never contain a quote anyway.
static vector<wstring> CommandLineArgs() {
    vector<wstring> args;
    wstring cur;
    bool quoted = false, have = false;
    for (const wchar_t* p = GetCommandLineW();; ++p) {
        if (!*p || (!quoted && (*p == L' ' || *p == L'\t'))) {
            if (have) args.push_back(cur);
            cur.clear();
            have = false;
            if (!*p) break;
        } else {
            have = true;
            if (*p == L'"') quoted = !quoted;
            else cur += *p;
        }
    }
    if (!args.empty()) args.erase(args.begin());
    return args;
}
struct Options { int page = -1; InspectJob inspect; vector<wstring> words; wstring software, listed, report, exportTo, error; bool reporting = false, exporting = false, scripted = false; };
static Options ParseArgs(const vector<wstring>& a) {
    Options o;
    for (size_t i = 0; i < a.size(); ++i) {
        const wstring k = Lower(a[i]);
        static const wchar_t* const kPages[pgCount] = { L"/ready", L"/stage", L"/doctor", L"/logs", L"/folders", L"/media", L"/inspect" };
        int page = -1;
        for (int p = 0; p < pgCount; ++p) if (k == kPages[p]) page = p;
        if (page >= 0) o.page = page;
        else if (k == L"/software" || k == L"/report" || k == L"/list" || k == L"/export") {
            o.reporting = o.reporting || k == L"/report";
            o.exporting = o.exporting || k == L"/export";
            if (i + 1 >= a.size()) { o.error = k + L" needs a value after it."; break; }
            const wstring& v = a[++i];
            wstring t;
            if (k == L"/software") o.software = v;
            else if (k == L"/report") o.report = v;
            else if (k == L"/export") o.exportTo = v;
            else if (ReadText(v, t)) o.listed += L" " + t;
            else o.error = L"Couldn't read " + v;
        } else if (k == L"/transform" || k == L"/compare" || k == L"/snapshot" || k == L"/diff") {
            const size_t need = k == L"/diff" ? 2 : 1;
            o.page = pgInspect;
            o.scripted = o.scripted || k == L"/snapshot" || k == L"/diff";
            if (i + need >= a.size()) { o.error = k + (need == 2 ? L" needs two files after it." : L" needs a file after it."); break; }
            if (need == 2) { o.inspect.diffA = a[i + 1]; o.inspect.diffB = a[i + 2]; }
            else if (k == L"/transform") o.inspect.transforms.push_back(a[i + 1]);
            else (k == L"/compare" ? o.inspect.compare : o.inspect.snapshot) = a[i + 1];
            i += need;
        } else if (!k.empty() && k[0] == L'/') o.error = L"Unknown option: " + a[i];
        else if (!k.empty()) o.words.push_back(a[i]);
    }
    auto installer = [](const wstring& w) { return EndsWith(w, L".msi") || EndsWith(w, L".exe") || EndsWith(w, L".mst") || EndsWith(w, L".msp"); };
    if (o.page < 0 && !o.words.empty() && installer(o.words[0]) && o.listed.empty() && o.software.empty()) o.page = pgInspect;
    if (o.page == pgInspect) {
        for (const wstring& w : o.words) if (EndsWith(w, L".mst")) o.inspect.transforms.push_back(w); else o.inspect.file = w;
        o.inspect.report = o.report;
    }
    if (o.page >= 0 || (o.words.empty() && o.listed.empty())) return o;
    if (o.reporting || !o.listed.empty() || !o.software.empty()) { o.page = pgReady; return o; }
    // Nothing said which page: a folder, a file, or PC names.
    const wstring& w = o.words[0];
    const DWORD at = GetFileAttributesW(w.c_str());
    const bool path = w.find_first_of(L"\\/:") != wstring::npos || (at != INVALID_FILE_ATTRIBUTES && w.find(L'.') != wstring::npos);
    o.page = o.exporting || (path && at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) ? pgFolders : path ? pgLogs : pgReady;
    return o;
}
static void Names(const Options& o, size_t from, vector<wstring>& pcs, vector<wstring>& rejected) {
    wstring t = o.listed;
    for (size_t i = from; i < o.words.size(); ++i) t += L" " + o.words[i];
    pcs = ParsePcNames(t, &rejected);
}
static void OpenFromArgs(const Options& o) {
    vector<wstring> pcs, rejected;
    switch (o.page) {
    case pgReady:   Names(o, 0, pcs, rejected); if (!pcs.empty() || !rejected.empty() || !o.software.empty()) ReadyOpen(pcs, o.software, rejected); break;
    case pgStage:   Names(o, 1, pcs, rejected); StageOpen(o.words.empty() ? wstring() : o.words[0], pcs); break;
    case pgDoctor:  if (!o.words.empty()) DoctorOpen(CleanPcName(o.words[0])); break;
    case pgLogs:    if (!o.words.empty()) LogsOpen(o.words); break;
    case pgInspect: InspectOpen(o.inspect); break;
    case pgFolders: if (!o.words.empty()) FoldersOpen(o.words[0]); break;
    default: break;
    }
    if (!o.error.empty()) PageStatus(g_current, o.error);
}
static HWND OpenWindow(int show) {
    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);
    g_dpi = static_cast<int>(GetDpiForSystem());
    WNDCLASSEXW c = {};
    c.cbSize = sizeof c;
    c.lpfnWndProc = WndProc;
    c.hInstance = g_inst;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
    c.hIconSm = static_cast<HICON>(LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    c.lpszClassName = L"PCToolkitWindow";
    RegisterClassExW(&c);
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int w = std::min(S(g_set.width), static_cast<int>(wa.right - wa.left)), h = std::min(S(g_set.height), static_cast<int>(wa.bottom - wa.top));
    HWND wnd = CreateWindowExW(0, c.lpszClassName, TEXT(APP_NAME), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, w, h, nullptr, nullptr, g_inst, nullptr);
    if (!wnd) return nullptr;
    RestorePlace(wnd);
    ShowWindow(wnd, g_set.maximized && show != SW_SHOWMINIMIZED && show != SW_MINIMIZE && show != SW_SHOWMINNOACTIVE ? SW_SHOWMAXIMIZED : show);
    return wnd;
}

static int Run(int show) {
    SetErrorMode(SEM_FAILCRITICALERRORS);           // no "insert a disk" prompts
    WSADATA wsa;
    const bool net = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    const Options o = ParseArgs(CommandLineArgs());
    // Never open a window in these modes: a script would wait for it forever.
    if (o.exporting) return o.error.empty() && o.words.size() == 1 && !o.exportTo.empty() ? FoldersExport(o.words[0], o.exportTo) : 3;
    if (o.page == pgInspect && (o.reporting || o.scripted)) return o.error.empty() ? InspectReport(o.inspect) : 2;
    const bool brought = LoadSettings();
    if (o.reporting) {
        vector<wstring> pcs, rejected;
        Names(o, 0, pcs, rejected);
        return net && o.error.empty() && !pcs.empty() ? ReadyReport(pcs, rejected, o.software, o.report) : 2;
    }
    if (!net) { MessageBoxW(nullptr, L"Windows networking couldn't be started.", TEXT(APP_NAME), MB_ICONERROR); return 2; }

    g_page[pgReady] = kReady; g_page[pgStage] = kStage; g_page[pgDoctor] = kDoctor; g_page[pgLogs] = kLogs; g_page[pgFolders] = kFolders; g_page[pgMedia] = kMedia; g_page[pgInspect] = kInspect;
    if (!OpenWindow(show)) return 2;
    ShowPage(o.page >= 0 ? o.page : g_set.page);
    UpdateWindow(g_main);
    if (g_setBroken) PageStatus(g_current, L"PCToolkit.json has a mistake, so default settings are in use. Press Settings to put it right.");
    else if (brought) PageStatus(g_current, L"The settings from your separate programs were brought over.");
    OpenFromArgs(o);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        Page& p = g_page[g_current];
        if (msg.message == WM_KEYDOWN) {
            const bool ctrl = GetKeyState(VK_CONTROL) < 0, plain = GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_MENU) >= 0;
            if (ctrl && plain && msg.wParam >= '1' && msg.wParam < '1' + pgCount) { ShowPage(static_cast<int>(msg.wParam - '1')); continue; }
            if (ctrl && plain && msg.wParam == 'D') { ToggleTheme(); continue; }
            if (msg.wParam == VK_RETURN && (SendMessageW(msg.hwnd, WM_GETDLGCODE, 0, 0) & DLGC_BUTTON)) { SendMessageW(msg.hwnd, BM_CLICK, 0, 0); continue; }
        }
        if (p.key && p.key(msg)) continue;
        // Tab goes through everything, the other dialog keys stay within the page.
        const bool tab = msg.message == WM_KEYDOWN && msg.wParam == VK_TAB;
        if (IsDialogMessageW(!tab && IsChild(p.wnd, msg.hwnd) ? p.wnd : g_main, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

int WINAPI wWinMain(_In_ HINSTANCE inst, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int show) {
    g_inst = inst;
    const int code = Run(show);
    // Settings are already saved. Leave at once, even if a thread is still waiting on a slow PC.
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
    return code;
}
