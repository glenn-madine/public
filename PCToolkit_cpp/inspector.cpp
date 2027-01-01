// inspector.cpp - The Package Inspector page: what is in an MSI or EXE installer, its silent commands and
// SCCM detection rules, what differs between two packages, and what an install changes on this PC.
// Read-only: it never runs or changes the package. The reading itself is in package.cpp.

#include "package.h"
#include <winnetwk.h>
#include <exception>

#ifdef _MSC_VER
#pragma comment(lib, "mpr.lib")
#endif

namespace {
using namespace pkg;

enum View { vSummary, vCommands, vDetection, vProperties, vTables, vCompare, vSnapshot, vCount };
const wchar_t* const kViews[vCount] = { L"Summary", L"Commands", L"Detection", L"Properties", L"Tables", L"Compare", L"Snapshot" };

enum {
    idNav = 100, idOpen, idSave, idList, idText, idCopyText, idFilter, idTables, idGrid, idFullPath, idRefresh, idTransform, idChanges,
    idCmdEdit = 200, idCmdCopy = 220, idAct = 240, idmCopyValue = 300, idmCopyRow
};
enum { kMaxCommands = 6, kActions = 4, WM_LOADED = WM_APP + 1, WM_WORKDONE, WM_PROGRESS, WM_TABLE };

HWND g_wnd, g_nav, g_open, g_save, g_list, g_text, g_copyText, g_filter, g_tables, g_grid, g_fullPath, g_transform, g_changes;
HWND g_act[kActions];                       // buttons on the Compare and Snapshot views
HWND g_cmdEdit[kMaxCommands], g_cmdCopy[kMaxCommands];
View g_view = vSummary;
std::unique_ptr<Package> g_pkg;
TableData g_table;                          // table shown in the grid
vector<size_t> g_gridRows;                  // rows of g_table that pass the filter
wstring g_loadedTable;
vector<Field> g_shown;                      // rows currently in g_list
CancelFlag g_cancel;
UINT_PTR g_generation, g_compareGeneration, g_tableGeneration;
ChangeSet g_compare, g_snap;
vector<size_t> g_changeRows;                // rows of the visible change list that pass the filter
bool g_showTransform, g_loading, g_compareBusy, g_snapBusy, g_admin;
CancelFlag g_snapCancel;
SnapInfo g_before, g_after;
View g_openView = vCount;                   // view to show after the next load; vCount keeps the current one
RECT g_panel;                               // content area, drawn with a border
RECT g_captionRc;                           // caption above the text box
int g_cmdStep;                              // from one command to the next. Too small for the hints on a low screen

void Status(const wstring& s) { PageStatus(pgInspect, s); }
void UpdateBusy() { PageBusy(pgInspect, g_loading || g_compareBusy || g_snapBusy); }

bool HasPackage() { return g_pkg && g_pkg->error.empty(); }

bool IsChangePage(View p) { return p == vCompare || p == vSnapshot; }

const ChangeSet& ActiveSet() {
    static const ChangeSet none;
    if (g_view == vSnapshot) return g_snap;
    if (g_view != vCompare || !HasPackage()) return none;
    return g_showTransform ? g_pkg->transformChanges : g_compare;
}

void CopyWithStatus(const wstring& s, const wstring& what) {
    Status(CopyText(s) ? L"Copied: " + what : L"The clipboard is busy. Try again.");
}

bool UsesText(View p) { return p == vSummary || p == vDetection; }

// The value column fills the space that is left, with or without a scroll bar.
void SizeListColumns() {
    RECT lr;
    GetClientRect(g_list, &lr);
    int first = S(g_view == vProperties ? 260 : 210);
    ListView_SetColumnWidth(g_list, 0, first);
    ListView_SetColumnWidth(g_list, 1, std::max<int>(S(100), lr.right - first));
}

void SizeChangeColumns() {
    if (!IsChangePage(g_view)) return;
    RECT rc;
    GetClientRect(g_changes, &rc);
    int kind = S(78), rest = std::max<int>(S(300), rc.right - kind);
    ListView_SetColumnWidth(g_changes, 0, kind);
    ListView_SetColumnWidth(g_changes, 1, rest * 46 / 100);
    ListView_SetColumnWidth(g_changes, 2, rest * 27 / 100);
    ListView_SetColumnWidth(g_changes, 3, rest - rest * 46 / 100 - rest * 27 / 100);
}

void Layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    const int pad = S(12), top = S(72), navW = S(150), btnH = S(30);
    const int w = rc.right, h = rc.bottom;

    int x = w - pad;
    struct { HWND h; int width; } buttons[] = { { g_save, 100 }, { g_transform, 104 }, { g_open, 84 } };
    for (auto& b : buttons) {
        x -= S(b.width);
        MoveWindow(b.h, x, S(20), S(b.width), btnH, TRUE);
        x -= S(8);
    }
    MoveWindow(g_nav, 0, top, navW, std::max(0, h - top), TRUE);

    RECT c = { navW + S(4), top, w - pad, h - pad };
    g_panel = c;
    InflateRect(&c, -S(1), -S(1));
    const int cw = std::max<int>(0, c.right - c.left);
    g_captionRc = RECT{ 0, 0, 0, 0 };

    const bool pkg = HasPackage();
    auto show = [](HWND ctl, bool on) { ShowWindow(ctl, on ? SW_SHOWNA : SW_HIDE); };
    show(g_list, pkg && (UsesText(g_view) || g_view == vProperties));
    show(g_text, pkg && UsesText(g_view));
    show(g_copyText, pkg && UsesText(g_view));
    const bool changes = IsChangePage(g_view) && !ActiveSet().Empty() && ActiveSet().error.empty() && !(g_view == vSnapshot && g_snapBusy);
    show(g_filter, changes || (pkg && (g_view == vProperties || g_view == vTables)));
    show(g_changes, changes);
    show(g_tables, pkg && g_view == vTables);
    show(g_grid, pkg && g_view == vTables);
    show(g_fullPath, pkg && g_view == vCommands);
    for (int i = 0; i < kMaxCommands; ++i) {
        bool on = pkg && g_view == vCommands && i < static_cast<int>(g_pkg->commands.size());
        show(g_cmdEdit[i], on);
        show(g_cmdCopy[i], on);
    }

    const bool exe = pkg && g_pkg->kind == Kind::Exe;
    const bool mst = pkg && !g_pkg->opts.transforms.empty();
    if (g_view == vCompare) {
        SetWindowTextW(g_act[0], L"Compare with...");
        SetWindowTextW(g_act[1], g_showTransform ? L"Show comparison" : L"Transform changes");
    } else if (g_view == vSnapshot) {
        SetWindowTextW(g_act[0], g_snapBusy ? L"Cancel" : L"1. Take \"before\"");
        SetWindowTextW(g_act[1], L"2. Take \"after\"");
        SetWindowTextW(g_act[2], L"Use for detection");
        SetWindowTextW(g_act[3], L"Run as administrator");
        EnableWindow(g_act[1], g_before.valid);
    }
    if (g_view != vSnapshot) EnableWindow(g_act[1], TRUE);
    show(g_act[0], (g_view == vCompare && pkg) || g_view == vSnapshot);
    show(g_act[1], (g_view == vCompare && mst) || (g_view == vSnapshot && !g_snapBusy));
    show(g_act[2], g_view == vSnapshot && !g_snapBusy && exe && !g_snap.programs.empty());
    show(g_act[3], g_view == vSnapshot && !g_snapBusy && !g_admin);
    EnableWindow(g_transform, pkg && g_pkg->kind == Kind::Msi);
    EnableWindow(g_save, IsChangePage(g_view) ? changes : pkg);

