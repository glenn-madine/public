// ui.cpp - The look every page shares: colours, fonts, buttons, lists, dialogs and the PC menu.

#include "common.h"
#include <dwmapi.h>

static const Theme kDark  = { RGB(30, 32, 36), RGB(39, 42, 47), RGB(230, 232, 235), RGB(155, 161, 170), RGB(86, 168, 245), RGB(12, 24, 38), RGB(62, 66, 73), RGB(52, 56, 63), RGB(38, 79, 120), RGB(110, 206, 130), RGB(240, 190, 90), RGB(250, 125, 120) };
static const Theme kLight = { RGB(243, 244, 246), RGB(255, 255, 255), RGB(28, 31, 35), RGB(94, 100, 109), RGB(0, 95, 184), RGB(255, 255, 255), RGB(208, 212, 218), RGB(229, 232, 236), RGB(196, 222, 245), RGB(20, 115, 50), RGB(145, 85, 0), RGB(185, 30, 30) };
const Theme& T() { return g_set.dark ? kDark : kLight; }

HINSTANCE g_inst;
HWND g_main;
int g_dpi = 96;
HFONT g_font, g_bold, g_big, g_mono;
HBRUSH g_bgBrush, g_panelBrush;

COLORREF ToneColor(Tone t) {
    return t == Tone::Good ? T().good : t == Tone::Warn ? T().warn : t == Tone::Bad ? T().bad : t == Tone::Muted ? T().muted : T().text;
}
bool HighContrast() {
    HIGHCONTRASTW hc = { sizeof hc, 0, nullptr };
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}

// Dark menus need two uxtheme functions that have no name (Windows 10 1903 and later).
// Without them the menus just stay light.
static void DarkMenus(bool dark) {
    typedef LONG(WINAPI* VersionFn)(OSVERSIONINFOW*);
    OSVERSIONINFOW v = {};
    v.dwOSVersionInfoSize = sizeof v;
    const VersionFn version = reinterpret_cast<VersionFn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
    if (!version || version(&v) != 0 || v.dwBuildNumber < 18362) return;
    const HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    typedef int(WINAPI* ModeFn)(int);
    typedef void(WINAPI* FlushFn)();
    const ModeFn mode = ux ? reinterpret_cast<ModeFn>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(135)))) : nullptr;
    const FlushFn flush = ux ? reinterpret_cast<FlushFn>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(136)))) : nullptr;
    if (mode) mode(dark ? 2 : 3);                   // always dark : always light
    if (flush) flush();
}
void DarkTitle(HWND h) {
    const BOOL dark = g_set.dark;
    if (FAILED(DwmSetWindowAttribute(h, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark)))
        DwmSetWindowAttribute(h, 19 /* the same, before Windows 10 2004 */, &dark, sizeof dark);
}
void ApplyColours() {
    for (HBRUSH b : { g_bgBrush, g_panelBrush }) if (b) DeleteObject(b);
    g_bgBrush = CreateSolidBrush(T().bg);
    g_panelBrush = CreateSolidBrush(T().panel);
    DarkTitle(g_main);
    DarkMenus(g_set.dark);
}
void MakeFonts() {
    for (HFONT f : { g_font, g_bold, g_big, g_mono }) if (f) DeleteObject(f);
    auto make = [](int px, int weight, const wchar_t* face) { return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face); };
    g_font = make(13, FW_NORMAL, L"Segoe UI");
    g_bold = make(13, FW_SEMIBOLD, L"Segoe UI");
    g_big  = make(18, FW_SEMIBOLD, L"Segoe UI");
    g_mono = make(13, FW_NORMAL, L"Consolas");
}
void SetFonts(HWND parent) {
    for (HWND c = GetWindow(parent, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), FALSE);
        wchar_t cls[16] = L"";
        GetClassNameW(c, cls, 16);
        if (_wcsicmp(cls, L"Edit") == 0) SendMessageW(c, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(6), S(6)));
    }
}

