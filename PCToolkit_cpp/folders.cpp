// folders.cpp - The Folder sizes page: a folder tree with the size of every folder and subfolder.

#include "common.h"

#include <shlwapi.h>

namespace {
typedef U64 u64;

// ---------------------------------------------------------------------------
// Folder tree
// ---------------------------------------------------------------------------

struct Totals {
    u64 size = 0;       // sum of file lengths
    u64 alloc = 0;      // space allocated on disk
    u64 files = 0;
    u64 folders = 0;    // subfolders at any depth
    u64 errors = 0;     // folders that could not be read
    u64 unscanned = 0;  // folders a stopped scan never got to
    u64 newest = 0;     // latest file write time (FILETIME)
    void Add(const Totals& o)
    {
        size += o.size; alloc += o.alloc; files += o.files;
        folders += o.folders; errors += o.errors;
        unscanned += o.unscanned;   // may be a wrapped "minus one", which adds up correctly
        newest = std::max(newest, o.newest);
    }
};

struct Node {
    wstring name;               // the root node holds the full path
    Node* parent = nullptr;
    std::vector<Node*> kids;
    Totals total;               // this folder and everything below it
    Totals own;                 // files directly in this folder
    DWORD err = 0;
    unsigned sortStamp = 0;
    bool link = false;          // junction or symbolic link, not followed
    bool scanned = false;
    bool expanded = false;
    Node() { total.unscanned = 1; }     // itself, until it is scanned
};

static void FreeKids(Node* n)
{
    std::vector<Node*> stack;
    stack.swap(n->kids);
    while (!stack.empty()) {
        Node* x = stack.back();
        stack.pop_back();
        stack.insert(stack.end(), x->kids.begin(), x->kids.end());
        delete x;
    }
}

static wstring NodePath(const Node* n)
{
    std::vector<const Node*> chain;
    for (; n; n = n->parent) chain.push_back(n);
    wstring p;
    for (size_t i = chain.size(); i-- > 0;) {
        if (!p.empty() && p.back() != L'\\') p += L'\\';
        p += chain[i]->name;
    }
    return p;
}

// False when nothing could be learned about the folder, so showing "0 bytes" would be wrong.
static bool SizeKnown(const Node* n)
{
    if (n->link || !n->scanned) return false;
    return !n->err || n->own.files || !n->kids.empty();
}

static wstring StatusText(const Node* n)
{
    DWORD err = n->err;
    if (n->link) return L"link, not followed";
    if (!n->scanned) return L"not scanned";
    if (!err && (n->total.unscanned || n->total.errors)) return L"partial";   // something below is missing
    if (!err) return L"";
    if (err == ERROR_ACCESS_DENIED) return L"access denied";
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return L"not found";
    return L"could not be read, error " + std::to_wstring(err);
}

// ---------------------------------------------------------------------------
// Multithreaded scanner
// ---------------------------------------------------------------------------

#define WM_SCANDONE (WM_APP + 1)
#define WM_DRIVE (WM_APP + 3)       // the numbers of the drive are in
#define WM_LOOKED (WM_APP + 2)      // the folder to scan was looked up

struct Scan {
    SRWLOCK lock = SRWLOCK_INIT;            // guards everything below and the tree
    CONDITION_VARIABLE wake = CONDITION_VARIABLE_INIT;
    std::vector<Node*> queue;
    Node* root = nullptr;
    Node* current = nullptr;
    int active = 0;

    volatile LONG stop = 0;
    volatile LONG workers = 0;
    HWND notify = nullptr;                  // gets WM_SCANDONE
    ULONGLONG started = 0, elapsed = 0;
    bool running = false;  // UI thread only
};
static Scan g_scan;

struct SubDir { wstring name; bool link; };

static DWORD ReparseTag(const wstring& path)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(path.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    FindClose(h);
    return (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? fd.dwReserved0 : 0;
}

static void AddEntry(const wstring& dir, const wchar_t* name, size_t len, DWORD attr, DWORD tag,
    u64 size, u64 alloc, u64 written, std::vector<SubDir>& subs, Totals& own)
{
    if (name[0] == L'.' && (len == 1 || (len == 2 && name[1] == L'.'))) return;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        SubDir s = { wstring(name, len), false };
        if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
            // Junctions, symlinks and mount points lead elsewhere, so following them would
            // count data twice or loop. OneDrive folders are reparse points too, but not
            // "name surrogates", and are scanned normally.
            if (!tag) tag = ReparseTag(dir + (dir.back() == L'\\' ? L"" : L"\\") + s.name);
            s.link = IsReparseTagNameSurrogate(tag) != 0;
        }
        subs.push_back(std::move(s));
    } else {
        own.files++;
        own.size += size;
        own.alloc += alloc;
        own.newest = std::max(own.newest, written);
    }
}

