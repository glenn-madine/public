// media.cpp - The Software Media page: a list of the shares and web pages that hold installation media.
//
// The list is %USERPROFILE%\PCToolkit\SoftwareMedia.csv, with the columns Description and Location.
// It can be edited in Excel as well. It is read again before every change, so neither side's work is lost.

#include "common.h"
#include <shlwapi.h>

namespace {

struct Item { wstring name, place; };
bool operator==(const Item& a, const Item& b) { return a.name == b.name && a.place == b.place; }

enum { cName, cPlace, cCount };
const Column kCols[cCount] = { { L"Description", 280, false }, { L"Location", 600, false } };
enum { idLaunch = 10, idAdd, idUpdate, idRemove, idList, idReload, idCopy };      // Enter and Esc arrive as 1 and 2

HWND g_wnd, g_launch, g_add, g_update, g_remove, g_list;
vector<Item> g_items;                               // in the order shown
FILETIME g_time = {};                               // of the file when it was last read or written
bool g_unread = false;                              // the file is there but can't be read: never write over it

wstring ListFile() { return DataFolder() + L"\\SoftwareMedia.csv"; }

// ---------------------------------------------------------------------------
// The file
// ---------------------------------------------------------------------------

vector<Item> Parse(const wstring& t) {
    vector<Item> out;
    vector<wstring> row(1);
    bool quoted = false;
    auto endRow = [&] {
        row.resize(2);
        const Item i = { Trim(row[0]), Trim(row[1]) };
        const bool heading = out.empty() && Lower(i.name) == L"description" && Lower(i.place) == L"location";
        if (!heading && (!i.name.empty() || !i.place.empty())) out.push_back(i);
        row.assign(1, wstring());
    };
    for (size_t i = 0; i < t.size(); ++i) {
        const wchar_t c = t[i];
        if (quoted) {
            if (c != L'"') row.back() += c < L' ' ? L' ' : c;
            else if (i + 1 < t.size() && t[i + 1] == L'"') { row.back() += c; ++i; }
            else quoted = false;
        }
        else if (c == L'"' && Trim(row.back()).empty()) { row.back().clear(); quoted = true; }
        else if (c == L',') row.emplace_back();
        else if (c == L'\n') endRow();
        else if (c != L'\r') row.back() += c < L' ' ? L' ' : c;
    }
    endRow();
    return out;
}
wstring Quoted(const wstring& s) {
    wstring q = L"\"";
    for (wchar_t c : s) q += c == L'"' ? wstring(L"\"\"") : wstring(1, c);
    return q + L"\"";
}
bool Changed() {
    const FILETIME t = Exists(ListFile()) ? FileTimeOf(ListFile()) : FILETIME{};
    return CompareFileTime(&t, &g_time) != 0;
}
bool Write() {
    wstring t = L"Description,Location\r\n";
    for (const Item& i : g_items) t += Quoted(i.name) + L"," + Quoted(i.place) + L"\r\n";
    const wstring f = ListFile(), tmp = f + L".tmp";
    if (!WriteText(tmp, t, CREATE_ALWAYS, true) || !MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const DWORD e = GetLastError();
        DeleteFileW(tmp.c_str());
        SetLastError(e);
        return false;
    }
    g_time = FileTimeOf(f);
    return true;
}

// ---------------------------------------------------------------------------
// The list
// ---------------------------------------------------------------------------

const Item* Selected() {
    const int i = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    return i >= 0 && static_cast<size_t>(i) < g_items.size() ? &g_items[static_cast<size_t>(i)] : nullptr;
}
void UpdateButtons() {
    const bool on = Selected() != nullptr;
    for (HWND b : { g_launch, g_update, g_remove }) Enable(b, on, g_list);
}
void Summary() {
    PageStatus(pgMedia, g_unread ? L"SoftwareMedia.csv can't be read right now. Is it open in another program? Press F5 to try again."
        : g_items.empty() ? wstring(L"The list is empty. Press Add to put in the first share or web address.") : CountText(g_items.size(), L"location"));
}
// Sorts, shows the list and selects 'pick' if it's there.
void Refresh(const Item* pick) {
    const Item want = pick ? *pick : Item();
    const bool byPlace = g_set.media.sortBy == cPlace, down = g_set.media.sortDown;
    std::stable_sort(g_items.begin(), g_items.end(), [&](const Item& a, const Item& b) {
        int c = byPlace ? StrCmpLogicalW(a.place.c_str(), b.place.c_str()) : StrCmpLogicalW(a.name.c_str(), b.name.c_str());
        if (down) c = -c;
        if (!c) c = byPlace ? StrCmpLogicalW(a.name.c_str(), b.name.c_str()) : StrCmpLogicalW(a.place.c_str(), b.place.c_str());
        return c < 0;
    });
    SetSortArrow(g_list, g_set.media.sortBy, down);
    ClearSelection(g_list);
    ListView_SetItemCountEx(g_list, static_cast<int>(g_items.size()), 0);
    const auto at = pick ? std::find(g_items.begin(), g_items.end(), want) : g_items.end();
    if (at != g_items.end()) {
        const int i = static_cast<int>(at - g_items.begin());
        ListView_SetItemState(g_list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(g_list, i, FALSE);
    }
    InvalidateRect(g_list, nullptr, FALSE);
    UpdateButtons();
    Summary();
}
void Load() {
    const Item* s = Selected();
    const Item keep = s ? *s : Item();
    const FILETIME t = Exists(ListFile()) ? FileTimeOf(ListFile()) : FILETIME{};
    wstring text;
    g_unread = Exists(ListFile()) && !ReadText(ListFile(), text);
    if (!g_unread) { g_items = Parse(text); g_time = t; }
    Refresh(s ? &keep : nullptr);
}
void LoadIfChanged() { if (g_unread || Changed()) Load(); }

// Makes one change to the list as it is in the file now, and saves it. Puts the list back if that fails.
bool Change(const std::function<void()>& edit, const Item* pick) {
    LoadIfChanged();
    const vector<Item> was = g_items;
    wstring why = L"The file can't be read.";
    bool ok = !g_unread;
    if (ok) { edit(); ok = Write(); if (!ok) why = LastError(); }
    if (!ok) {
        g_items = was;
        Ask(L"The list couldn't be saved. If SoftwareMedia.csv is open in Excel, close it there and try again.\n\n" + why, MB_ICONWARNING);
    }
    Refresh(ok ? pick : nullptr);
    return ok;
}
void SortBy(int col) {
    g_set.media.sortDown = col == g_set.media.sortBy && !g_set.media.sortDown;
    g_set.media.sortBy = col;
    const Item* s = Selected();
    const Item keep = s ? *s : Item();
    Refresh(s ? &keep : nullptr);
    SaveSettings();
}

// ---------------------------------------------------------------------------
// Add, update, remove, launch
// ---------------------------------------------------------------------------

// Tidies a typed location. Returns what is wrong with it, or blank. Only shares and web addresses are
// taken, so that launching a line can never start a program by its name.
wstring CheckPlace(wstring& p) {
    p = Trim(p);
    if (p.size() > 1 && p.front() == L'"' && p.back() == L'"') p = Trim(p.substr(1, p.size() - 2));     // pasted with "Copy as path"
    if (Lower(p.substr(0, 4)) == L"www.") p = L"https://" + p;
    static const wchar_t kWhat[] = L"Type a share, such as \\\\server\\folder, or a web address that starts with https:// or http://.";
    if (p.empty()) return kWhat;
    if (p.compare(0, 2, L"\\\\") == 0) {
        if (p.size() < 3 || p.find_first_of(L"\"<>|?*/") != wstring::npos || p[2] == L'\\' || p[2] == L'.') return L"That isn't a valid share. It should look like \\\\server\\folder.";
        return wstring();
    }
    const wstring k = Lower(p);
    const size_t at = k.compare(0, 8, L"https://") == 0 ? 8 : k.compare(0, 7, L"http://") == 0 ? 7 : 0;
    if (!at) return kWhat;
    if (k.size() == at || k[at] == L'/' || k.find_first_of(L" \"<>") != wstring::npos) return L"That isn't a valid web address. It can't contain spaces or quotes.";
    return wstring();
}

struct Edit { Item item, old; bool adding; };    // old: the line as it is in the list
INT_PTR CALLBACK EditBox(HWND d, UINT m, WPARAM w, LPARAM l) {
    Edit* e = reinterpret_cast<Edit*>(GetWindowLongPtrW(d, DWLP_USER));
    switch (m) {
    case WM_INITDIALOG: {
        e = reinterpret_cast<Edit*>(l);
        SetWindowLongPtrW(d, DWLP_USER, l);
        SetWindowTextW(d, e->adding ? L"Add software media" : L"Update software media");
        SetDlgItemTextW(d, IDOK, e->adding ? L"Add" : L"Update");
        SetWindowLongPtrW(GetDlgItem(d, IDOK), GWLP_USERDATA, btPrimary);
        for (int id : { IDC_NAME, IDC_PLACE }) {
            SendDlgItemMessageW(d, id, EM_SETLIMITTEXT, 2000, 0);
            SendDlgItemMessageW(d, id, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(4), S(4)));
        }
        SetDlgItemTextW(d, IDC_NAME, e->item.name.c_str());
        SetDlgItemTextW(d, IDC_PLACE, e->item.place.c_str());
        DarkTitle(d);
        RECT r, at;
        GetWindowRect(d, &r);
        GetWindowRect(g_main, &at);
        SetWindowPos(d, nullptr, (at.left + at.right - r.right + r.left) / 2, (at.top + at.bottom - r.bottom + r.top) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessageW(d, DM_REPOSITION, 0, 0);       // back onto the screen if the window hangs over its edge
        return TRUE;
    }
    case WM_CTLCOLORDLG: return reinterpret_cast<INT_PTR>(g_bgBrush);
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: case WM_CTLCOLORBTN: case WM_DRAWITEM: {
        LRESULT r = 0;
        PageMessage(pgMedia, d, m, w, l, r);
        if (m == WM_CTLCOLORSTATIC && GetDlgCtrlID(reinterpret_cast<HWND>(l)) == IDC_WRONG) SetTextColor(reinterpret_cast<HDC>(w), T().bad);
        return r;
    }
    case WM_COMMAND: {
        // Enter always arrives as OK, also when Cancel has the keyboard.
        if (LOWORD(w) == IDCANCEL || (LOWORD(w) == IDOK && GetFocus() == GetDlgItem(d, IDCANCEL))) { EndDialog(d, 0); return TRUE; }
        if (LOWORD(w) != IDOK) return FALSE;
        Item i = { Trim(WindowText(GetDlgItem(d, IDC_NAME))), WindowText(GetDlgItem(d, IDC_PLACE)) };
        const wstring bad = CheckPlace(i.place);
        const bool same = !e->adding && i == e->old, twice = !same && std::find(g_items.begin(), g_items.end(), i) != g_items.end();
        const wstring wrong = i.name.empty() ? wstring(L"Type a description, such as the name of the software.") : !bad.empty() ? bad : twice ? wstring(L"That is already in the list.") : wstring();
        if (wrong.empty()) { e->item = i; EndDialog(d, same ? 0 : 1); return TRUE; }
        SetDlgItemTextW(d, IDC_WRONG, wrong.c_str());
        HWND box = GetDlgItem(d, i.name.empty() || bad.empty() ? IDC_NAME : IDC_PLACE);
        SetFocus(box);
        SendMessageW(box, EM_SETSEL, 0, -1);
        return TRUE;
    }
    default: return FALSE;
    }
}
bool EditItem(Edit& e) { return DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_MEDIA), g_main, EditBox, reinterpret_cast<LPARAM>(&e)) == 1; }