wstring WindowText(HWND h) {
    const int n = GetWindowTextLengthW(h);
    vector<wchar_t> b(static_cast<size_t>(n) + 1);
    GetWindowTextW(h, b.data(), n + 1);
    return b.data();
}
RECT InParent(HWND h) {
    RECT r;
    GetWindowRect(h, &r);
    MapWindowPoints(nullptr, GetParent(h), reinterpret_cast<POINT*>(&r), 2);
    return r;
}
int Ask(const wstring& text, UINT flags) { return MessageBoxW(GetLastActivePopup(g_main), text.c_str(), TEXT(APP_NAME), flags); }
bool CopyText(const wstring& t) {
    bool ok = false;
    for (int i = 0; i < 5 && !ok; ++i) { ok = OpenClipboard(g_main) != FALSE; if (!ok) Sleep(30); }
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
bool Launch(const wstring& file, const wstring& args) {
    if (OnNetwork(file)) {                          // a PC that is off can take half a minute to say so
        std::thread([=] {
            const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            SHELLEXECUTEINFOW x = {};
            x.cbSize = sizeof x;
            x.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            x.lpVerb = L"open";
            x.lpFile = file.c_str();
            x.lpParameters = args.empty() ? nullptr : args.c_str();
            x.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&x)) Say(L"Couldn't open " + file + L": " + LastError());
            if (SUCCEEDED(co)) CoUninitialize();
        }).detach();
        PageStatus(CurrentPage(), L"Opening " + file + L"...");
        return true;
    }
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(g_main, L"open", file.c_str(), args.empty() ? nullptr : args.c_str(), nullptr, SW_SHOWNORMAL)) > 32) return true;
    PageStatus(CurrentPage(), L"Couldn't open " + file + L": " + LastError());
    return false;
}
bool BrowseFor(bool folder, const wchar_t* title, const wstring& start, wstring& path) {
    Com<IFileOpenDialog> d;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, reinterpret_cast<void**>(d.Put())))) return false;
    DWORD o = 0;
    d->GetOptions(&o);
    d->SetOptions(o | FOS_FORCEFILESYSTEM | (folder ? FOS_PICKFOLDERS : 0u));
    d->SetTitle(title);
    Com<IShellItem> at, item;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_IShellItem, reinterpret_cast<void**>(at.Put())))) d->SetFolder(at.Get());
    if (FAILED(d->Show(GetLastActivePopup(g_main))) || FAILED(d->GetResult(item.Put()))) return false;
    PWSTR p = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) || !p) return false;
    path = p;
    CoTaskMemFree(p);
    return true;
}
bool SaveAs(const wchar_t* filter, const wchar_t* ext, const wchar_t* name, wstring& path, DWORD* chosen) {
    vector<wchar_t> file(32768, 0);
    lstrcpynW(file.data(), name, 260);
    OPENFILENAMEW o = {};
    o.lStructSize = sizeof o;
    o.hwndOwner = g_main;
    o.lpstrFilter = filter;
    o.lpstrFile = file.data();
    o.nMaxFile = static_cast<DWORD>(file.size());
    o.lpstrDefExt = ext;
    o.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&o)) return false;
    path = file.data();
    if (chosen) *chosen = o.nFilterIndex;
    return true;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void Fill(HDC dc, const RECT& r, COLORREF c) {
    if (r.right <= r.left || r.bottom <= r.top) return;
    SetBkColor(dc, c);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, nullptr, 0, nullptr);
}
void Frame(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FrameRect(dc, &r, b);
    DeleteObject(b);
}
void DrawTextIn(HDC dc, const wstring& s, RECT r, COLORREF c, UINT flags) {
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s.c_str(), static_cast<int>(s.size()), &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | flags);
}
void DrawChevron(HDC dc, int cx, int cy, int dir, COLORREF c) {
    const int a = S(4), b = S(2), s = dir == 2 ? -1 : 1;
    const POINT right[3] = { { cx - b, cy - a }, { cx + b, cy }, { cx - b, cy + a } }, other[3] = { { cx - a, cy - b * s }, { cx, cy + b * s }, { cx + a, cy - b * s } };
    HPEN pen = CreatePen(PS_SOLID, std::max(1, S(3) / 2), c);
    HGDIOBJ old = SelectObject(dc, pen);
    Polyline(dc, dir == 0 ? right : other, 3);
    SelectObject(dc, old);
    DeleteObject(pen);
}