// Lists one folder (not recursive). Returns 0 or a Win32 error.
static DWORD ListFolder(const wstring& dir, std::vector<BYTE>& buf, std::vector<SubDir>& subs, Totals& own)
{
    // Reading through a directory handle returns name, length and allocated size in 64 KB
    // batches, so "size on disk" costs no extra call per file.
    HANDLE h = CreateFileW(dir.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();

    bool first = true;
    DWORD err = 0;
    for (;;) {
        if (g_scan.stop) break;
        if (!GetFileInformationByHandleEx(h, first ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo,
                buf.data(), (DWORD)buf.size())) {
            err = GetLastError();
            break;
        }
        first = false;
        for (BYTE* p = buf.data();;) {
            FILE_ID_BOTH_DIR_INFO* e = (FILE_ID_BOTH_DIR_INFO*)p;
            // For reparse points the EaSize field carries the reparse tag.
            AddEntry(dir, e->FileName, e->FileNameLength / sizeof(wchar_t), e->FileAttributes, e->EaSize,
                (u64)e->EndOfFile.QuadPart, (u64)e->AllocationSize.QuadPart,
                (u64)e->LastWriteTime.QuadPart, subs, own);
            if (!e->NextEntryOffset) break;
            p += e->NextEntryOffset;
        }
    }
    CloseHandle(h);
    if (err == ERROR_NO_MORE_FILES || (first && err == ERROR_FILE_NOT_FOUND)) return 0;
    if (!err || !first || err == ERROR_ACCESS_DENIED) return err;

    // Some network servers and file systems don't support that query.
    WIN32_FIND_DATAW fd;
    h = FindFirstFileExW((dir + (dir.back() == L'\\' ? L"*" : L"\\*")).c_str(), FindExInfoBasic, &fd,
        FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND ? 0 : err;
    }
    do {
        u64 size = ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        u64 written = ((u64)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        AddEntry(dir, fd.cFileName, wcslen(fd.cFileName), fd.dwFileAttributes, fd.dwReserved0,
            size, (size + 4095) & ~4095ull /* estimate */, written, subs, own);
    } while (!g_scan.stop && FindNextFileW(h, &fd));
    err = g_scan.stop ? 0 : GetLastError();
    FindClose(h);
    return err == ERROR_NO_MORE_FILES ? 0 : err;
}

static DWORD WINAPI ScanWorker(void*)
{
    Scan& s = g_scan;
    std::vector<BYTE> buf(64 * 1024);
    std::vector<SubDir> subs;

    AcquireSRWLockExclusive(&s.lock);
    for (;;) {
        while (s.queue.empty() && s.active > 0 && !s.stop)
            SleepConditionVariableSRW(&s.wake, &s.lock, INFINITE, 0);
        if (s.stop || s.queue.empty()) break;
        Node* n = s.queue.back();
        s.queue.pop_back();
        s.active++;
        s.current = n;
        wstring path = Long(NodePath(n));
        ReleaseSRWLockExclusive(&s.lock);

        subs.clear();
        Totals own;
        DWORD err = ListFolder(path, buf, subs, own);
        if (s.stop) {       // the listing may be cut short, so leave this folder as not scanned
            AcquireSRWLockExclusive(&s.lock);
            s.active--;
            break;
        }
        std::vector<Node*> kids;
        kids.reserve(subs.size());
        Totals delta = own;
        for (SubDir& d : subs) {
            Node* k = new Node;
            k->name = std::move(d.name);
            k->parent = n;
            k->link = d.link;
            if (d.link) k->total.unscanned = 0;
            else { delta.folders++; delta.unscanned++; }
            kids.push_back(k);
        }
        if (err) delta.errors++;
        delta.unscanned--;      // this folder is done

        AcquireSRWLockExclusive(&s.lock);
        n->err = err;
        n->scanned = true;
        n->own = own;
        n->kids.swap(kids);
        for (Node* k : n->kids)
            if (!k->link) s.queue.push_back(k);
        for (Node* a = n; a; a = a->parent) a->total.Add(delta);
        s.active--;
        if (!s.queue.empty() || s.active == 0) WakeAllConditionVariable(&s.wake);
    }
    WakeAllConditionVariable(&s.wake);
    ReleaseSRWLockExclusive(&s.lock);

    HWND notify = s.notify;
    if (InterlockedDecrement(&s.workers) == 0 && notify) PostMessageW(notify, WM_SCANDONE, 0, 0);
    return 0;
}

// Lets an elevated process read folders that even administrators are denied.
// Only while a scan runs, so the other pages never work with it.
static void BackupPrivilege(bool on)
{
    HANDLE t;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &t)) return;
    TOKEN_PRIVILEGES tp = {};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = on ? SE_PRIVILEGE_ENABLED : 0;
    if (LookupPrivilegeValueW(nullptr, L"SeBackupPrivilege", &tp.Privileges[0].Luid))
        AdjustTokenPrivileges(t, FALSE, &tp, 0, nullptr, nullptr);
    CloseHandle(t);
}

// The node must already be part of g_scan's tree. No scan may be running.
// With wait set, returns only after every scan thread has exited.
static bool StartScan(Node* n, bool wait)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int count = std::min(std::max((int)si.dwNumberOfProcessors, 4), 16);
    g_scan.stop = 0;
    g_scan.active = 0;
    g_scan.current = nullptr;
    g_scan.queue.assign(1, n);
    g_scan.started = GetTickCount64();
    std::vector<HANDLE> threads;
    for (int i = 0; i < count; ++i) {
        HANDLE t = CreateThread(nullptr, 0, ScanWorker, nullptr, CREATE_SUSPENDED, nullptr);
        if (t) threads.push_back(t);
    }
    g_scan.workers = (LONG)threads.size();
    g_scan.running = !threads.empty();
    if (g_scan.running) BackupPrivilege(true);
    for (HANDLE t : threads) ResumeThread(t);
    for (HANDLE t : threads) {
        if (wait) WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
    }
    return g_scan.running;
}

static void StopScan()
{
    InterlockedExchange(&g_scan.stop, 1);
    AcquireSRWLockExclusive(&g_scan.lock);
    WakeAllConditionVariable(&g_scan.wake);
    ReleaseSRWLockExclusive(&g_scan.lock);
}

// Cleans up a typed path. Returns 0 or a Win32 error.
static DWORD NormalizePath(wstring& p)
{
    size_t a = p.find_first_not_of(L" \t\""), b = p.find_last_not_of(L" \t\"");
    p = a == wstring::npos ? L"" : p.substr(a, b - a + 1);
    if (p.empty()) return ERROR_PATH_NOT_FOUND;
    wchar_t buf[32768];
    DWORD n = ExpandEnvironmentStringsW(p.c_str(), buf, 32768);
    if (n && n <= 32768) p = buf;
    if (p.size() == 2 && p[1] == L':') p += L'\\';
    n = GetFullPathNameW(p.c_str(), 32768, buf, nullptr);
    if (n && n < 32768) p = buf;
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    DWORD attr = GetFileAttributesW(Long(p).c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        return e == ERROR_ACCESS_DENIED ? 0 : e;    // let the scan report it
    }
    return (attr & FILE_ATTRIBUTE_DIRECTORY) ? 0 : ERROR_DIRECTORY;
}

static bool IsUncPath(const wstring& p)
{
    if (_wcsnicmp(p.c_str(), L"\\\\?\\UNC\\", 8) == 0) return true;
    return p.size() > 2 && p.compare(0, 2, L"\\\\") == 0 && p[2] != L'?' && p[2] != L'.';
}

static bool IsMappedDrive(const wstring& p)
{
    size_t i = p.compare(0, 4, L"\\\\?\\") == 0 ? 4 : p.find_first_not_of(L" \t\"");
    if (i == wstring::npos || i + 1 >= p.size() || p[i + 1] != L':') return false;
    wchar_t root[] = { p[i], L':', L'\\', 0 };
    return GetDriveTypeW(root) == DRIVE_REMOTE;
}


// ---------------------------------------------------------------------------
// Row model: the expanded part of the tree, flattened for the list view
// ---------------------------------------------------------------------------

enum Col { C_NAME, C_SIZE, C_PCT, C_ALLOC, C_FILES, C_FOLDERS, C_NEWEST, C_COUNT };
static const Column kCols[C_COUNT] = {
    { L"Folder", 380, false }, { L"Size", 100, true }, { L"% of parent", 160, false },
    { L"Size on disk", 100, true }, { L"Files", 85, true }, { L"Folders", 80, true },
    { L"Newest file", 130, false },
};

// Numbers are copied here so painting never touches data the scan threads are changing.
struct Row {
    Node* n;
    bool own;           // the "[Files in this folder]" row
    int depth;
    Totals t;
    double pct;
    DWORD err;
    bool link, known, hasKids, expanded;    // known: see SizeKnown
    wstring status;
};
static std::vector<Row> g_rows;
static int g_sortCol = C_SIZE;
static bool g_sortDesc = true;
static unsigned g_stamp = 1;            // bumped when sizes or the sort order change

static const wchar_t kFilesRow[] = L"[Files in this folder]";

static int CompareTotals(const Totals& a, const Totals& b)
{
    u64 x, y;
    switch (g_sortCol) {
    case C_ALLOC:   x = a.alloc;   y = b.alloc;   break;
    case C_FILES:   x = a.files;   y = b.files;   break;
    case C_FOLDERS: x = a.folders; y = b.folders; break;
    case C_NEWEST:  x = a.newest;  y = b.newest;  break;
    default:        x = a.size;    y = b.size;    break;
    }
    return x < y ? -1 : x > y ? 1 : 0;
}