    if (IsChangePage(g_view)) {
        int ax = c.left + S(12);
        for (HWND b : g_act) {
            if (!(GetWindowLongW(b, GWL_STYLE) & WS_VISIBLE)) continue;
            MoveWindow(b, ax, c.top + S(10), S(150), S(30), TRUE);
            ax += S(156);
        }
        int y = c.top + S(94);
        MoveWindow(g_filter, c.left + S(62), y + S(9), std::min(S(320), std::max(S(60), cw - S(80))), S(22), TRUE);
        MoveWindow(g_changes, c.left, y + S(38), cw, std::max<int>(0, c.bottom - y - S(38)), TRUE);
    } else if (UsesText(g_view)) {
        int total = c.bottom - c.top, capH = S(40);
        int listH = std::max(S(100), (total - capH) * (g_view == vSummary ? 62 : 48) / 100);
        MoveWindow(g_list, c.left, c.top, cw, listH, TRUE);
        int y = c.top + listH;
        g_captionRc = RECT{ c.left + S(12), y, c.right - S(130), y + capH };
        MoveWindow(g_copyText, c.right - S(110) - S(8), y + S(6), S(110), S(28), TRUE);
        MoveWindow(g_text, c.left + S(12), y + capH, cw - S(14), std::max<int>(S(20), c.bottom - y - capH - S(6)), TRUE);
    } else if (g_view == vProperties || g_view == vTables) {
        const int fh = S(22), bar = S(38);
        MoveWindow(g_filter, c.left + S(62), c.top + S(9), std::min(S(320), std::max(S(60), cw - S(80))), fh, TRUE);
        if (g_view == vProperties) {
            MoveWindow(g_list, c.left, c.top + bar, cw, std::max<int>(0, c.bottom - c.top - bar), TRUE);
        } else {
            int tw = S(210);
            MoveWindow(g_tables, c.left, c.top + bar, tw, std::max<int>(0, c.bottom - c.top - bar), TRUE);
            MoveWindow(g_grid, c.left + tw + S(1), c.top + bar, std::max(0, cw - tw - S(1)), std::max<int>(0, c.bottom - c.top - bar), TRUE);
        }
    } else {
        MoveWindow(g_fullPath, c.right - S(190) - S(8), c.top + S(8), S(190), S(28), TRUE);
        const int shown = pkg ? std::max(1, std::min<int>(kMaxCommands, static_cast<int>(g_pkg->commands.size()))) : 1;
        g_cmdStep = std::max(S(54), std::min<int>(S(82), (c.bottom - c.top - S(46)) / shown));
        for (int i = 0; i < kMaxCommands; ++i) {
            int y = c.top + S(46) + i * g_cmdStep;
            MoveWindow(g_cmdEdit[i], c.left + S(20), y + S(27), std::max(S(50), cw - S(20) - S(100)), S(20), TRUE);
            MoveWindow(g_cmdCopy[i], c.right - S(70) - S(8), y + S(22), S(70), S(30), TRUE);
        }
    }

    SizeListColumns();
    SizeChangeColumns();
    RECT lr;
    GetClientRect(g_tables, &lr);
    ListView_SetColumnWidth(g_tables, 0, std::max<int>(S(50), lr.right));