// ---------------------------------------------------------------------------
// Buttons and text boxes
// ---------------------------------------------------------------------------

HWND MakeControl(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
    return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, 0, 0, 10, 10, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_inst, nullptr);
}
static const LONG_PTR kOn = 0x100;                  // a button's kind and tick are kept with the button
HWND MakeButton(HWND parent, const wchar_t* text, int id, ButtonKind kind) {
    HWND b = MakeControl(parent, L"BUTTON", text, BS_OWNERDRAW, id);
    SetWindowLongPtrW(b, GWLP_USERDATA, kind);
    return b;
}
bool Checked(HWND b) { return (GetWindowLongPtrW(b, GWLP_USERDATA) & kOn) != 0; }
void SetChecked(HWND b, bool on) {
    if (Checked(b) == on) return;
    SetWindowLongPtrW(b, GWLP_USERDATA, GetWindowLongPtrW(b, GWLP_USERDATA) ^ kOn);
    InvalidateRect(b, nullptr, FALSE);
}
void DrawButton(const DRAWITEMSTRUCT* d) {
    RECT r = d->rcItem;
    const ButtonKind kind = static_cast<ButtonKind>(GetWindowLongPtrW(d->hwndItem, GWLP_USERDATA) & 0xFF);
    const bool off = (d->itemState & ODS_DISABLED) != 0, down = (d->itemState & ODS_SELECTED) != 0, primary = kind == btPrimary;
    const wstring t = WindowText(d->hwndItem);
    // What is behind the button: a page may have put it on a panel.
    const LRESULT behind = SendMessageW(GetParent(d->hwndItem), WM_CTLCOLORBTN, reinterpret_cast<WPARAM>(d->hDC), reinterpret_cast<LPARAM>(d->hwndItem));
    FillRect(d->hDC, &r, behind ? reinterpret_cast<HBRUSH>(behind) : g_bgBrush);
    SetBkMode(d->hDC, TRANSPARENT);
    HGDIOBJ of = SelectObject(d->hDC, primary ? g_bold : g_font);
    if (kind == btCheck) {
        const int b = S(16);
        const bool on = Checked(d->hwndItem) && !off;
        const RECT box = { r.left + S(1), (r.top + r.bottom - b) / 2, r.left + S(1) + b, (r.top + r.bottom - b) / 2 + b };
        Fill(d->hDC, box, on ? T().accent : T().panel);
        Frame(d->hDC, box, on ? T().accent : off ? T().line : T().muted);
        if (on) {
            HPEN pen = CreatePen(PS_SOLID, std::max(2, S(2)), T().onAccent);
            HGDIOBJ op = SelectObject(d->hDC, pen);
            MoveToEx(d->hDC, box.left + S(3), box.top + S(8), nullptr);
            LineTo(d->hDC, box.left + S(7), box.top + S(12));
            LineTo(d->hDC, box.left + S(13), box.top + S(4));
            SelectObject(d->hDC, op);
            DeleteObject(pen);
        }
        r.left = box.right + S(8);
        DrawTextIn(d->hDC, t, r, off ? T().muted : T().text);
    } else {
        COLORREF fill = primary && !off ? T().accent : T().button;
        if (down) fill = RGB(GetRValue(fill) * 85 / 100, GetGValue(fill) * 85 / 100, GetBValue(fill) * 85 / 100);
        HBRUSH b = CreateSolidBrush(fill);
        HPEN p = CreatePen(PS_SOLID, 1, primary && !off ? fill : T().line);
        HGDIOBJ ob = SelectObject(d->hDC, b), op = SelectObject(d->hDC, p);
        RoundRect(d->hDC, r.left, r.top, r.right, r.bottom, S(6), S(6));
        SelectObject(d->hDC, ob);
        SelectObject(d->hDC, op);
        DeleteObject(b);
        DeleteObject(p);
        RECT x = r;
        if (kind == btMenu) { x.right -= S(14); DrawChevron(d->hDC, x.right - S(1), (r.top + r.bottom) / 2, 1, T().muted); x.right -= S(4); }
        DrawTextIn(d->hDC, t, x, off ? T().muted : primary ? T().onAccent : T().text, DT_CENTER);
        InflateRect(&r, -S(3), -S(3));
    }
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) { SetTextColor(d->hDC, T().text); SetBkColor(d->hDC, T().bg); DrawFocusRect(d->hDC, &r); }
    SelectObject(d->hDC, of);
}
void Enable(HWND c, bool on, HWND instead) {
    if ((IsWindowEnabled(c) != FALSE) == on) return;
    if (!on) {
        if (GetFocus() == c) SetFocus(instead);
        for (Page& p : g_page) if (p.lastFocus == c) p.lastFocus = instead;
    }
    EnableWindow(c, on);
    InvalidateRect(c, nullptr, FALSE);
}
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR enter) {
    if (m == WM_KEYDOWN && w == 'A' && GetKeyState(VK_CONTROL) < 0) { SendMessageW(h, EM_SETSEL, 0, -1); return 0; }
    if (m == WM_CHAR && w == 1) return 0;
    if ((m == WM_KEYDOWN || m == WM_CHAR) && w == VK_ESCAPE) return 0;      // a multi-line box would close the whole window
    if (enter) {
        if (m == WM_GETDLGCODE && w == VK_RETURN) return DLGC_WANTALLKEYS | DefSubclassProc(h, m, w, l);
        if (m == WM_KEYDOWN && w == VK_RETURN) { SendMessageW(GetParent(h), WM_COMMAND, enter, 0); return 0; }
        if (m == WM_CHAR && w == VK_RETURN) return 0;
    }
    return DefSubclassProc(h, m, w, l);
}
void SetUpEdit(HWND edit, int enterCommand) { SetWindowSubclass(edit, EditProc, 1, static_cast<DWORD_PTR>(enterCommand)); }
void ThemeScroll(HWND h) { SetWindowTheme(h, g_set.dark ? L"DarkMode_Explorer" : L"Explorer", nullptr); }