void Add() {
    LoadIfChanged();
    Edit e = { Item(), Item(), true };
    while (EditItem(e))                             // comes back with what was typed if it couldn't be saved
        if (Change([&] { g_items.push_back(e.item); }, &e.item)) { PageStatus(pgMedia, L"Added " + e.item.name + L"."); break; }
    SetFocus(g_list);
}
void Update() {
    LoadIfChanged();
    const Item* s = Selected();
    if (!s) return;
    const Item old = *s;
    Edit e = { old, old, false };
    while (EditItem(e))
        if (Change([&] {
            const auto at = std::find(g_items.begin(), g_items.end(), old);
            if (at != g_items.end()) *at = e.item;
            else g_items.push_back(e.item);         // it was changed in the file meanwhile: keep both
        }, &e.item)) { PageStatus(pgMedia, L"Updated " + e.item.name + L"."); break; }
    SetFocus(g_list);
}
void Remove() {
    LoadIfChanged();
    const Item* s = Selected();
    if (!s) return;
    const Item old = *s;
    if (Ask(L"Take this off the list? Nothing is deleted from the share or web site.\n\n" + old.name + L"\n" + old.place, MB_YESNO | MB_ICONQUESTION) == IDYES
        && Change([&] { const auto at = std::find(g_items.begin(), g_items.end(), old); if (at != g_items.end()) g_items.erase(at); }, nullptr))
        PageStatus(pgMedia, L"Removed " + old.name + L" from the list.");
    SetFocus(g_list);
}
void Open() {
    const Item* s = Selected();
    if (!s) return;
    wstring p = s->place;
    if (!CheckPlace(p).empty()) { PageStatus(pgMedia, L"The location of " + s->name + L" isn't a share or web address. Press Update to correct it."); return; }
    PageStatus(pgMedia, L"Opening " + p + L"...");
    Launch(p);
}
void Copy() {
    if (const Item* s = Selected()) PageStatus(pgMedia, CopyText(s->place) ? L"Copied " + s->place : wstring(L"The clipboard is busy. Try again."));
}
void RowMenu(POINT pt) {
    if (!Selected()) return;
    pt = MenuPoint(g_list, ListView_GetNextItem(g_list, -1, LVNI_SELECTED), pt);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, idLaunch, L"Launch\tEnter");
    AppendMenuW(m, MF_STRING, idCopy, L"Copy location\tCtrl+C");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, idUpdate, L"Update...\tF2");
    AppendMenuW(m, MF_STRING, idRemove, L"Remove...\tDelete");
    SetMenuDefaultItem(m, idLaunch, FALSE);
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (cmd) SendMessageW(g_wnd, WM_COMMAND, static_cast<WPARAM>(cmd), 0);
}