static bool NodeLess(const Node* a, const Node* b)
{
    if (g_sortCol != C_NAME) {
        int c = CompareTotals(a->total, b->total);
        if (c) return g_sortDesc ? c > 0 : c < 0;
    }
    int c = StrCmpLogicalW(a->name.c_str(), b->name.c_str());
    if (g_sortCol == C_NAME && g_sortDesc) return c > 0;
    return c < 0;
}

static double Percent(u64 part, u64 whole) { return whole ? 100.0 * (double)part / (double)whole : 0.0; }

static void AppendRows(Node* n, int depth)
{
    Row r = { n, false, depth, n->total, n->parent ? Percent(n->total.size, n->parent->total.size) : 100.0,
        n->err, n->link, SizeKnown(n), !n->kids.empty(), n->expanded, L"" };
    // While a scan is running nearly everything is unfinished, so only label it afterwards.
    if (n->link || n->err || !g_scan.running) r.status = StatusText(n);
    g_rows.push_back(r);
    if (!n->expanded || n->kids.empty()) return;

    if (n->sortStamp != g_stamp) {
        std::sort(n->kids.begin(), n->kids.end(), NodeLess);
        n->sortStamp = g_stamp;
    }
    bool ownPending = g_set.folders.showFilesRow && n->own.files > 0;
    Row ownRow = { n, true, depth + 1, n->own, Percent(n->own.size, n->total.size), 0, false, true, false, false, L"" };
    for (Node* k : n->kids) {
        if (ownPending && g_sortCol != C_NAME) {
            int c = CompareTotals(n->own, k->total);
            if (g_sortDesc ? c > 0 : c < 0) { g_rows.push_back(ownRow); ownPending = false; }
        }
        AppendRows(k, depth + 1);
    }
    if (ownPending) g_rows.push_back(ownRow);
}

static wstring RowName(const Row& r)
{
    if (r.own) return kFilesRow;
    return r.status.empty() ? r.n->name : r.n->name + L"  (" + r.status + L")";
}

static wstring RowText(const Row& r, int col)
{
    if (!r.known && col != C_NAME) return L"";     // no size known, so not "0 bytes"
    switch (col) {
    case C_NAME:    return RowName(r);
    case C_SIZE:    return FormatSize(r.t.size, g_set.folders.units);
    case C_PCT:     return FormatDecimal(r.pct) + L" %";
    case C_ALLOC:   return FormatSize(r.t.alloc, g_set.folders.units);
    case C_FILES:   return FormatCount(r.t.files);
    case C_FOLDERS: return r.own ? L"" : FormatCount(r.t.folders);
    case C_NEWEST:  return FileTimeText(r.t.newest);
    }
    return L"";
}

// ---------------------------------------------------------------------------
// Export (every folder in the tree, whether or not it is expanded)
// ---------------------------------------------------------------------------

static std::string CsvField(const wstring& s)
{
    std::string o = "\"";
    for (char c : ToUtf8(s)) { if (c == '"') o += '"'; o += c; }
    return o + "\"";
}

// Returns 0 or a Win32 error. A .txt name gives an indented tree, anything else CSV.
static DWORD ExportTree(const wstring& file)
{
    bool text = EndsWith(file, L".txt");
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();

    std::string out = "\xEF\xBB\xBF";       // BOM, so Excel reads it as UTF-8
    if (!text)
        out += "Path,Level,Size (bytes),Size on disk (bytes),% of parent,Files,Folders,Newest file,Status\r\n";
    struct Item { Node* n; int depth; wstring path; };
    std::vector<Item> stack;
    stack.push_back({ g_scan.root, 0, g_scan.root->name });
    bool ok = true;
    while (ok && !stack.empty()) {
        Item it = std::move(stack.back());
        stack.pop_back();
        Node* n = it.n;
        const Totals& t = n->total;
        double pct = n->parent ? Percent(t.size, n->parent->total.size) : 100.0;
        wstring status = StatusText(n);
        if (text) {
            wstring size = !SizeKnown(n) ? L"-" : FormatSize(t.size, g_set.folders.units);
            if (size.size() < 14) size.insert(0, 14 - size.size(), L' ');
            out += ToUtf8(size + L"  " + wstring((size_t)it.depth * 2, L' ') + n->name +
                (status.empty() ? L"" : L"  (" + status + L")") + L"\r\n");
        } else {
            char num[160];
            unsigned tenths = (unsigned)(pct * 10.0 + 0.5);
            snprintf(num, sizeof(num), ",%d,%llu,%llu,%u.%u,%llu,%llu,", it.depth, t.size, t.alloc,
                tenths / 10, tenths % 10, t.files, t.folders);
            if (!SizeKnown(n) && !n->link)        // empty numbers rather than misleading zeros
                snprintf(num, sizeof(num), ",%d,,,,,,", it.depth);
            out += CsvField(it.path) + num + ToUtf8(FileTimeText(t.newest)) + "," + CsvField(status) + "\r\n";
        }
        std::vector<Node*> kids = n->kids;
        std::sort(kids.begin(), kids.end(), NodeLess);
        for (size_t i = kids.size(); i-- > 0;)
            stack.push_back({ kids[i], it.depth + 1,
                it.path + (it.path.back() == L'\\' ? L"" : L"\\") + kids[i]->name });
        if (out.size() > (1u << 20)) { ok = WriteAll(h, out); out.clear(); }
    }
    ok = ok && WriteAll(h, out);
    DWORD err = ok ? 0 : GetLastError();
    CloseHandle(h);
    return ok ? 0 : (err ? err : ERROR_WRITE_FAULT);
}

// ---------------------------------------------------------------------------
// The page
// ---------------------------------------------------------------------------

enum {
    ID_DRIVES = 100, ID_PATH, ID_BROWSE, ID_SCAN, ID_EXPORT, ID_OPTIONS, ID_LIST,
    IDM_UNITS = 200, IDM_SHOWFILES = IDM_UNITS + 4, IDM_COLLAPSE, IDM_ADMIN,
    IDM_TOGGLE, IDM_EXPANDALL, IDM_OPEN, IDM_CMD, IDM_POWERSHELL, IDM_COPY, IDM_RESCAN, IDM_STAGE, IDM_PICKED,
    IDM_DRIVE0 = 300,       // up to 26 drives
};

// The shared theme, plus two colours only this page needs.
struct Palette { COLORREF text, dim, list, line, sel, selIdle, bar, warn, accent; };
static Palette g_pal;

static HWND g_wnd, g_path, g_list, g_header, g_scanBtn, g_exportBtn, g_btn[5];
static HIMAGELIST g_rowHeight;
static HICON g_icoFolder, g_icoFile;
static bool g_admin;
static History g_recent(g_set.folders.recentFolders, g_set.folders.recentCount);
static bool g_picked = false;           // an entry was chosen in the open list

static int SelectedIndex() { return ListView_GetNextItem(g_list, -1, LVNI_SELECTED); }