// ---------------------------------------------------------------------------
// A text box with a history
// ---------------------------------------------------------------------------

static LRESULT CALLBACK HistoryProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR ref) {
    History& b = *reinterpret_cast<History*>(ref);
    // Only ask whether the list is open while handling these messages. The question itself comes
    // through here too, so asking for every message would never end.
    switch (m) {
    case WM_MOUSEWHEEL:
        if (!b.Open()) return 0;                    // scrolling must not quietly pick another entry
        break;
    case WM_KEYDOWN:
        if (h == b.Box()) break;
        if (w == 'A' && GetKeyState(VK_CONTROL) < 0) { SendMessageW(h, EM_SETSEL, 0, -1); return 0; }
        if (w == VK_DELETE && b.Open() && SendMessageW(b.Box(), CB_GETCURSEL, 0, 0) >= 0) { b.ForgetPointed(); return 0; }
        if (w == VK_RETURN && b.Enter() && !b.Open()) { SendMessageW(GetParent(b.Box()), WM_COMMAND, static_cast<WPARAM>(b.Enter()), 0); return 0; }
        break;
    case WM_CHAR:
        if (h != b.Box() && (w == 1 || (w == VK_RETURN && !b.Open()))) return 0;        // no beep. With the list open, Enter chooses
        break;
    case WM_GETDLGCODE:
        if (h != b.Box() && w == VK_RETURN && b.Enter()) return DLGC_WANTALLKEYS | DefSubclassProc(h, m, w, l);
        break;
    default: break;
    }
    return DefSubclassProc(h, m, w, l);
}
HWND History::Make(HWND parent, int id, int enterCommand) {
    enter_ = enterCommand;
    box_ = MakeControl(parent, L"COMBOBOX", L"", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL, id);
    SendMessageW(box_, CB_LIMITTEXT, 32000, 0);
    for (HWND h : { box_, Part(false) }) SetWindowSubclass(h, HistoryProc, 3, reinterpret_cast<DWORD_PTR>(this));
    return box_;
}
HWND History::Part(bool list) const {
    COMBOBOXINFO i = {};
    i.cbSize = sizeof i;
    return !GetComboBoxInfo(box_, &i) ? nullptr : list ? i.hwndList : i.hwndItem;
}
void History::Look() {
    ThemeScroll(Part(true));
    SetWindowTheme(box_, g_set.dark ? L"DarkMode_CFD" : nullptr, nullptr);
    SendMessageW(box_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(20));
    Fill();
}
vector<wstring> History::Items() const {
    vector<wstring> v;
    for (size_t at = 0; at < items_.size() && v.size() < static_cast<size_t>(most_);) {
        const size_t e = std::min(items_.find(L'|', at), items_.size());
        if (e > at) v.push_back(items_.substr(at, e - at));
        at = e + 1;
    }
    return v;
}
void History::Keep(const vector<wstring>& v) {
    wstring t;
    for (size_t i = 0; i < v.size() && i < static_cast<size_t>(most_); ++i) t += (i ? L"|" : L"") + v[i];
    if (t == items_) return;
    items_ = t;
    SaveSettings();
}
void History::Fill() {
    const wstring typed = WindowText(box_);
    const DWORD sel = static_cast<DWORD>(SendMessageW(box_, CB_GETEDITSEL, 0, 0));
    SendMessageW(box_, CB_RESETCONTENT, 0, 0);
    int wide = 0;
    HDC dc = GetDC(box_);
    HGDIOBJ old = SelectObject(dc, g_font);
    for (const wstring& s : Items()) {
        SIZE z = {};
        SendMessageW(box_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s.c_str()));
        GetTextExtentPoint32W(dc, s.c_str(), static_cast<int>(s.size()), &z);
        wide = std::max(wide, static_cast<int>(z.cx));
    }
    SelectObject(dc, old);
    ReleaseDC(box_, dc);
    SendMessageW(box_, CB_SETDROPPEDWIDTH, static_cast<WPARAM>(std::min(wide + S(30), S(900))), 0);     // long paths can be read in full
    SetWindowTextW(box_, typed.c_str());
    SendMessageW(box_, CB_SETEDITSEL, 0, static_cast<LPARAM>(sel));
}
void History::Add(const wstring& path) {
    if (!most_) return;
    vector<wstring> v = Items();
    v.erase(std::remove_if(v.begin(), v.end(), [&](const wstring& s) { return Lower(s) == Lower(path); }), v.end());
    v.insert(v.begin(), path);
    Keep(v);
    if (!Open()) Fill();                            // an open list is brought up to date when it is next opened
}
void History::Trim() { Keep(Items()); }
void History::ForgetPointed() {
    const LRESULT i = SendMessageW(box_, CB_GETCURSEL, 0, 0);
    if (i < 0) return;
    vector<wchar_t> b(static_cast<size_t>(SendMessageW(box_, CB_GETLBTEXTLEN, static_cast<WPARAM>(i), 0)) + 1);
    SendMessageW(box_, CB_GETLBTEXT, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(b.data()));
    vector<wstring> v = Items();
    v.erase(std::remove(v.begin(), v.end(), wstring(b.data())), v.end());
    Keep(v);
    SendMessageW(box_, CB_DELETESTRING, static_cast<WPARAM>(i), 0);
    SetWindowTextW(box_, L"");
    if (v.empty()) SendMessageW(box_, CB_SHOWDROPDOWN, FALSE, 0);
}