    // Do not leave the keyboard focus on a control that was just hidden or switched off. That goes for
    // the control that gets it when this page is shown again, too.
    HWND& last = g_page[pgInspect].lastFocus;
    if (last && (!(GetWindowLongW(last, GWL_STYLE) & WS_VISIBLE) || !IsWindowEnabled(last))) last = g_nav;
    HWND focus = GetFocus();
    if (focus && focus != g_wnd && IsChild(g_wnd, focus) && (!IsWindowVisible(focus) || !IsWindowEnabled(focus))) SetFocus(g_nav);
    // Moving a button copies its old pixels, which can include a neighbor. Repaint them all.
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void FillList(const vector<Field>& src, const wstring& filter) {
    g_shown.clear();
    for (auto& f : src)
        if (filter.empty() || ContainsNoCase(f.name, filter) || ContainsNoCase(f.value, filter)) g_shown.push_back(f);
    SendMessageW(g_list, WM_SETREDRAW, FALSE, 0);
    ListView_SetItemCountEx(g_list, static_cast<int>(g_shown.size()), 0);
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (!g_shown.empty()) ListView_EnsureVisible(g_list, 0, FALSE);
    SendMessageW(g_list, WM_SETREDRAW, TRUE, 0);
    SizeListColumns();
    InvalidateRect(g_list, nullptr, TRUE);
}

void FilterChanges() {
    const ChangeSet& set = ActiveSet();
    const wstring filter = WindowText(g_filter);
    size_t hits = 0, head = set.rows.size();
    g_changeRows.clear();
    for (size_t i = 0; i < set.rows.size(); ++i) {
        const Change& c = set.rows[i];
        if (c.type == 's') { head = i; continue; }
        if (!filter.empty() && !ContainsNoCase(c.item, filter) && !ContainsNoCase(c.before, filter) && !ContainsNoCase(c.after, filter)) continue;
        if (head < set.rows.size()) { g_changeRows.push_back(head); head = set.rows.size(); }     // title first, once
        g_changeRows.push_back(i);
        ++hits;
    }
    ListView_SetItemState(g_changes, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(g_changes, static_cast<int>(g_changeRows.size()), 0);
    if (!g_changeRows.empty()) ListView_EnsureVisible(g_changes, 0, FALSE);
    SizeChangeColumns();
    InvalidateRect(g_changes, nullptr, TRUE);
    if (!filter.empty()) Status(FormatCount(hits) + L" of " + FormatCount(set.total) + L" changes match.");
}

void FilterGrid() {
    wstring filter = WindowText(g_filter);
    g_gridRows.clear();
    for (size_t i = 0; i < g_table.rows.size(); ++i) {
        bool hit = filter.empty();
        for (size_t c = 0; !hit && c < g_table.rows[i].size(); ++c) hit = ContainsNoCase(g_table.rows[i][c], filter);
        if (hit) g_gridRows.push_back(i);
    }
    ListView_SetItemState(g_grid, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(g_grid, static_cast<int>(g_gridRows.size()), 0);
    InvalidateRect(g_grid, nullptr, TRUE);
    if (!g_loadedTable.empty())
        Status(g_loadedTable + L": " + FormatCount(g_gridRows.size()) + (filter.empty() ? L" row" : L" matching row") + (g_gridRows.size() == 1 ? L"" : L"s"));
}

void FillCommands() {
    for (int i = 0; HasPackage() && i < kMaxCommands && i < static_cast<int>(g_pkg->commands.size()); ++i)
        SetWindowTextW(g_cmdEdit[i], CommandText(*g_pkg, g_pkg->commands[static_cast<size_t>(i)], g_set.inspect.fullPath).c_str());
    SetWindowTextW(g_fullPath, g_set.inspect.fullPath ? L"Show file name only" : L"Show full path");
}

void ShowView(View page) {
    g_view = page;
    if (SendMessageW(g_nav, LB_GETCURSEL, 0, 0) != page) SendMessageW(g_nav, LB_SETCURSEL, page, 0);
    SetWindowTextW(g_filter, L"");
    if (IsChangePage(page)) FilterChanges();
    if (HasPackage()) {
        if (page == vSummary) {
            FillList(g_pkg->summary, L"");
            wstring s;
            for (auto& n : g_pkg->notes) s += (s.empty() ? L"" : L"\r\n\r\n") + (L"\x2022  " + n);
            SetWindowTextW(g_text, s.empty() ? L"Nothing unusual found." : s.c_str());
            SetWindowTextW(g_copyText, L"Copy notes");
        } else if (page == vDetection) {
            FillList(g_pkg->detection, L"");
            SetWindowTextW(g_text, g_pkg->script.c_str());
            SetWindowTextW(g_copyText, L"Copy script");
        } else if (page == vProperties) {
            FillList(g_pkg->properties, L"");
        } else if (page == vTables && g_loadedTable.empty() && !g_pkg->tables.empty()) {
            int pick = 0;
            for (size_t i = 0; i < g_pkg->tables.size(); ++i) if (g_pkg->tables[i] == L"Feature") pick = static_cast<int>(i);
            ListView_SetItemState(g_tables, pick, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(g_tables, pick, FALSE);
        }
        SendMessageW(g_text, WM_SETFONT, reinterpret_cast<WPARAM>(page == vDetection ? g_mono : g_font), TRUE);
        if (page == vCommands) FillCommands();
    }
    Layout();
}

// --- background work -------------------------------------------------------

enum class Work { Compare, Before, After };

struct WorkResult { Work what = Work::Compare; UINT_PTR generation = 0; ChangeSet set; SnapInfo info; wstring error; };
struct TableResult { wstring name; TableData table; bool ok = false; };

bool RunInBackground(std::function<void()> work) {
    try { std::thread(std::move(work)).detach(); }
    catch (const std::exception&) { Status(L"Windows could not start a background thread."); return false; }
    return true;
}

template <class R> static void PostResult(UINT msg, WPARAM wp, std::unique_ptr<R> r) {
    if (PostMessageW(g_wnd, msg, wp, reinterpret_cast<LPARAM>(r.get()))) static_cast<void>(r.release());
}

void OpenPackage(const wstring& path, const InspectOptions& opts = InspectOptions(), View openPage = vCount) {
    g_openView = openPage;
    if (g_cancel) *g_cancel = true;
    g_cancel = std::make_shared<std::atomic<bool>>(false);
    const CancelFlag cancel = g_cancel;
    const UINT_PTR generation = ++g_generation;
    if (RunInBackground([path, opts, cancel, generation] {
            std::unique_ptr<Package> p;
            try {
                p = Inspect(path, cancel, opts);
            } catch (const std::exception&) {
                p.reset(new Package);
                p->path = path;
                p->file = LastPart(path);
                p->error = L"There was not enough memory to read this package.";
            }
            if (!*cancel) PostResult(WM_LOADED, generation, std::move(p));
        })) {
        g_loading = true;
        UpdateBusy();
        Status(L"Reading " + LastPart(path) + L"...");
    }
}

// Reading a table can take a while when the package is on a share, so it runs in the background too.
void LoadTable(const wstring& name) {
    if (!HasPackage()) return;
    ListView_SetItemCountEx(g_grid, 0, 0);
    g_gridRows.clear();
    g_loadedTable.clear();
    while (ListView_DeleteColumn(g_grid, 0)) {}
    g_table = TableData();
    const UINT_PTR generation = ++g_tableGeneration;
    const wstring path = g_pkg->path;
    const vector<wstring> transforms = g_pkg->opts.transforms;
    if (RunInBackground([=] {
            std::unique_ptr<TableResult> r(new TableResult);
            r->name = name;
            try { r->ok = ReadTable(path, transforms, name, r->table); } catch (const std::exception&) { r->ok = false; }
            PostResult(WM_TABLE, generation, std::move(r));
        })) Status(L"Reading the " + name + L" table...");
}

void TableLoaded(std::unique_ptr<TableResult> r) {
    if (!r->ok) { Status(L"Could not read the " + r->name + L" table. Is the file still there?"); return; }
    g_loadedTable = r->name;
    g_table = std::move(r->table);
    for (size_t i = 0; i < g_table.columns.size(); ++i) {
        size_t longest = g_table.columns[i].size() + 2;
        for (size_t row = 0; row < g_table.rows.size() && row < 200; ++row) longest = std::max(longest, g_table.rows[row][i].size());
        LVCOLUMNW col = {};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = &g_table.columns[i][0];
        col.cx = S(20 + 8 * static_cast<int>(std::min<size_t>(longest, 45)));
        ListView_InsertColumn(g_grid, static_cast<int>(i), &col);
    }
    FilterGrid();
}

void StartCompare(const wstring& other) {
    if (!HasPackage()) return;
    const UINT_PTR generation = ++g_compareGeneration;
    std::shared_ptr<const Package> mine = std::make_shared<Package>(*g_pkg);
    if (RunInBackground([mine, other, generation] {
            std::unique_ptr<WorkResult> r(new WorkResult);
            r->generation = generation;
            try {
                std::unique_ptr<Package> b = Inspect(other, nullptr, InspectOptions());
                r->set = ComparePackages(*mine, *b);
            } catch (const std::exception&) {
                r->set.error = L"There was not enough memory to compare these packages.";
            }
            PostResult(WM_WORKDONE, 0, std::move(r));
        })) {
        g_compareBusy = true;
        UpdateBusy();
        InvalidateRect(g_wnd, nullptr, TRUE);
        Status(L"Comparing with " + LastPart(other) + L"...");
    }
}

wstring SnapFolder() { return DataFolder() + L"\\Snapshots"; }
// A "before" snapshot taken with the separate program is used until a new one replaces it.
wstring BeforeFile() {
    const wstring mine = SnapFolder() + L"\\before.pisnap", old = OldFolder(L"PackageInspector") + L"\\Snapshots\\before.pisnap";
    return !Exists(mine) && Exists(old) ? old : mine;
}

void StartSnapshot(Work what) {
    if (what == Work::Before && g_before.valid &&
        Ask(L"Replace the \"before\" snapshot from " + g_before.when + L"?", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;
    if (g_snapBusy) return;
    const wstring file = what == Work::Before ? SnapFolder() + L"\\before.pisnap" : BeforeFile();
    CreateDirectoryW(SnapFolder().c_str(), nullptr);
    g_snapCancel = std::make_shared<std::atomic<bool>>(false);
    const CancelFlag cancel = g_snapCancel;
    if (!RunInBackground([what, file, cancel] {
            std::unique_ptr<WorkResult> r(new WorkResult);
            r->what = what;
            const Progress progress = [](int phase, U64 count) { PostMessageW(g_wnd, WM_PROGRESS, static_cast<WPARAM>(count), phase); };
            try {
                r->error = what == Work::Before ? TakeSnapshot(file, cancel, progress, r->info) : CompareWithNow(file, cancel, progress, r->info, r->set);
            } catch (const std::exception&) {
                r->error = L"There was not enough memory to finish the snapshot.";
            }
            PostResult(WM_WORKDONE, 0, std::move(r));
        })) return;
    g_snapBusy = true;
    UpdateBusy();
    Status(L"Starting the snapshot...");
    Layout();
}

void WorkDone(std::unique_ptr<WorkResult> r) {
    if (r->what == Work::Compare) {
        if (r->generation != g_compareGeneration) return;
        g_compareBusy = false;
        UpdateBusy();
        g_compare = std::move(r->set);
        g_showTransform = false;
        Status(g_compare.error.empty() ? FormatCount(g_compare.total) + L" differences found." : L"The packages could not be compared.");
        if (g_view == vCompare) ShowView(vCompare);
        return;
    }
    g_snapBusy = false;
    UpdateBusy();
    if (!r->error.empty()) {
        Status(r->error);
    } else if (r->what == Work::Before) {
        g_before = r->info;
        g_after = SnapInfo();
        g_snap = ChangeSet();
        Status(L"\"Before\" snapshot saved. Now install the software.");
    } else {
        g_after = r->info;
        g_snap = std::move(r->set);
        Status(FormatCount(g_snap.total) + L" changes found.");
    }
    if (g_view == vSnapshot) ShowView(vSnapshot);
}

wstring PickFile(const wchar_t* filter) {
    vector<wchar_t> buf(32768, L'\0');
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_main;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrInitialDir = g_set.inspect.lastFolder.empty() ? nullptr : g_set.inspect.lastFolder.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_EXPLORER;
    return GetOpenFileNameW(&ofn) ? wstring(buf.data()) : wstring();
}

const wchar_t kPackageFilter[] = L"Installers (*.msi;*.exe)\0*.msi;*.exe\0All files (*.*)\0*.*\0";

void BrowseForPackage() {
    wstring path = PickFile(kPackageFilter);
    if (!path.empty()) OpenPackage(path);
}

void AddTransforms(const vector<wstring>& files) {
    if (!HasPackage() || g_pkg->kind != Kind::Msi) { Status(L"Open the MSI first, then add its transform."); return; }
    InspectOptions opts = g_pkg->opts;
    opts.transforms.insert(opts.transforms.end(), files.begin(), files.end());
    OpenPackage(wstring(g_pkg->path), opts);
}

// A popup menu under a button. Returns the chosen index, or -1.
int ButtonMenu(HWND button, const vector<wstring>& items) {
    HMENU m = CreatePopupMenu();
    for (size_t i = 0; i < items.size(); ++i) AppendMenuW(m, MF_STRING, i + 1, ReplaceAll(items[i], L"&", L"&&").c_str());
    RECT r;
    GetWindowRect(button, &r);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, r.left, r.bottom + S(2), 0, g_wnd, nullptr);
    DestroyMenu(m);
    return cmd - 1;
}

void OnTransformButton() {
    if (!HasPackage() || g_pkg->kind != Kind::Msi) return;
    if (!g_pkg->opts.transforms.empty()) {
        int pick = ButtonMenu(g_transform, { L"Add another transform...", L"Show what the transforms change", L"Remove all transforms" });
        if (pick == 1) { g_showTransform = true; ShowView(vCompare); }
        if (pick == 2) {
            InspectOptions opts = g_pkg->opts;
            opts.transforms.clear();
            OpenPackage(wstring(g_pkg->path), opts);
        }
        if (pick != 0) return;
    }
    wstring path = PickFile(L"Transforms (*.mst)\0*.mst\0All files (*.*)\0*.*\0");
    if (!path.empty()) AddTransforms({ path });
}

void UseSnapshotForDetection() {
    if (!HasPackage() || g_pkg->kind != Kind::Exe || g_snap.programs.empty()) return;
    int pick = 0;
    if (g_snap.programs.size() > 1) {
        vector<wstring> names;
        for (auto& a : g_snap.programs) names.push_back(NameAndVersion(a.name, a.version));
        pick = ButtonMenu(g_act[2], names);
        if (pick < 0) return;
    }
    const InstalledApp& a = g_snap.programs[static_cast<size_t>(pick)];
    InspectOptions opts = g_pkg->opts;
    opts.key = a.key;
    opts.wow32 = a.wow32;
    opts.perUser = a.perUser;
    OpenPackage(wstring(g_pkg->path), opts, vDetection);
}

// Elevated programs do not see mapped drives, so turn Z:\app.msi into \\server\share\app.msi.
wstring WithoutMappedDrive(const wstring& path) {
    if (path.size() < 3 || path[1] != L':') return path;
    wchar_t share[1024];
    DWORD n = 1024;
    return WNetGetConnectionW(path.substr(0, 2).c_str(), share, &n) == NO_ERROR ? share + path.substr(2) : path;
}

void AsAdmin() {
    wstring args = L"/inspect";
    if (g_pkg) args += L" \"" + WithoutMappedDrive(g_pkg->path) + L"\"";
    if (g_pkg) for (auto& t : g_pkg->opts.transforms) args += L" /transform \"" + WithoutMappedDrive(t) + L"\"";
    if (!RestartAsAdmin(args)) Status(L"PC Toolkit was not restarted.");
}

void OnActionButton(int i) {
    if (g_view == vCompare) {
        if (i == 0) {
            wstring other = PickFile(kPackageFilter);
            if (!other.empty()) StartCompare(other);
        } else if (i == 1) {
            g_showTransform = !g_showTransform;
            ShowView(vCompare);
        }
    } else if (g_view == vSnapshot) {
        if (g_snapBusy) { if (i == 0) { *g_snapCancel = true; Status(L"Cancelling..."); } return; }
        if (i == 0) StartSnapshot(Work::Before);
        if (i == 1) StartSnapshot(Work::After);
        if (i == 2) UseSnapshotForDetection();
        if (i == 3) AsAdmin();
    }
}

void PackageLoaded(std::unique_ptr<Package> p) {
    g_loading = false;
    const View next = g_openView == vCount ? g_view : g_openView;
    g_openView = vCount;
    if (p->transformFailed && HasPackage()) {               // keep what is on screen
        Status(L"The transform was not applied.");
        UpdateBusy();
        Ask(p->error, MB_ICONWARNING);
        return;
    }
    const bool newTransform = p->opts.transforms.size() > (g_pkg ? g_pkg->opts.transforms.size() : 0);
    if (!g_pkg || _wcsicmp(g_pkg->path.c_str(), p->path.c_str()) != 0 || g_pkg->opts.transforms != p->opts.transforms) {
        g_compare = ChangeSet();
        ++g_compareGeneration;
        g_compareBusy = false;
    }
    UpdateBusy();
    g_pkg = std::move(p);
    g_showTransform = newTransform || (g_showTransform && !g_pkg->opts.transforms.empty());
    g_table = TableData();
    g_gridRows.clear();
    g_loadedTable.clear();
    ++g_tableGeneration;
    ListView_SetItemCountEx(g_grid, 0, 0);
    while (ListView_DeleteColumn(g_grid, 0)) {}
    ClearSelection(g_tables);
    ListView_SetItemCountEx(g_tables, static_cast<int>(g_pkg->tables.size()), 0);
    size_t slash = g_pkg->path.find_last_of(L'\\');
    if (slash != wstring::npos) g_set.inspect.lastFolder = g_pkg->path.substr(0, slash);
    SetWindowTextW(g_transform, g_pkg->opts.transforms.empty() ? L"Transform..." : L"Transforms...");
    Status(g_pkg->error.empty() ? L"F5 refresh   |   Ctrl+S save report   |   right-click a row to copy it" : L"Could not read the package");
    ShowView(g_pkg->kind != Kind::Msi && next == vTables ? vSummary : next);
}

void SaveReport() {
    const bool changes = IsChangePage(g_view);
    if (changes ? ActiveSet().Empty() : !HasPackage()) return;
    wstring name = HasPackage() ? SafeName(g_pkg->name.empty() ? g_pkg->file : NameAndVersion(g_pkg->name, g_pkg->version)) : wstring(L"Install");
    name += !changes ? L"_report.txt" : g_view == vSnapshot ? L"_snapshot.txt" : L"_changes.txt";
    wstring out;
    DWORD chosen = 0;
    if (!SaveAs(changes ? L"Text files (*.txt)\0*.txt\0CSV for Excel (*.csv)\0*.csv\0" : L"Text files (*.txt)\0*.txt\0", L"txt", name.c_str(), out, &chosen)) return;
    if (changes && chosen == 2 && EndsWith(out, L".txt")) {
        out.replace(out.size() - 4, 4, L".csv");
        // The dialog only asked about the .txt name.
        if (GetFileAttributesW(out.c_str()) != INVALID_FILE_ATTRIBUTES &&
            Ask(out + L"\n\nalready exists. Replace it?", MB_YESNO | MB_ICONWARNING) != IDYES) return;
    }
    wstring text = !changes ? BuildReport(*g_pkg, g_set.inspect.fullPath) : EndsWith(out, L".csv") ? ChangeCsv(ActiveSet()) : ChangeText(ActiveSet());
    bool ok = WriteText(out, text, CREATE_ALWAYS, true);
    Status(ok ? L"Saved " + out : L"Could not save the report there.");
}

// --- drawing ---------------------------------------------------------------

void Text(HDC dc, const wstring& s, RECT rc, HFONT f, COLORREF c, UINT flags) {
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), static_cast<int>(s.size()), &rc, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

const UINT kLeft = DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS;

void PaintFilterBox(HDC dc) {
    RECT f;
    GetWindowRect(g_filter, &f);
    MapWindowPoints(nullptr, g_wnd, reinterpret_cast<POINT*>(&f), 2);
    RECT box = { f.left - S(7), f.top - S(4), f.right + S(6), f.bottom + S(2) };
    Text(dc, L"Find", RECT{ g_panel.left + S(14), box.top, box.left, box.bottom }, g_font, T().muted, kLeft);
    Fill(dc, box, T().bg);
    Frame(dc, box, T().line);
}

void PaintChangePage(HDC dc) {
    const ChangeSet& set = ActiveSet();
    wstring one, two;
    if (g_view == vSnapshot) {
        one = L"Before:  " + (g_before.valid ? g_before.Text() : L"not taken yet");
        two = !set.note.empty() ? set.note : L"After:     " + (g_after.valid ? g_after.Text() : L"not taken yet");
    } else {
        one = set.title.empty() ? L"Compare the open package with another version, or see what a transform changes." : set.title;
        two = set.Empty() || !set.error.empty() ? L"" : !set.note.empty() ? set.note : FormatCount(set.total) + L" differences. Before is the open package, After is the other one.";
        if (g_showTransform && !set.Empty() && set.error.empty()) two = FormatCount(set.total) + L" differences. Before is the plain MSI, After has the transforms applied.";
    }
    const int l = g_panel.left + S(14), r = g_panel.right - S(14);
    Text(dc, one, RECT{ l, g_panel.top + S(48), r, g_panel.top + S(70) }, g_font, T().text, kLeft);
    Text(dc, two, RECT{ l, g_panel.top + S(70), r, g_panel.top + S(92) }, g_font, set.note.empty() ? T().muted : T().warn, kLeft);
    if (GetWindowLongW(g_changes, GWL_STYLE) & WS_VISIBLE) {
        PaintFilterBox(dc);
        return;
    }
    wstring title, help;
    if (g_view == vSnapshot && g_snapBusy) {
        title = L"Scanning this PC";
        help = L"This can take a few minutes. Progress is shown at the bottom of the window.";
    } else if (g_view == vSnapshot) {
        title = L"See exactly what an installer changes";
        help = L"1.  Take the \"before\" snapshot.\r\n2.  Install the software yourself, and restart if it asks you to.\r\n3.  Take the \"after\" snapshot to list the changes.\r\n\r\n"
               L"Use a clean test PC or VM, and keep the time between snapshots short, because Windows changes files on its own too.";
        if (!g_admin) help += L"\r\n\r\nRun as administrator first for complete results. Without it, some protected places cannot be read.";
    } else if (g_compareBusy && !g_showTransform) {
        title = L"Comparing...";
    } else if (!set.error.empty()) {
        title = L"These packages could not be compared";
        help = set.error;
    } else {
        title = L"Compare two packages";
        help = L"Choose the other package, or drop it here.";
    }
    int y = g_panel.top + S(150);
    Text(dc, title, RECT{ l, y, r, y + S(32) }, g_big, T().text, kLeft);
    Text(dc, help, RECT{ l, y + S(42), std::min(r, l + S(620)), g_panel.bottom - S(10) }, g_font, T().muted, DT_LEFT | DT_WORDBREAK);
}

void PaintWindow(HDC dc) {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    Fill(dc, rc, T().bg);

    wstring title = L"Package Inspector", sub = L"Open an MSI or EXE installer to begin";
    if (g_pkg) {
        title = g_pkg->name.empty() ? g_pkg->file : NameAndVersion(g_pkg->name, g_pkg->version);
        sub = g_pkg->path;
    }
    RECT open;
    GetWindowRect(g_open, &open);
    MapWindowPoints(nullptr, g_wnd, reinterpret_cast<POINT*>(&open), 2);
    Text(dc, title, RECT{ S(18), S(8), open.left - S(12), S(40) }, g_big, T().text, kLeft);
    Text(dc, sub, RECT{ S(18), S(40), open.left - S(12), S(62) }, g_font, T().muted,
         DT_SINGLELINE | DT_VCENTER | DT_LEFT | (g_pkg ? DT_PATH_ELLIPSIS : DT_END_ELLIPSIS));

    Fill(dc, g_panel, T().panel);
    Frame(dc, g_panel, T().line);

    if (IsChangePage(g_view) && (HasPackage() || g_view == vSnapshot)) {
        PaintChangePage(dc);
        return;
    }
    if (!HasPackage()) {
        RECT m = g_panel;
        InflateRect(&m, -S(40), -S(40));
        int mid = (m.top + m.bottom) / 2;
        Text(dc, g_pkg ? L"This file could not be read" : L"Drop an MSI or EXE here", RECT{ m.left, mid - S(40), m.right, mid - S(8) }, g_big, T().text,
             DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        Text(dc, g_pkg ? g_pkg->error : L"or press Ctrl+O to choose one", RECT{ m.left, mid, m.right, mid + S(60) }, g_font, T().muted, DT_CENTER | DT_WORDBREAK);
        return;
    }
    if (UsesText(g_view)) {
        RECT line = { g_panel.left, g_captionRc.top, g_panel.right, g_captionRc.top + 1 };
        Fill(dc, line, T().line);
        Text(dc, g_view == vSummary ? L"Packaging notes" : L"Detection script (PowerShell)", g_captionRc, g_bold, T().text, kLeft);
    } else if (g_view == vCommands) {
        Text(dc, g_set.inspect.fullPath ? L"Full paths, ready to test on this PC" : L"Relative paths, ready to paste into SCCM",
             RECT{ g_panel.left + S(14), g_panel.top + S(8), g_panel.right - S(210), g_panel.top + S(36) }, g_font, T().muted, kLeft);
        for (int i = 0; i < kMaxCommands && i < static_cast<int>(g_pkg->commands.size()); ++i) {
            const Command& c = g_pkg->commands[static_cast<size_t>(i)];
            int y = g_panel.top + S(1) + S(46) + i * g_cmdStep, l = g_panel.left + S(14), r = g_panel.right - S(92);
            Text(dc, c.label, RECT{ l, y, r, y + S(20) }, g_bold, T().text, kLeft);
            RECT box = { l, y + S(22), r, y + S(52) };
            Fill(dc, box, T().bg);
            Frame(dc, box, T().line);
            if (g_cmdStep >= S(74)) Text(dc, c.hint, RECT{ l, y + S(54), g_panel.right - S(14), y + S(74) }, g_font, T().muted, kLeft);
        }
    } else {
        PaintFilterBox(dc);
    }
}

void DrawNavItem(const DRAWITEMSTRUCT* d) {
    if (d->itemID >= vCount) return;
    const bool sel = (d->itemState & ODS_SELECTED) != 0;
    const bool off = d->itemID == vTables && HasPackage() && g_pkg->kind != Kind::Msi;
    Fill(d->hDC, d->rcItem, sel ? T().panel : T().bg);
    if (sel) Fill(d->hDC, RECT{ d->rcItem.left, d->rcItem.top + S(6), d->rcItem.left + S(3), d->rcItem.bottom - S(6) }, T().accent);
    RECT t = d->rcItem;
    t.left += S(18);
    Text(d->hDC, off ? L"Tables (MSI only)" : kViews[d->itemID], t, sel ? g_bold : g_font, sel ? T().text : T().muted, kLeft);
}

LRESULT DrawListItem(NMLVCUSTOMDRAW* cd) {
    const size_t i = static_cast<size_t>(cd->nmcd.dwItemSpec);
    if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && i < g_shown.size() && g_shown[i].section && !HighContrast()) {
        RECT r;
        ListView_GetItemRect(g_list, static_cast<int>(i), &r, LVIR_BOUNDS);
        Fill(cd->nmcd.hdc, r, T().panel);
        r.left += S(6);
        Text(cd->nmcd.hdc, g_shown[i].name, r, g_bold, T().accent, kLeft);
        return CDRF_SKIPDEFAULT;
    }
    return DrawListRow(cd, g_shown.size(), [](size_t, int, bool&) { return Tone::Plain; });
}

LRESULT DrawChangeItem(NMLVCUSTOMDRAW* cd) {
    const ChangeSet& set = ActiveSet();
    const size_t i = static_cast<size_t>(cd->nmcd.dwItemSpec);
    if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && i < g_changeRows.size() && g_changeRows[i] < set.rows.size() && set.rows[g_changeRows[i]].type == 's' && !HighContrast()) {
        RECT r;
        ListView_GetItemRect(g_changes, static_cast<int>(i), &r, LVIR_BOUNDS);
        Fill(cd->nmcd.hdc, r, T().panel);
        r.left += S(6);
        Text(cd->nmcd.hdc, set.rows[g_changeRows[i]].item, r, g_bold, T().accent, kLeft);
        return CDRF_SKIPDEFAULT;
    }
    return DrawListRow(cd, g_changeRows.size(), [&set](size_t row, int col, bool&) {
        if (col || g_changeRows[row] >= set.rows.size()) return Tone::Plain;
        const char c = set.rows[g_changeRows[row]].type;
        return c == '+' ? Tone::Good : c == '-' ? Tone::Bad : Tone::Warn;
    });
}

// --- list copy -------------------------------------------------------------

void CopyFromList(HWND list, bool wholeRow, int column) {
    int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    if (row < 0) return;
    size_t r = static_cast<size_t>(row);
    wstring s;
    if (list == g_list && r < g_shown.size()) {
        if (g_shown[r].section) return;
        s = wholeRow ? g_shown[r].name + L"\t" + g_shown[r].value : g_shown[r].value;
    } else if (list == g_grid && r < g_gridRows.size()) {
        const vector<wstring>& v = g_table.rows[g_gridRows[r]];
        if (wholeRow) for (size_t c = 0; c < v.size(); ++c) s += (c ? L"\t" : L"") + v[c];
        else if (column >= 0 && column < static_cast<int>(v.size())) s = v[static_cast<size_t>(column)];
    } else if (list == g_changes && r < g_changeRows.size() && g_changeRows[r] < ActiveSet().rows.size()) {
        const Change& c = ActiveSet().rows[g_changeRows[r]];
        if (c.type == 's') return;
        s = wholeRow ? wstring(ChangeName(c.type)) + L"\t" + c.item + L"\t" + c.before + L"\t" + c.after : column == 2 ? c.before : column == 3 ? c.after : c.item;
    } else {
        return;
    }
    CopyWithStatus(s, OneLine(s).substr(0, 90));
}

void ListMenu(HWND list, POINT pt) {
    const int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    if (row < 0) return;
    LVHITTESTINFO hit = {};
    const bool mouse = pt.x != -1 || pt.y != -1;
    pt = MenuPoint(list, row, pt);
    hit.pt = pt;
    ScreenToClient(list, &hit.pt);
    if (mouse) ListView_SubItemHitTest(list, &hit);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, idmCopyValue, L"Copy value");
    AppendMenuW(m, MF_STRING, idmCopyRow, L"Copy row");
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (cmd) CopyFromList(list, cmd == idmCopyRow, std::max(0, hit.iSubItem));
}

// --- the page --------------------------------------------------------------

void CreateControls() {
    auto make = [](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        return CreateWindowExW(0, cls, text, WS_CHILD | WS_TABSTOP | style, 0, 0, 0, 0, g_wnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_inst, nullptr);
    };
    auto hidden = [](HWND h) { ShowWindow(h, SW_HIDE); return h; };       // Layout shows what the view needs
    g_nav = make(L"LISTBOX", L"", WS_VISIBLE | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT, idNav);
    for (const wchar_t* p : kViews) SendMessageW(g_nav, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(p));
    g_open      = MakeButton(g_wnd, L"Open...", idOpen, btPrimary);
    g_transform = MakeButton(g_wnd, L"Transform...", idTransform);
    g_save      = MakeButton(g_wnd, L"Save report", idSave);
    EnableWindow(g_transform, FALSE);
    EnableWindow(g_save, FALSE);
    for (int i = 0; i < kActions; ++i) g_act[i] = hidden(MakeButton(g_wnd, L"", idAct + i));

    static const Column kTwo[] = { { L"Name", 210, false }, { L"Value", 400, false } }, kOne[] = { { L"Table", 200, false } },
                        kFour[] = { { L"Change", 78, false }, { L"Item", 300, false }, { L"Before", 200, false }, { L"After", 200, false } };
    const DWORD list = LVS_SHAREIMAGELISTS | LVS_SINGLESEL;
    g_list    = hidden(MakeList(g_wnd, L"Details", list | LVS_NOCOLUMNHEADER, idList, kTwo, 2));
    g_filter  = make(L"EDIT", L"", ES_AUTOHSCROLL, idFilter);
    g_tables  = hidden(MakeList(g_wnd, L"Tables", list | LVS_NOCOLUMNHEADER, idTables, kOne, 1));
    g_grid    = hidden(MakeList(g_wnd, L"Rows", list, idGrid, nullptr, 0));
    g_changes = hidden(MakeList(g_wnd, L"Changes", list, idChanges, kFour, 4));

    g_text = make(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, idText);
    SendMessageW(g_text, EM_SETLIMITTEXT, 0, 0);
    g_copyText = hidden(MakeButton(g_wnd, L"", idCopyText));
    g_fullPath = hidden(MakeButton(g_wnd, L"", idFullPath));
    for (int i = 0; i < kMaxCommands; ++i) {
        g_cmdEdit[i] = make(L"EDIT", L"", ES_AUTOHSCROLL | ES_READONLY, idCmdEdit + i);
        g_cmdCopy[i] = hidden(MakeButton(g_wnd, L"Copy", idCmdCopy + i));
        SetUpEdit(g_cmdEdit[i]);
    }
    SetUpEdit(g_filter);
    SetUpEdit(g_text);
}

void OnCommand(int id, int code) {
    switch (id) {
    case idOpen:    BrowseForPackage(); return;
    case idSave:    if (IsWindowEnabled(g_save)) SaveReport(); return;
    case idRefresh: if (g_pkg) OpenPackage(wstring(g_pkg->path), InspectOptions(g_pkg->opts)); return;
    case idTransform: OnTransformButton(); return;
    case idFullPath:
        g_set.inspect.fullPath = !g_set.inspect.fullPath;
        FillCommands();
        InvalidateRect(g_wnd, nullptr, TRUE);
        return;
    case idCopyText:
        CopyWithStatus(WindowText(g_text), g_view == vSummary ? L"packaging notes" : L"detection script");
        return;
    case idNav:
        if (code == LBN_SELCHANGE) {
            LRESULT sel = SendMessageW(g_nav, LB_GETCURSEL, 0, 0);
            if (sel < 0 || sel >= vCount) return;
            if (sel == vTables && HasPackage() && g_pkg->kind != Kind::Msi) {
                SendMessageW(g_nav, LB_SETCURSEL, g_view, 0);
                Status(L"Only MSI packages have tables.");
                return;
            }
            ShowView(static_cast<View>(sel));
        }
        return;
    case idFilter:
        if (code == EN_CHANGE && IsChangePage(g_view)) FilterChanges();
        else if (code == EN_CHANGE && HasPackage()) {
            if (g_view == vProperties) FillList(g_pkg->properties, WindowText(g_filter));
            else if (g_view == vTables) FilterGrid();
        }
        return;
    default:
        if (id >= idAct && id < idAct + kActions) OnActionButton(id - idAct);
        if (id >= idCmdCopy && id < idCmdCopy + kMaxCommands && HasPackage()) {
            size_t i = static_cast<size_t>(id - idCmdCopy);
            if (i < g_pkg->commands.size())
                CopyWithStatus(CommandText(*g_pkg, g_pkg->commands[i], g_set.inspect.fullPath), g_pkg->commands[i].label);
        }
    }
}

LRESULT OnNotify(NMHDR* n) {
    const bool list = n->hwndFrom == g_list || n->hwndFrom == g_grid || n->hwndFrom == g_changes;
    switch (n->code) {
    case NM_CUSTOMDRAW:
        if (n->hwndFrom == g_list) return DrawListItem(reinterpret_cast<NMLVCUSTOMDRAW*>(n));
        if (n->hwndFrom == g_changes) return DrawChangeItem(reinterpret_cast<NMLVCUSTOMDRAW*>(n));
        if (n->hwndFrom == g_grid || n->hwndFrom == g_tables)
            return DrawListRow(reinterpret_cast<NMLVCUSTOMDRAW*>(n), n->hwndFrom == g_grid ? g_gridRows.size() : g_pkg ? g_pkg->tables.size() : 0, [](size_t, int, bool&) { return Tone::Plain; });
        break;
    case LVN_GETDISPINFOW: {
        LVITEMW& it = reinterpret_cast<NMLVDISPINFOW*>(n)->item;
        if (!(it.mask & LVIF_TEXT) || it.cchTextMax <= 0) break;
        size_t row = static_cast<size_t>(it.iItem), col = static_cast<size_t>(it.iSubItem);
        const wstring* s = nullptr;
        if (n->hwndFrom == g_list && row < g_shown.size()) s = col ? &g_shown[row].value : &g_shown[row].name;
        if (n->hwndFrom == g_grid && row < g_gridRows.size() && col < g_table.columns.size()) s = &g_table.rows[g_gridRows[row]][col];
        if (n->hwndFrom == g_tables && g_pkg && row < g_pkg->tables.size()) s = &g_pkg->tables[row];
        wstring kind;
        if (n->hwndFrom == g_changes && row < g_changeRows.size() && g_changeRows[row] < ActiveSet().rows.size()) {
            const Change& c = ActiveSet().rows[g_changeRows[row]];
            kind = ChangeName(c.type);
            s = col == 0 ? &kind : col == 1 ? &c.item : col == 2 ? &c.before : &c.after;
        }
        lstrcpynW(it.pszText, s ? s->c_str() : L"", it.cchTextMax);
        break;
    }
    case LVN_ITEMCHANGED: {
        NMLISTVIEW* lv = reinterpret_cast<NMLISTVIEW*>(n);
        if (n->hwndFrom == g_tables && (lv->uNewState & LVIS_SELECTED) && !(lv->uOldState & LVIS_SELECTED) &&
            HasPackage() && lv->iItem >= 0 && static_cast<size_t>(lv->iItem) < g_pkg->tables.size())
            LoadTable(g_pkg->tables[static_cast<size_t>(lv->iItem)]);
        break;
    }
    case LVN_KEYDOWN:
        if (list && reinterpret_cast<NMLVKEYDOWN*>(n)->wVKey == 'C' && GetKeyState(VK_CONTROL) < 0)
            CopyFromList(n->hwndFrom, n->hwndFrom != g_list, 0);
        break;
    default: break;
    }
    return 0;
}

LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_wnd = h;
        g_admin = IsElevated();
        g_before = ReadSnapInfo(BeforeFile());
        CreateControls();
        SendMessageW(g_nav, LB_SETCURSEL, 0, 0);
        g_page[pgInspect].lastFocus = g_nav;
        AcceptDrops(h);
        Status(L"Ready");
        return 0;
    case WM_SIZE: Layout(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, std::max<int>(1, rc.right), std::max<int>(1, rc.bottom));
        HGDIOBJ old = SelectObject(mem, bmp);
        PaintWindow(mem);
        BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top,
               mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wp);
        const bool panel = reinterpret_cast<HWND>(lp) == g_text;
        SetTextColor(dc, T().text);
        SetBkColor(dc, panel ? T().panel : T().bg);
        return reinterpret_cast<LRESULT>(panel ? g_panelBrush : g_bgBrush);
    }
    case WM_CTLCOLORLISTBOX: return reinterpret_cast<LRESULT>(g_bgBrush);
    case WM_CTLCOLORBTN: {                  // the buttons at the top are on the page, the others on the panel
        const HWND b = reinterpret_cast<HWND>(lp);
        return reinterpret_cast<LRESULT>(b == g_open || b == g_transform || b == g_save ? g_bgBrush : g_panelBrush);
    }
    case WM_MEASUREITEM:
        reinterpret_cast<MEASUREITEMSTRUCT*>(lp)->itemHeight = static_cast<UINT>(S(36));
        return TRUE;
    case WM_DRAWITEM:
        if (reinterpret_cast<const DRAWITEMSTRUCT*>(lp)->CtlID != idNav) break;
        DrawNavItem(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_COMMAND: OnCommand(LOWORD(wp), HIWORD(wp)); return 0;
    case WM_NOTIFY:  return OnNotify(reinterpret_cast<NMHDR*>(lp));
    case WM_CONTEXTMENU: {
        const HWND c = reinterpret_cast<HWND>(wp);
        if (c != g_list && c != g_grid && c != g_changes) break;
        ListMenu(c, { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) });
        return 0;
    }
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wp);
        wstring package;
        InspectOptions opts;
        for (UINT i = 0, n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < n; ++i) {
            UINT len = DragQueryFileW(drop, i, nullptr, 0);
            wstring path(static_cast<size_t>(len) + 1, L'\0');
            DragQueryFileW(drop, i, &path[0], len + 1);
            path.resize(len);
            if (EndsWith(path, L".mst")) opts.transforms.push_back(path);
            else if (package.empty()) package = path;
        }
        DragFinish(drop);
        if (package.empty()) { if (!opts.transforms.empty()) AddTransforms(opts.transforms); }
        else if (g_view == vCompare && HasPackage() && opts.transforms.empty()) StartCompare(package);
        else OpenPackage(package, opts);
        SetFocus(g_nav);
        return 0;
    }
    case WM_LOADED: {
        std::unique_ptr<Package> p(reinterpret_cast<Package*>(lp));
        if (wp == g_generation) PackageLoaded(std::move(p));
        return 0;
    }
    case WM_WORKDONE:
        WorkDone(std::unique_ptr<WorkResult>(reinterpret_cast<WorkResult*>(lp)));
        return 0;
    case WM_PROGRESS:
        if (g_snapBusy)
            Status(lp == 0 ? L"Reading files: " + FormatCount(wp) : lp == 1 ? L"Reading registry keys: " + FormatCount(wp) : wstring(L"Sorting and comparing..."));
        return 0;
    case WM_TABLE: {
        std::unique_ptr<TableResult> r(reinterpret_cast<TableResult*>(lp));
        if (wp == g_tableGeneration) TableLoaded(std::move(r));
        return 0;
    }
    default: break;
    }
    LRESULT r = 0;
    return PageMessage(pgInspect, h, msg, wp, lp, r) ? r : DefWindowProcW(h, msg, wp, lp);
}