static void SelectRow(int i, bool scroll)
{
    ClearSelection(g_list);
    if (i < 0) return;
    ListView_SetItemState(g_list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    if (scroll) ListView_EnsureVisible(g_list, i, FALSE);
}

// An elevated program normally doesn't see the user's mapped drives, so restarting on one would fail.
static bool CanRestartAsAdmin()
{
    return !g_admin && !IsMappedDrive(g_scan.root ? g_scan.root->name : WindowText(g_path));
}

// The strip under the list: the drive that holds the scanned folder. Before the first scan, the
// folder in the box. Asking a PC that is off can take half a minute, so it runs on its own thread.
struct Drive { int id = 0; wstring path, name; u64 size = 0, free = 0; DWORD err = 0; bool known = false; };
static Drive g_drive;               // id: the latest one asked for. Results of older ones are ignored
static RECT g_driveAt;

static void ReadDrive(Drive& d)
{
    std::vector<wchar_t> root(32768);
    wchar_t label[MAX_PATH + 1] = L"";
    wstring at = d.path;
    if (at.back() != L'\\') at += L'\\';
    ULARGE_INTEGER avail = {}, total = {}, free = {};
    if (!GetDiskFreeSpaceExW(at.c_str(), &avail, &total, &free)) { d.err = GetLastError(); return; }
    d.size = total.QuadPart;
    d.free = std::min(free.QuadPart, total.QuadPart);       // with a disk quota the size is only this user's part
    if (!GetVolumePathNameW(at.c_str(), root.data(), (DWORD)root.size())) lstrcpynW(root.data(), at.c_str(), (int)root.size());
    GetVolumeInformationW(root.data(), label, MAX_PATH + 1, nullptr, nullptr, nullptr, nullptr, 0);
    d.name = root.data();
    while (!d.name.empty() && d.name.back() == L'\\') d.name.pop_back();
    if (label[0]) d.name = wstring(label) + L" (" + d.name + L")";
}

static void RefreshDrive(const wstring& path)
{
    if (path.empty()) return;
    Drive* d = new Drive;
    d->id = g_drive.id + 1;
    d->path = path;
    if (path != g_drive.path) { g_drive = Drive(); g_drive.path = path; }      // not the old drive's numbers under a new folder
    g_drive.id = d->id;
    InvalidateRect(g_wnd, &g_driveAt, FALSE);
    HWND to = g_wnd;
    std::thread([d, to] {
        ReadDrive(*d);
        d->known = true;
        if (!PostMessageW(to, WM_DRIVE, 0, (LPARAM)d)) delete d;      // window already closed
    }).detach();
}

static void DrawDrive(HDC dc)
{
    const Theme& t = T();
    RECT r = g_driveAt;
    Fill(dc, r, t.bg);
    r.left += S(12);
    r.right -= S(12);
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ old = SelectObject(dc, g_font);
    auto put = [&](const wstring& s, HFONT f, COLORREF c, int most) {
        SelectObject(dc, f);
        SIZE z = {};
        GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &z);
        RECT a = { r.left, r.top, std::min(r.right, (LONG)(r.left + std::min((int)z.cx, most))), r.bottom };
        DrawTextIn(dc, s, a, c);
        r.left = a.right;
    };
    const int all = r.right - r.left;
    if (g_drive.path.empty()) {}
    else if (!g_drive.known) put(L"Reading the drive size...", g_font, t.muted, all);
    else if (g_drive.err || !g_drive.size) put(L"The size of this drive isn't available. " + (g_drive.err ? ErrorText((HRESULT)g_drive.err) : wstring()), g_font, t.muted, all);
    else {
        const u64 used = g_drive.size - g_drive.free;
        const double pct = Percent(used, g_drive.size);
        const bool low = pct > 90.0;
        put(g_drive.name, g_bold, t.text, all * 30 / 100);
        const struct { const wchar_t* what; wstring value; COLORREF c; } parts[] = {
            { L"Drive size ", FormatSize(g_drive.size, U_AUTO), t.text },
            { L"Used ", FormatSize(used, U_AUTO) + L" (" + FormatDecimal(pct) + L"%)", t.text },
            { L"Free ", FormatSize(g_drive.free, U_AUTO) + L" (" + FormatDecimal(100.0 - pct) + L"%)", low ? t.warn : t.text } };
        for (auto& p : parts) { r.left += S(28); put(p.what, g_font, t.muted, all); put(p.value, g_bold, p.c, all); }
        r.left += S(28);
        r.right = std::min(r.right, (LONG)(r.left + S(280)));
        if (r.right - r.left >= S(60)) {
            const int mid = (r.top + r.bottom) / 2;
            RECT bar = { r.left, mid - S(5), r.right, mid + S(5) };
            Fill(dc, bar, t.line);
            bar.right = bar.left + (int)((bar.right - bar.left) * pct / 100.0);
            Fill(dc, bar, low ? t.warn : t.accent);
        }
    }
    SelectObject(dc, old);
}

static void UpdateStatus()
{
    wstring s;
    if (!g_scan.root) {
        s = L"Choose a folder or drive, then select Scan.";
    } else {
        AcquireSRWLockShared(&g_scan.lock);
        Totals t = g_scan.root->total;
        wstring where = g_scan.running && g_scan.current ? NodePath(g_scan.current) : L"";
        ReleaseSRWLockShared(&g_scan.lock);
        const wchar_t* sep = L"    ";
        u64 ms = g_scan.running ? GetTickCount64() - g_scan.started : g_scan.elapsed;
        s = FormatSize(t.size, U_AUTO) + L" in " + FormatCount(t.files) + L" files, " +
            FormatCount(t.folders) + L" folders" + sep + FormatDecimal((double)ms / 1000.0) + L" s";
        if (t.errors)
            s += sep + FormatCount(t.errors) + (t.errors == 1 ? L" folder" : L" folders") + L" could not be read" +
                (g_scan.running || !CanRestartAsAdmin() ? L"" : L" (try Options > Restart as administrator)");
        if (g_scan.running) s = (g_scan.stop ? L"Stopping...    " : L"Scanning...    ") + s + sep + where;
        else if (t.unscanned)
            s = L"Stopped, sizes are partial (" + FormatCount(t.unscanned) +
                (t.unscanned == 1 ? L" folder" : L" folders") + L" not scanned)    " + s;
    }
    PageStatus(pgFolders, s);
}