// ---------------------------------------------------------------------------
// Lists
// ---------------------------------------------------------------------------

// Paints the column headings in the current theme, with the sort arrow.
static LRESULT CALLBACK HeadingProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    const NMHDR* n = m == WM_NOTIFY ? reinterpret_cast<NMHDR*>(l) : nullptr;
    if (!n || n->code != NM_CUSTOMDRAW || n->hwndFrom != ListView_GetHeader(h) || HighContrast()) return DefSubclassProc(h, m, w, l);
    const NMCUSTOMDRAW* c = reinterpret_cast<NMCUSTOMDRAW*>(l);
    if (c->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
    if (c->dwDrawStage == CDDS_POSTPAINT) {         // the strip right of the last column
        RECT all, last = {};
        GetClientRect(n->hwndFrom, &all);
        Header_GetItemRect(n->hwndFrom, Header_OrderToIndex(n->hwndFrom, Header_GetItemCount(n->hwndFrom) - 1), &last);
        all.left = last.right;
        Fill(c->hdc, all, T().button);
        return 0;
    }
    if (c->dwDrawStage != CDDS_ITEMPREPAINT) return DefSubclassProc(h, m, w, l);
    wchar_t text[80] = L"";
    HDITEMW it = {};
    it.mask = HDI_TEXT | HDI_FORMAT;
    it.pszText = text;
    it.cchTextMax = 80;
    Header_GetItem(n->hwndFrom, static_cast<int>(c->dwItemSpec), &it);
    RECT r = c->rc;
    Fill(c->hdc, r, (c->uItemState & CDIS_SELECTED) ? T().line : T().button);
    Fill(c->hdc, { r.right - 1, r.top + S(4), r.right, r.bottom - S(4) }, T().line);
    const bool right = (it.fmt & HDF_JUSTIFYMASK) == HDF_RIGHT;
    r.left += S(7);
    r.right -= S(7);
    if (it.fmt & (HDF_SORTUP | HDF_SORTDOWN)) {
        DrawChevron(c->hdc, right ? r.left + S(4) : r.right - S(4), (r.top + r.bottom) / 2, it.fmt & HDF_SORTDOWN ? 1 : 2, T().accent);
        if (right) r.left += S(12); else r.right -= S(12);
    }
    HGDIOBJ old = SelectObject(c->hdc, g_font);
    DrawTextIn(c->hdc, text, r, T().muted, right ? DT_RIGHT : DT_LEFT);
    SelectObject(c->hdc, old);
    return CDRF_SKIPDEFAULT;
}
HWND MakeList(HWND parent, const wchar_t* name, DWORD style, int id, const Column* cols, int count) {
    HWND l = MakeControl(parent, WC_LISTVIEWW, name, LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS | style, id);
    ListView_SetExtendedListViewStyle(l, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    for (int i = 0; i < count; ++i) {
        LVCOLUMNW c = {};
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM | LVCF_FMT;
        c.fmt = cols[i].right ? LVCFMT_RIGHT : LVCFMT_LEFT;
        c.cx = S(cols[i].width);
        c.pszText = const_cast<wchar_t*>(cols[i].name);
        c.iSubItem = i;
        ListView_InsertColumn(l, i, &c);
    }
    SetWindowSubclass(l, HeadingProc, 1, 0);
    return l;
}
void ScaleColumns(HWND list, int old) {
    if (old == g_dpi) return;
    const int n = Header_GetItemCount(ListView_GetHeader(list));
    for (int i = 0; i < n; ++i) ListView_SetColumnWidth(list, i, MulDiv(ListView_GetColumnWidth(list, i), g_dpi, old));
}
void SetSortArrow(HWND list, int col, bool down) {
    HWND h = ListView_GetHeader(list);
    for (int i = 0, n = Header_GetItemCount(h); i < n; ++i) {
        HDITEMW it = {};
        it.mask = HDI_FORMAT;
        Header_GetItem(h, i, &it);
        it.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == col) it.fmt |= down ? HDF_SORTDOWN : HDF_SORTUP;
        Header_SetItem(h, i, &it);
    }
}
void ThemeList(HWND l) {
    ThemeScroll(l);
    ListView_SetBkColor(l, T().panel);
    ListView_SetTextBkColor(l, CLR_NONE);
    ListView_SetTextColor(l, T().text);
}
vector<int> SelectedRows(HWND list, size_t rows) {
    vector<int> v;
    for (int i = -1; (i = ListView_GetNextItem(list, i, LVNI_SELECTED)) >= 0;) if (static_cast<size_t>(i) < rows) v.push_back(i);
    return v;
}
void ClearSelection(HWND list) { ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED); }
POINT MenuPoint(HWND list, int row, POINT pt) {
    if (pt.x != -1 || pt.y != -1) return pt;
    RECT r = {};
    ListView_GetItemRect(list, row, &r, LVIR_LABEL);
    pt = { r.left + S(20), r.bottom };
    ClientToScreen(list, &pt);
    return pt;
}
LRESULT DrawListRow(NMLVCUSTOMDRAW* c, size_t rows, const std::function<Tone(size_t, int, bool&)>& style) {
    if (HighContrast()) return CDRF_DODEFAULT;
    if (c->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    const size_t i = c->nmcd.dwItemSpec;
    if (i >= rows) return CDRF_DODEFAULT;
    const bool sel = ListView_GetItemState(c->nmcd.hdr.hwndFrom, static_cast<int>(i), LVIS_SELECTED) != 0;
    if (c->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
        if (sel) { c->nmcd.uItemState &= ~static_cast<UINT>(CDIS_SELECTED); Fill(c->nmcd.hdc, c->nmcd.rc, T().selected); }
        return CDRF_NOTIFYSUBITEMDRAW;
    }
    if (c->nmcd.dwDrawStage != (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) return CDRF_DODEFAULT;
    bool bold = false;
    c->clrText = ToneColor(style(i, c->iSubItem, bold));
    c->clrTextBk = sel ? T().selected : T().panel;
    SelectObject(c->nmcd.hdc, bold ? g_bold : g_font);
    return CDRF_NEWFONT;
}

// ---------------------------------------------------------------------------
// Other programs, and the menu for one or more PCs
// ---------------------------------------------------------------------------

// For buttons and menus, which can't wait. A file on the network is looked up in the background, at
// most every 30 seconds, and counts as there until that says otherwise.
static bool SeemsThere(const wstring& path) {
    if (!OnNetwork(path)) return FileExists(path);
    struct Seen { bool there = true, asking = false; ULONGLONG at = 0; };
    static std::mutex s_lock;
    static std::map<wstring, Seen> s_seen;
    std::lock_guard<std::mutex> g(s_lock);
    Seen& s = s_seen[path];
    if (!s.asking && (!s.at || GetTickCount64() - s.at > 30000)) {
        s.asking = true;
        std::thread([path] {
            const bool there = FileExists(path);
            std::lock_guard<std::mutex> g2(s_lock);
            Seen& x = s_seen[path];
            x.there = there; x.asking = false; x.at = GetTickCount64();
        }).detach();
    }
    return s.there;
}
wstring PsExecForNow() {
    if (g_set.psexecPath.empty()) return FindPsExec(wstring());
    return SeemsThere(g_set.psexecPath) ? g_set.psexecPath : wstring();
}
bool PsExecAccepted() {
    for (const wchar_t* k : { L"Software\\Sysinternals\\PsExec", L"Software\\Sysinternals" }) {
        DWORD v = 0, cb = sizeof v;
        if (RegGetValueW(HKEY_CURRENT_USER, k, L"EulaAccepted", RRF_RT_REG_DWORD, nullptr, &v, &cb) == 0 && v) return true;
    }
    return false;
}
void AcceptDrops(HWND h) {
    DragAcceptFiles(h, TRUE);
    // Run as administrator, Windows otherwise throws away what Explorer drops here.
    const UINT kCopyGlobalData = 0x0049;
    for (UINT m : { static_cast<UINT>(WM_DROPFILES), static_cast<UINT>(WM_COPYDATA), kCopyGlobalData }) ChangeWindowMessageFilterEx(h, m, MSGFLT_ALLOW, nullptr);
}
wstring FindPsExec(const wstring& configured) {
    if (!configured.empty()) return FileExists(configured) ? configured : wstring();
    wchar_t b[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, b, MAX_PATH);
    const wstring dir = n && n < MAX_PATH ? wstring(b).substr(0, wstring(b).rfind(L'\\') + 1) : wstring();
    if (!dir.empty()) for (const wchar_t* e : { L"PsExec64.exe", L"PsExec.exe" }) if (FileExists(dir + e)) return dir + e;
    for (const wchar_t* e : { L"PsExec64.exe", L"PsExec.exe" }) {
        n = SearchPathW(nullptr, e, nullptr, MAX_PATH, b, nullptr);
        if (n && n < MAX_PATH) return b;
    }
    return wstring();
}
bool IsElevated() {
    HANDLE t = nullptr;
    TOKEN_ELEVATION e = {};
    DWORD n = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    GetTokenInformation(t, TokenElevation, &e, sizeof e, &n);
    CloseHandle(t);
    return e.TokenIsElevated != 0;
}
wstring FindRemoteControl() {
    if (!g_set.remoteControlViewer.empty()) return SeemsThere(g_set.remoteControlViewer) ? g_set.remoteControlViewer : wstring();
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

enum { idpReady = 900, idpStage, idpDoctor, idpLogs, idpFolders, idpRemote, idpRdp, idpShare, idpDest, idpCopy };
void AppendPcMenu(HMENU m, const vector<wstring>& pcs, int fromPage) {
    const UINT any = pcs.empty() ? MF_GRAYED : MF_STRING, one = pcs.size() == 1 ? MF_STRING : MF_GRAYED;
    const bool viewer = !FindRemoteControl().empty();
    auto page = [&](int p, UINT on, int id, const wchar_t* text) { if (p != fromPage) AppendMenuW(m, on, static_cast<UINT_PTR>(id), text); };
    page(pgReady, any, idpReady, L"Check if ready");
    page(pgStage, any, idpStage, pcs.size() > 1 ? L"Stage files to these PCs" : L"Stage files to this PC");
    page(pgDoctor, one, idpDoctor, L"Examine the MECM client");
    page(pgLogs, one, idpLogs, L"Client logs");
    page(pgFolders, one, idpFolders, L"Folder sizes on C$");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, viewer ? one : MF_GRAYED, idpRemote, viewer ? L"MECM Remote Control" : L"MECM Remote Control (CmRcViewer.exe not found)");
    AppendMenuW(m, one, idpRdp, L"Remote Desktop");
    AppendMenuW(m, one, idpShare, L"Open C$");
    AppendMenuW(m, one, idpDest, (L"Open " + g_set.stage.destFolder.substr(0, 1) + L"$" + g_set.stage.destFolder.substr(2)).c_str());
    AppendMenuW(m, any, idpCopy, pcs.size() > 1 ? L"Copy PC names" : L"Copy PC name");
}
bool PcMenuCommand(int cmd, const vector<wstring>& pcs) {
    if (cmd < idpReady || cmd > idpCopy || pcs.empty()) return false;
    const wstring& pc = pcs[0];
    switch (cmd) {
    case idpReady:   ReadyOpen(pcs); break;
    case idpStage:   StageOpen(L"", pcs); break;
    case idpDoctor:  DoctorOpen(pc); break;
    case idpLogs:    LogsOpenPc(pc); break;
    case idpFolders: FoldersOpen(IsThisPc(pc) ? wstring(L"C:\\") : L"\\\\" + pc + L"\\C$"); break;
    case idpRemote:  Launch(FindRemoteControl(), pc); break;
    case idpRdp:     Launch(L"mstsc.exe", L"/v:" + pc); break;
    case idpShare:   Launch(FromHere(pc, L"C:\\")); break;
    case idpDest:    Launch(FromHere(pc, g_set.stage.destFolder)); break;
    case idpCopy: {
        wstring t;
        for (const wstring& p : pcs) t += (t.empty() ? L"" : L"\r\n") + p;
        PageStatus(CurrentPage(), CopyText(t) ? L"Copied." : L"The clipboard is busy. Try again.");
        break;
    }
    default: break;
    }
    return true;
}