// ---------------------------------------------------------------------------
// The page
// ---------------------------------------------------------------------------

void Layout() {
    RECT r;
    GetClientRect(g_wnd, &r);
    const int gap = S(12), top = S(54);
    {
        Placer put;
        int x = gap;
        for (HWND b : { g_launch, g_add, g_update, g_remove }) { put(b, x, gap, S(96), S(30)); x += S(104); }
        put(g_list, gap, top, r.right - 2 * gap, r.bottom - top - gap);
    }
    RECT c;
    GetClientRect(g_list, &c);
    ListView_SetColumnWidth(g_list, cPlace, std::max<int>(S(200), c.right - ListView_GetColumnWidth(g_list, cName)));
}
bool Command(int id) {
    switch (id) {
    case idLaunch: Open(); return true;
    case idAdd:    Add(); return true;
    case idUpdate: Update(); return true;
    case idRemove: Remove(); return true;
    case idCopy:   Copy(); return true;
    case idReload: Load(); return true;
    default: return false;
    }
}
LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        g_wnd = h;
        g_launch = MakeButton(h, L"Launch", idLaunch, btPrimary);
        g_add    = MakeButton(h, L"Add...", idAdd);
        g_update = MakeButton(h, L"Update...", idUpdate);
        g_remove = MakeButton(h, L"Remove...", idRemove);
        g_list   = MakeList(h, L"Software media", WS_BORDER | LVS_SINGLESEL, idList, kCols, cCount);
        g_page[pgMedia].lastFocus = g_list;
        Load();
        return 0;
    case WM_SIZE: Layout(); return 0;
    case WM_SHOWWINDOW: if (w) LoadIfChanged(); break;
    case WM_NOTIFY: {
        NMHDR* n = reinterpret_cast<NMHDR*>(l);
        if (n->idFrom != idList) break;
        switch (n->code) {
        case LVN_GETDISPINFOW: {
            LVITEMW& it = reinterpret_cast<NMLVDISPINFOW*>(l)->item;
            if ((it.mask & LVIF_TEXT) && it.iItem >= 0 && static_cast<size_t>(it.iItem) < g_items.size()) {
                const Item& i = g_items[static_cast<size_t>(it.iItem)];
                lstrcpynW(it.pszText, (it.iSubItem == cPlace ? i.place : i.name).c_str(), it.cchTextMax);
            }
            return 0;
        }
        case LVN_ITEMCHANGED: UpdateButtons(); return 0;
        case LVN_COLUMNCLICK: SortBy(reinterpret_cast<NMLISTVIEW*>(l)->iSubItem); return 0;
        case NM_DBLCLK: Open(); return 0;
        case NM_SETFOCUS: LoadIfChanged(); return 0;       // back from Excel, perhaps
        case NM_CUSTOMDRAW:
            return DrawListRow(reinterpret_cast<NMLVCUSTOMDRAW*>(l), g_items.size(), [](size_t, int col, bool& bold) { bold = col == cName; return Tone::Plain; });
        default: break;
        }
        break;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(w) == g_list) { RowMenu({ GET_X_LPARAM(l), GET_Y_LPARAM(l) }); return 0; }
        break;
    case WM_COMMAND:
        if (HIWORD(w) <= 1 && Command(LOWORD(w))) return 0;
        break;
    default: break;
    }
    LRESULT r = 0;
    return PageMessage(pgMedia, h, m, w, l, r) ? r : DefWindowProcW(h, m, w, l);
}
HWND Create(HWND parent) { return MakePageWindow(parent, L"PCToolkitMedia", WndProc); }
void Look(int oldDpi) {
    ScaleColumns(g_list, oldDpi);
    ThemeList(g_list);
    Layout();
}
void SettingsChanged() {
    const Item* s = Selected();
    const Item keep = s ? *s : Item();
    Refresh(s ? &keep : nullptr);
}
bool Key(MSG& m) {
    if (m.message != WM_KEYDOWN || GetKeyState(VK_SHIFT) < 0 || GetKeyState(VK_MENU) < 0) return false;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, list = m.hwnd == g_list;
    const int id = ctrl ? (m.wParam == 'N' ? idAdd : m.wParam == 'C' && list ? idCopy : 0)
        : m.wParam == VK_F5 ? idReload : m.wParam == VK_F2 ? idUpdate : !list ? 0 : m.wParam == VK_RETURN ? idLaunch : m.wParam == VK_DELETE ? idRemove : 0;
    return id && Command(id);
}
}

const Page kMedia = { L"Software Media", IDI_MEDIA, Create, Look, SettingsChanged, Key, nullptr, nullptr, nullptr, nullptr, nullptr, wstring(), false };