// Rebuilds the visible rows, keeping the selection on the same folder.
static void Rebuild(bool dataChanged)
{
    int sel = SelectedIndex();
    Node* selNode = sel >= 0 && sel < (int)g_rows.size() ? g_rows[sel].n : nullptr;
    bool selOwn = selNode && g_rows[sel].own;
    if (dataChanged) ++g_stamp;
    g_rows.clear();
    if (g_scan.root) {
        AcquireSRWLockExclusive(&g_scan.lock);
        AppendRows(g_scan.root, 0);
        ReleaseSRWLockExclusive(&g_scan.lock);
    }
    ListView_SetItemCountEx(g_list, (int)g_rows.size(), LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
    if (selNode) {
        int now = -1;
        for (size_t i = 0; i < g_rows.size(); ++i)
            if (g_rows[i].n == selNode && g_rows[i].own == selOwn) { now = (int)i; break; }
        if (now != sel) SelectRow(now, false);
    }
    InvalidateRect(g_list, nullptr, FALSE);
}

// Looking for a folder on a PC that is off can take half a minute, so it runs on its own thread.
struct Looked { int id; wstring typed, path; DWORD err; };
static int g_lookId = 0;            // the latest one. Results of older ones are ignored
static bool g_looking = false;

static void UpdateButtons()
{
    SetWindowTextW(g_scanBtn, g_scan.running ? L"Stop" : L"Scan");
    Enable(g_scanBtn, !(g_scan.running && g_scan.stop), g_list);
    Enable(g_exportBtn, g_scan.root && !g_scan.running, g_list);
    InvalidateRect(g_scanBtn, nullptr, FALSE);
    PageBusy(pgFolders, g_scan.running || g_looking);
}

static void BeginScan(Node* n)
{
    g_scan.notify = g_wnd;
    if (!StartScan(n, false)) Ask(L"Windows could not start the scan threads.", MB_ICONERROR);
    SetTimer(g_wnd, 1, 300, nullptr);
    UpdateButtons();
    Rebuild(true);
    UpdateStatus();
}

static void ScanFromPathBox()
{
    if (g_scan.running) return;
    Looked* l = new Looked{ ++g_lookId, WindowText(g_path), wstring(), 0 };
    g_looking = true;
    UpdateButtons();
    if (!l->typed.empty()) PageStatus(pgFolders, L"Looking for " + l->typed + L"...");
    HWND to = g_wnd;
    std::thread([l, to] {
        l->path = l->typed;
        l->err = NormalizePath(l->path);
        if (!PostMessageW(to, WM_LOOKED, 0, (LPARAM)l)) delete l;     // window already closed
    }).detach();
}

static void OnLooked(Looked* raw)
{
    std::unique_ptr<Looked> l(raw);
    if (l->id != g_lookId) return;
    g_looking = false;
    UpdateButtons();
    if (g_scan.running) return;                     // another scan was started meanwhile
    const wstring& p = l->path;
    if (l->err) {
        UpdateStatus();
        const wstring why = L"Can't scan \"" + p + L"\"." , more = l->err == ERROR_DIRECTORY ? wstring(L"That is a file, not a folder.") : ErrorText((HRESULT)l->err);
        // Not over Settings or on top of another page: the status line is enough there.
        if (CurrentPage() != pgFolders || !IsWindowEnabled(g_main)) { PageStatus(pgFolders, why + L" " + more); return; }
        Ask(why + L"\n\n" + more, MB_ICONWARNING);
        SetFocus(g_path);
        return;
    }
    if (WindowText(g_path) == l->typed) SetWindowTextW(g_path, p.c_str());      // unless something else was typed since
    g_set.folders.lastPath = p;
    g_recent.Add(p);

    g_rows.clear();
    ListView_SetItemCountEx(g_list, 0, 0);
    if (g_scan.root) { FreeKids(g_scan.root); delete g_scan.root; }
    g_scan.root = new Node;
    g_scan.root->name = p;
    g_scan.root->expanded = true;
    BeginScan(g_scan.root);
    RefreshDrive(p);
    SelectRow(0, true);
    if (CurrentPage() == pgFolders) SetFocus(g_list);
}

static void RescanNode(Node* n)
{
    if (g_scan.running || n->link) return;
    // Take the folder's old totals out of its parents, then scan it again.
    for (Node* a = n->parent; a; a = a->parent) {
        a->total.size -= n->total.size;
        a->total.alloc -= n->total.alloc;
        a->total.files -= n->total.files;
        a->total.folders -= n->total.folders;
        a->total.errors -= n->total.errors;
        a->total.unscanned += 1 - n->total.unscanned;   // n itself becomes unscanned again
    }
    g_rows.clear();
    FreeKids(n);
    n->total = n->own = Totals();
    n->total.unscanned = 1;
    n->scanned = false;
    n->err = 0;
    for (Node* a = n->parent; a; a = a->parent) {   // a maximum can't be subtracted
        a->total.newest = a->own.newest;
        for (Node* k : a->kids) a->total.newest = std::max(a->total.newest, k->total.newest);
    }
    BeginScan(n);
    for (size_t i = 0; i < g_rows.size(); ++i)
        if (g_rows[i].n == n && !g_rows[i].own) { SelectRow((int)i, true); break; }
}

static void SetExpanded(int i, bool on)
{
    if (i < 0 || i >= (int)g_rows.size() || g_rows[i].own || !g_rows[i].hasKids) return;
    if (g_rows[i].expanded == on) return;
    g_rows[i].n->expanded = on;
    Rebuild(false);
}

static void ExpandAll(int i)
{
    if (i < 0 || g_rows[i].own) return;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    AcquireSRWLockExclusive(&g_scan.lock);
    std::vector<Node*> stack(1, g_rows[i].n);
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        if (!n->kids.empty()) n->expanded = true;
        stack.insert(stack.end(), n->kids.begin(), n->kids.end());
    }
    ReleaseSRWLockExclusive(&g_scan.lock);
    Rebuild(false);
    SetCursor(old);
}

static void CollapseAll()
{
    if (!g_scan.root) return;
    AcquireSRWLockExclusive(&g_scan.lock);
    std::vector<Node*> stack(g_scan.root->kids);
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        n->expanded = false;
        stack.insert(stack.end(), n->kids.begin(), n->kids.end());
    }
    ReleaseSRWLockExclusive(&g_scan.lock);
    SelectRow(0, true);
    Rebuild(false);
}



// Starts a console program from the Windows system folder in the given folder. The full path matters:
// with a bare name, Windows could run a program of the same name found in the scanned folder.
static void OpenPrompt(const wchar_t* program, const wstring& folder)
{
    wchar_t sys[MAX_PATH];
    UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    wstring exe = wstring(sys) + L"\\" + program;
    if ((INT_PTR)ShellExecuteW(g_wnd, nullptr, exe.c_str(), nullptr, folder.c_str(), SW_SHOWNORMAL) <= 32)
        Ask(L"Windows couldn't start " + exe + L" in " + folder, MB_ICONWARNING);
}

static void RowCommand(int cmd)
{
    int i = SelectedIndex();
    if (i < 0 || i >= (int)g_rows.size()) return;
    Node* n = g_rows[i].n;
    wstring path = NodePath(n);
    switch (cmd) {
    case IDM_TOGGLE:    SetExpanded(i, !g_rows[i].expanded); break;
    case IDM_EXPANDALL: ExpandAll(i); break;
    case IDM_COPY:      CopyText(path); break;
    case IDM_RESCAN:    RescanNode(n); break;
    case IDM_OPEN:
        Launch(path);
        break;
    case IDM_STAGE:      StageOpen(path, {}); break;
    case IDM_CMD:        OpenPrompt(L"cmd.exe", path); break;
    case IDM_POWERSHELL: OpenPrompt(L"WindowsPowerShell\\v1.0\\powershell.exe", path); break;
    }
}

static void Browse()
{
    wstring p;
    if (!BrowseFor(true, L"Choose a folder to scan", WindowText(g_path), p)) return;
    SetWindowTextW(g_path, p.c_str());
    ScanFromPathBox();
}

static void Export()
{
    wstring file;
    if (!g_scan.root || g_scan.running) return;
    if (!SaveAs(L"CSV for Excel (*.csv)\0*.csv\0Text tree (*.txt)\0*.txt\0", L"csv", L"FolderSizes.csv", file)) return;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    DWORD err = ExportTree(file);
    SetCursor(old);
    if (err) Ask(L"The export failed.\n\n" + ErrorText((HRESULT)err), MB_ICONERROR);
}