HWND Create(HWND parent) { return MakePageWindow(parent, L"PCToolkitInspector", WndProc); }
void Look(int oldDpi) {
    ScaleColumns(g_grid, oldDpi);           // the other lists fill the window
    // A list view takes its row height from its image list, so a blank one adds space.
    static HIMAGELIST spacer = nullptr;
    HIMAGELIST old = spacer;
    spacer = ImageList_Create(1, S(24), ILC_COLOR32, 1, 1);
    for (HWND h : { g_list, g_tables, g_grid, g_changes }) { ThemeList(h); ListView_SetImageList(h, spacer, LVSIL_SMALL); }
    if (old) ImageList_Destroy(old);
    for (HWND h : { g_text, g_filter, g_nav }) ThemeScroll(h);
    auto mono = [](HWND h) { SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(g_mono), TRUE); };
    for (HWND h : g_cmdEdit) { mono(h); SendMessageW(h, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0); }
    SendMessageW(g_filter, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    if (g_view == vDetection) mono(g_text);
    SendMessageW(g_nav, LB_SETITEMHEIGHT, 0, S(36));
    Layout();
}
void SettingsChanged() {
    FillCommands();
    InvalidateRect(g_wnd, nullptr, TRUE);
}
bool Key(MSG& m) {
    if (m.message != WM_KEYDOWN || GetKeyState(VK_SHIFT) < 0 || GetKeyState(VK_MENU) < 0) return false;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    const int id = ctrl ? (m.wParam == 'O' ? idOpen : m.wParam == 'S' ? idSave : 0) : m.wParam == VK_F5 ? idRefresh : 0;
    if (id) OnCommand(id, 0);
    return id != 0;
}
bool CanClose() {
    return !g_snapBusy || Ask(L"A snapshot of this PC is still being taken on the Package Inspector page. Close anyway?\n\nThat snapshot will be lost.", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}
void Close() {
    if (g_cancel) *g_cancel = true;
    if (g_snapCancel) *g_snapCancel = true;
}
}

const Page kInspect = { L"Package Inspector", IDI_INSPECT, Create, Look, SettingsChanged, Key, CanClose, nullptr, Close, nullptr, nullptr, wstring(), false };

void InspectOpen(const InspectJob& j) {
    ShowPage(pgInspect);
    InspectOptions opts;
    opts.transforms = j.transforms;
    if (!j.file.empty()) OpenPackage(j.file, opts);
    else if (!j.transforms.empty()) AddTransforms(j.transforms);
}