static UINT PopupUnder(int buttonId, HMENU m)
{
    RECT r;
    GetWindowRect(GetDlgItem(g_wnd, buttonId), &r);
    return TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, r.left, r.bottom, 0, g_wnd, nullptr);
}

static void DrivesMenu()
{
    HMENU m = CreatePopupMenu();
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(drives & (1u << i))) continue;
        wchar_t root[] = { (wchar_t)(L'A' + i), L':', L'\\', 0 };
        UINT type = GetDriveTypeW(root);
        wstring s = root;
        // Network drives are only named: querying a disconnected one can hang for a while.
        if (type == DRIVE_REMOTE) s += L"\tnetwork";
        else {
            ULARGE_INTEGER avail, total, free;
            if (!GetDiskFreeSpaceExW(root, &avail, &total, &free)) continue;
            s += L"\t" + FormatSize(free.QuadPart, U_AUTO) + L" free of " + FormatSize(total.QuadPart, U_AUTO);
        }
        AppendMenuW(m, MF_STRING, IDM_DRIVE0 + i, s.c_str());
    }
    UINT cmd = PopupUnder(ID_DRIVES, m);
    DestroyMenu(m);
    if (cmd < IDM_DRIVE0 || g_scan.running) return;
    wchar_t root[] = { (wchar_t)(L'A' + cmd - IDM_DRIVE0), L':', L'\\', 0 };
    SetWindowTextW(g_path, root);
    ScanFromPathBox();
}




static void OptionsMenu()
{
    HMENU m = CreatePopupMenu(), units = CreatePopupMenu();
    for (int i = 0; i < 4; ++i) AppendMenuW(units, MF_STRING, IDM_UNITS + i, kUnitNames[i]);
    CheckMenuRadioItem(units, IDM_UNITS, IDM_UNITS + 3, IDM_UNITS + g_set.folders.units, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)units, L"&Units");
    AppendMenuW(m, MF_STRING | (g_set.folders.showFilesRow ? MF_CHECKED : 0), IDM_SHOWFILES, L"Show \"[&Files in this folder]\" rows");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_scan.root ? 0 : MF_GRAYED), IDM_COLLAPSE, L"&Collapse all");
    if (!g_admin) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        bool can = CanRestartAsAdmin();
        AppendMenuW(m, MF_STRING | (can ? 0 : MF_GRAYED), IDM_ADMIN,
            can ? L"Restart PC Toolkit as &administrator" : L"Restart PC Toolkit as &administrator (not for mapped drives)");
    }
    UINT cmd = PopupUnder(ID_OPTIONS, m);
    DestroyMenu(m);
    if (cmd >= IDM_UNITS && cmd < IDM_UNITS + 4) { g_set.folders.units = cmd - IDM_UNITS; InvalidateRect(g_list, nullptr, FALSE); }
    else if (cmd == IDM_SHOWFILES) { g_set.folders.showFilesRow = !g_set.folders.showFilesRow; Rebuild(false); }
    else if (cmd == IDM_COLLAPSE) CollapseAll();
    else if (cmd == IDM_ADMIN) { RestartAsAdmin(L"/folders" + (g_scan.root ? L" \"" + g_scan.root->name + L"\"" : wstring())); return; }
    if (cmd) SaveSettings();
}

static void RowMenu(int x, int y)
{
    int i = SelectedIndex();
    if (i < 0) return;
    const Row r = g_rows[i];
    if (x == -1 && y == -1) {       // Menu key or Shift+F10
        RECT rc;
        ListView_GetItemRect(g_list, i, &rc, LVIR_BOUNDS);
        POINT p = { S(40), rc.bottom };
        ClientToScreen(g_list, &p);
        x = p.x; y = p.y;
    }
    HMENU m = CreatePopupMenu();
    if (r.hasKids) {
        AppendMenuW(m, MF_STRING, IDM_TOGGLE, r.expanded ? L"&Collapse" : L"&Expand");
        AppendMenuW(m, MF_STRING, IDM_EXPANDALL, L"Expand &all below\t*");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(m, MF_STRING, IDM_OPEN, L"&Open in File Explorer");
    bool unc = IsUncPath(g_scan.root->name);    // cmd.exe can't use one as its current folder
    AppendMenuW(m, MF_STRING | (unc ? MF_GRAYED : 0), IDM_CMD,
        unc ? L"Command &Prompt here (not for network paths)" : L"Command &Prompt here");
    AppendMenuW(m, MF_STRING, IDM_POWERSHELL, L"Po&werShell Prompt here");
    AppendMenuW(m, MF_STRING, IDM_COPY, L"Copy pa&th\tCtrl+C");
    AppendMenuW(m, MF_STRING, IDM_STAGE, L"&Stage this folder to PCs");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_scan.running || r.link ? MF_GRAYED : 0), IDM_RESCAN, L"&Rescan this folder\tF5");
    UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, x, y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (cmd) RowCommand((int)cmd);
}

// --- Painting --------------------------------------------------------------

static int GlyphLeft(int depth) { return S(6) + depth * S(18); }

static void DrawRow(HDC dc, int i)
{
    if (i < 0 || i >= (int)g_rows.size()) return;
    const Row& r = g_rows[i];
    const Palette& p = g_pal;
    RECT row;
    ListView_GetItemRect(g_list, i, &row, LVIR_BOUNDS);
    UINT state = ListView_GetItemState(g_list, i, LVIS_SELECTED | LVIS_FOCUSED);
    bool focus = GetFocus() == g_list;
    Fill(dc, row, (state & LVIS_SELECTED) ? (focus ? p.sel : p.selIdle) : p.list);

    COLORREF text = r.err ? p.warn : r.link || r.own || !r.known ? p.dim : p.text;
    int mid = (row.top + row.bottom) / 2, pad = S(8);
    HGDIOBJ oldFont = SelectObject(dc, g_font);
    for (int c = 0; c < C_COUNT; ++c) {
        RECT h;
        Header_GetItemRect(g_header, c, &h);
        RECT cell = { row.left + h.left, row.top, row.left + h.right, row.bottom };
        if (cell.right <= cell.left) continue;
        int saved = SaveDC(dc);
        IntersectClipRect(dc, cell.left, cell.top, cell.right, cell.bottom);
        if (c == C_NAME) {
            int x = cell.left + GlyphLeft(r.depth), ico = S(16);
            if (r.hasKids) DrawChevron(dc, x + S(7), mid, r.expanded ? 1 : 0, p.dim);
            x += S(18);
            HICON icon = r.own ? g_icoFile : g_icoFolder;
            if (icon) DrawIconEx(dc, x, mid - ico / 2, icon, ico, ico, 0, nullptr, DI_NORMAL);
            RECT t = { x + ico + S(6), cell.top, cell.right - S(4), cell.bottom };
            DrawTextIn(dc, RowName(r), t, text, DT_LEFT);
        } else if (c == C_PCT) {
            if (r.known) {
                RECT t = { cell.right - S(62), cell.top, cell.right - pad, cell.bottom };
                RECT bar = { cell.left + pad, mid - S(5), t.left, mid + S(5) };
                int w = bar.right - bar.left;
                if (w > 0) {
                    Frame(dc, bar, p.line);
                    bar.right = bar.left + (int)(w * std::min(r.pct, 100.0) / 100.0 + 0.5);
                    if (bar.right > bar.left) Fill(dc, bar, p.bar);
                }
                DrawTextIn(dc, RowText(r, c), t, text, DT_RIGHT);
            }
        } else {
            RECT t = { cell.left + pad, cell.top, cell.right - pad, cell.bottom };
            DrawTextIn(dc, RowText(r, c), t, text, kCols[c].right ? DT_RIGHT : DT_LEFT);
        }
        RestoreDC(dc, saved);
    }
    SelectObject(dc, oldFont);
    if ((state & LVIS_FOCUSED) && focus) Frame(dc, row, p.accent);
}

// --- Theme and layout --------------------------------------------------------

static void Look(int oldDpi)
{
    const Theme& t = T();
    g_pal = { t.text, t.muted, t.panel, t.line, t.selected, t.line, g_set.dark ? RGB(45,105,160) : RGB(120,178,226), t.warn, t.accent };
    ScaleColumns(g_list, oldDpi);
    ThemeList(g_list);
    g_recent.Look();
    ListView_SetTextBkColor(g_list, g_pal.list);
    // The height of the small image list sets the row height.
    HIMAGELIST old = g_rowHeight;
    g_rowHeight = ImageList_Create(1, S(24), ILC_COLOR32, 1, 1);
    ListView_SetImageList(g_list, g_rowHeight, LVSIL_SMALL);
    if (old) ImageList_Destroy(old);
}

static void Layout()
{
    RECT rc;
    GetClientRect(g_wnd, &rc);
    const int m = S(12), gap = S(6), h = S(30);
    static const int widths[5] = { 84, 84, 74, 80, 88 };
    int right = rc.right - m;
    {
        Placer put;
        for (int i = 4; i >= 1; --i) { right -= S(widths[i]); put(g_btn[i], right, m, S(widths[i]), h); right -= gap; }
        put(g_btn[0], m, m, S(widths[0]), h);
        const int left = m + S(widths[0]) + gap;
        put(g_path, left, m + S(2), std::max(10, right - left), S(320));      // with its list open
        const int top = m + h + S(10);
        g_driveAt = { 0, rc.bottom - S(34), rc.right, rc.bottom };
        put(g_list, 0, top, rc.right, g_driveAt.top - top);
    }
    // The folder column takes whatever width the others leave.
    int others = 0;
    for (int c = 1; c < C_COUNT; ++c) others += ListView_GetColumnWidth(g_list, c);
    ListView_SetColumnWidth(g_list, 0, std::max((int)rc.right - others - GetSystemMetricsForDpi(SM_CXVSCROLL, g_dpi), S(240)));
    InvalidateRect(g_wnd, nullptr, FALSE);
}

// --- List view ---------------------------------------------------------------

static LRESULT CALLBACK ListProc(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR)
{
    switch (m) {
    case WM_CHAR:
        if (wp == L'*' || wp == L'+' || wp == L'-' || wp == 3 || wp == L'\r') return 0;    // handled below
        break;
    case WM_KEYDOWN: {
        int i = SelectedIndex();
        if (i < 0 || i >= (int)g_rows.size()) break;
        const Row& r = g_rows[i];
        bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
        switch (wp) {
        case VK_RIGHT:
            if (r.hasKids && !r.expanded) SetExpanded(i, true);
            else if (r.hasKids) SelectRow(i + 1, true);
            return 0;
        case VK_LEFT:
            if (r.hasKids && r.expanded) SetExpanded(i, false);
            else for (int j = i - 1; j >= 0; --j)
                if (g_rows[j].depth < r.depth) { SelectRow(j, true); break; }
            return 0;
        case VK_ADD:      SetExpanded(i, true); return 0;
        case VK_SUBTRACT: SetExpanded(i, false); return 0;
        case VK_RETURN:   SetExpanded(i, !r.expanded); return 0;
        case VK_MULTIPLY: ExpandAll(i); return 0;
        case '8':         if (shift) { ExpandAll(i); return 0; } break;
        case VK_F5:       RowCommand(IDM_RESCAN); return 0;
        case 'C':         if (ctrl) { RowCommand(IDM_COPY); return 0; } break;
        }
        break;
    }
    }
    return DefSubclassProc(w, m, wp, lp);
}

static LRESULT ListNotify(NMHDR* h)
{
    switch (h->code) {
    case LVN_GETDISPINFOW: {
        LVITEMW& it = ((NMLVDISPINFOW*)h)->item;
        if ((it.mask & LVIF_TEXT) && it.iItem >= 0 && it.iItem < (int)g_rows.size() && it.cchTextMax > 0)
            lstrcpynW(it.pszText, RowText(g_rows[it.iItem], it.iSubItem).c_str(), it.cchTextMax);
        return 0;
    }
    case LVN_ODFINDITEMW: {     // type a name to jump to it
        NMLVFINDITEMW* f = (NMLVFINDITEMW*)h;
        if (!(f->lvfi.flags & (LVFI_STRING | LVFI_PARTIAL)) || !f->lvfi.psz) return -1;
        size_t len = wcslen(f->lvfi.psz);
        int n = (int)g_rows.size();
        for (int k = 0; k < n; ++k) {
            int i = (std::max(f->iStart, 0) + k) % n;
            if (!g_rows[i].own && _wcsnicmp(g_rows[i].n->name.c_str(), f->lvfi.psz, len) == 0) return i;
        }
        return -1;
    }
    case LVN_COLUMNCLICK: {
        int c = ((NMLISTVIEW*)h)->iSubItem;
        int key = c == C_PCT ? C_SIZE : c;      // same order, and the arrow stays on one column
        if (key == g_sortCol) g_sortDesc = !g_sortDesc;
        else { g_sortCol = key; g_sortDesc = key != C_NAME; }
        SetSortArrow(g_list, g_sortCol, g_sortDesc);
        Rebuild(true);
        return 0;
    }
    case NM_CLICK:
    case NM_DBLCLK: {
        NMITEMACTIVATE* a = (NMITEMACTIVATE*)h;
        LVHITTESTINFO ht = {};
        ht.pt = a->ptAction;
        int i = ListView_SubItemHitTest(g_list, &ht);
        if (i < 0 || i >= (int)g_rows.size()) return 0;
        RECT r;
        ListView_GetItemRect(g_list, i, &r, LVIR_BOUNDS);
        int x = a->ptAction.x - r.left - GlyphLeft(g_rows[i].depth);
        bool glyph = ht.iSubItem == 0 && x >= -S(3) && x < S(17);
        if (glyph || h->code == (UINT)NM_DBLCLK) SetExpanded(i, !g_rows[i].expanded);
        return 0;
    }
    case NM_SETFOCUS:
    case NM_KILLFOCUS:
        InvalidateRect(g_list, nullptr, FALSE);
        return 0;
    case NM_CUSTOMDRAW: {
        NMLVCUSTOMDRAW* cd = (NMLVCUSTOMDRAW*)h;
        if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
            DrawRow(cd->nmcd.hdc, (int)cd->nmcd.dwItemSpec);
            return CDRF_SKIPDEFAULT;
        }
        return CDRF_DODEFAULT;
    }
    }
    return 0;
}

// --- Main window ---------------------------------------------------------------

static void CreateControls(HWND w)
{
    static const wchar_t* const labels[5] = { L"Drives", L"Browse...", L"Scan", L"Export...", L"Options" };
    auto button = [&](int i) { g_btn[i] = MakeButton(w, labels[i], i ? ID_BROWSE + i - 1 : ID_DRIVES, i == 2 ? btPrimary : i == 0 || i == 4 ? btMenu : btNormal); };
    button(0);      // creation order is the Tab order
    g_path = g_recent.Make(w, ID_PATH, ID_SCAN);
    SetWindowTextW(g_path, g_set.folders.lastPath.c_str());
    SHAutoComplete(g_recent.Part(false), SHACF_FILESYS_DIRS | SHACF_USETAB);
    for (int i = 1; i < 5; ++i) button(i);
    g_scanBtn = g_btn[2];
    g_exportBtn = g_btn[3];
    g_list = MakeList(w, L"Folder sizes", LVS_SINGLESEL | LVS_SHAREIMAGELISTS, ID_LIST, kCols, C_COUNT);
    g_header = ListView_GetHeader(g_list);
    SetWindowSubclass(g_list, ListProc, 2, 0);
    SetSortArrow(g_list, g_sortCol, g_sortDesc);

    SHFILEINFOW fi = {};
    const UINT flags = SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_SMALLICON;
    if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &fi, sizeof(fi), flags)) g_icoFolder = fi.hIcon;
    if (SHGetFileInfoW(L"file", FILE_ATTRIBUTE_NORMAL, &fi, sizeof(fi), flags)) g_icoFile = fi.hIcon;
}

static LRESULT CALLBACK WndProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE:
        g_wnd = w;
        g_admin = IsElevated();
        CreateControls(w);
        AcceptDrops(w);
        g_page[pgFolders].lastFocus = g_path;
        UpdateButtons();
        UpdateStatus();
        RefreshDrive(WindowText(g_path));
        return 0;
    case WM_SHOWWINDOW:
        if (wp) RefreshDrive(wstring(g_drive.path));        // it may have filled up since
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        DrawDrive(dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_DRIVE: {
        std::unique_ptr<Drive> d((Drive*)lp);
        if (d->id != g_drive.id) return 0;
        g_drive = *d;
        InvalidateRect(w, &g_driveAt, FALSE);
        return 0;
    }
    case WM_SIZE:
        Layout();
        return 0;
    case WM_NOTIFY:
        if (((NMHDR*)lp)->hwndFrom == g_list) return ListNotify((NMHDR*)lp);
        break;
    case WM_CONTEXTMENU:
        if ((HWND)wp == g_list) { RowMenu(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0; }
        break;
    case WM_COMMAND:
        // Owner-drawn buttons report the second click of a double-click separately. Acting on it
        // would make a double-click on Scan start the scan and then stop it.
        if (lp && HIWORD(wp) == BN_DOUBLECLICKED) return 0;
        switch (LOWORD(wp)) {
        case ID_PATH:           // choosing from the open list scans at once, as Drives and Browse do
            switch (HIWORD(wp)) {
            case CBN_DROPDOWN:     g_picked = false; g_recent.Fill(); break;
            case CBN_SELENDOK:     g_picked = g_recent.Open(); break;
            case CBN_SELENDCANCEL: g_picked = false; break;
            case CBN_CLOSEUP:      if (g_picked) PostMessageW(w, WM_COMMAND, IDM_PICKED, 0); g_picked = false; break;     // the text isn't in the box yet
            }
            return 0;
        case IDM_PICKED: ScanFromPathBox(); return 0;       // does nothing while a scan runs
        case ID_DRIVES:  if (!g_scan.running) DrivesMenu(); return 0;
        case ID_BROWSE:  if (!g_scan.running) Browse(); return 0;
        case ID_SCAN:
            if (g_scan.running) { StopScan(); UpdateButtons(); UpdateStatus(); }
            else ScanFromPathBox();
            return 0;
        case ID_EXPORT:  Export(); return 0;
        case ID_OPTIONS: OptionsMenu(); return 0;
        }
        break;
    case WM_TIMER:
        if (wp == 1 && g_scan.running) {
            ULONGLONG t0 = GetTickCount64();
            Rebuild(true);
            UpdateStatus();
            // Refresh less often when a huge tree makes each refresh slow.
            UINT cost = (UINT)(GetTickCount64() - t0);
            SetTimer(w, 1, std::max(300u, std::min(cost * 10, 5000u)), nullptr);
        }
        return 0;
    case WM_LOOKED: OnLooked((Looked*)lp); return 0;
    case WM_SCANDONE:
        KillTimer(w, 1);
        g_scan.running = false;
        BackupPrivilege(false);
        g_scan.elapsed = GetTickCount64() - g_scan.started;
        g_scan.queue.clear();
        RefreshDrive(wstring(g_drive.path));
        UpdateButtons();
        Rebuild(true);
        UpdateStatus();
        return 0;
    case WM_DROPFILES: {
        wchar_t p[32768];
        if (DragQueryFileW((HDROP)wp, 0, p, 32768) && !g_scan.running) {
            SetWindowTextW(g_path, p);
            PostMessageW(w, WM_COMMAND, ID_SCAN, 0);
        }
        DragFinish((HDROP)wp);
        return 0;
    }
    }
    LRESULT r = 0;
    return PageMessage(pgFolders, w, m, wp, lp, r) ? r : DefWindowProcW(w, m, wp, lp);
}

static HWND Create(HWND parent) { return MakePageWindow(parent, L"PCToolkitFolders", WndProc); }
static void SettingsChanged() { g_recent.Trim(); g_recent.Fill(); Rebuild(false); }
static bool Key(MSG& m)
{
    if (m.message != WM_KEYDOWN) return false;
    if (m.hwnd == g_list && (m.wParam == VK_RETURN || m.wParam == VK_F5)) { SendMessageW(g_list, m.message, m.wParam, m.lParam); return true; }
    if (m.wParam == VK_F5) { ScanFromPathBox(); return true; }
    return false;
}
}

const Page kFolders = { L"Folder sizes", IDI_FOLDERS, Create, Look, SettingsChanged, Key, nullptr, nullptr, nullptr, nullptr, nullptr, wstring(), false };

void FoldersOpen(const wstring& path)
{
    ShowPage(pgFolders);
    if (g_scan.running) { PageStatus(pgFolders, L"Stop the scan that is running first."); return; }
    SetWindowTextW(g_path, path.c_str());
    ScanFromPathBox();
}

// Exit codes: 0 done, 1 folder can't be scanned, 2 file can't be written,
// 4 done, but some folders could not be read. (3 is for wrong arguments.)
int FoldersExport(const wstring& folder, const wstring& file)
{
    wstring path = folder;
    if (NormalizePath(path)) return 1;
    g_scan.root = new Node;
    g_scan.root->name = path;
    if (!StartScan(g_scan.root, true) || g_scan.root->err) return 1;
    if (ExportTree(file)) return 2;
    return g_scan.root->total.errors ? 4 : 0;
}
