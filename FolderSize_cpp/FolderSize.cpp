// FolderSize - shows a folder tree with the size of every folder and subfolder.
// Native Win32 / Visual C++, Windows 10 1607 or later. No external dependencies.
//
// Layout of this file:
//   1. Helpers and settings     4. Row model (flattened visible tree)
//   2. Folder tree              5. Export
//   3. Multithreaded scanner    6. User interface

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <algorithm>
#include <cwchar>
#include <string>
#include <vector>
#include "version.h"

#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comdlg32.lib")
#endif

using std::wstring;
typedef unsigned long long u64;

#define APP_NAME L"FolderSize"
#define WIDEN2(s) L##s
#define WIDEN(s) WIDEN2(s)

// ---------------------------------------------------------------------------
// 1. Helpers and settings
// ---------------------------------------------------------------------------

enum Units { U_AUTO, U_KB, U_MB, U_GB };
static const wchar_t* const kUnitNames[] = { L"Auto", L"KB", L"MB", L"GB" };

struct Settings {
    bool dark = false;
    int  width = 1100, height = 700;      // in 96-DPI units
    bool maximized = false;
    int  units = U_AUTO;
    bool showFiles = true;
    wstring lastPath = L"C:\\";
};
static Settings g_set;

static wchar_t g_thousand[8] = L",";
static wchar_t g_decimal[8] = L".";

static wstring FormatCount(u64 v)
{
    wstring digits = std::to_wstring(v), out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out += g_thousand;
        out += digits[i];
    }
    return out;
}

// One decimal place, with the user's own separators.
static wstring FormatDecimal(double v)
{
    u64 tenths = (u64)(v * 10.0 + 0.5);
    return FormatCount(tenths / 10) + g_decimal + std::to_wstring(tenths % 10);
}

static wstring FormatSize(u64 bytes, int units)
{
    static const wchar_t* const names[] = { L"KB", L"MB", L"GB", L"TB", L"PB" };
    if (units == U_AUTO) {
        if (bytes < 1024) return FormatCount(bytes) + L" bytes";
        double v = (double)bytes / 1024.0;
        int i = 0;
        // 1023.95 would round up to "1,024.0", so move to the next unit first.
        while (v >= 1023.95 && i < 4) { v /= 1024.0; ++i; }
        return FormatDecimal(v) + L" " + names[i];
    }
    double div = units == U_KB ? 1024.0 : units == U_MB ? 1048576.0 : 1073741824.0;
    return FormatDecimal((double)bytes / div) + L" " + kUnitNames[units];
}

static wstring FormatTime(u64 ft)
{
    if (!ft) return L"";
    FILETIME f = { (DWORD)ft, (DWORD)(ft >> 32) };
    SYSTEMTIME utc, st;
    if (!FileTimeToSystemTime(&f, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &st))
        return L"";
    wchar_t b[32];
    swprintf(b, 32, L"%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return b;
}

static std::string ToUtf8(const wstring& s)
{
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &o[0], n, nullptr, nullptr);
    return o;
}

static wstring FromUtf8(const std::string& s)
{
    if (s.empty()) return wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    wstring o(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &o[0], n);
    return o;
}

static wstring ErrorText(DWORD err)
{
    wchar_t* p = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, err, 0, (LPWSTR)&p, 0, nullptr);
    wstring s = n ? wstring(p, n) : L"Error " + std::to_wstring(err);
    if (p) LocalFree(p);
    while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n' || s.back() == L' ')) s.pop_back();
    return s;
}

static bool WriteAll(HANDLE h, const std::string& s)
{
    size_t off = 0;
    while (off < s.size()) {
        DWORD chunk = (DWORD)std::min<size_t>(s.size() - off, 1u << 20), wrote = 0;
        if (!WriteFile(h, s.data() + off, chunk, &wrote, nullptr) || !wrote) return false;
        off += wrote;
    }
    return true;
}

static wstring SettingsDir()
{
    wchar_t b[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", b, MAX_PATH);
    if (!n || n >= MAX_PATH) return wstring();
    return wstring(b) + L"\\" APP_NAME;
}

// Finds "key": in a flat JSON object; returns the offset of the value or npos.
static size_t JsonValue(const std::string& j, const char* key)
{
    size_t p = j.find("\"" + std::string(key) + "\"");
    if (p == std::string::npos) return p;
    p = j.find(':', p + strlen(key) + 2);
    return p == std::string::npos ? p : j.find_first_not_of(" \t\r\n", p + 1);
}
static bool JsonBool(const std::string& j, const char* key, bool def)
{
    size_t p = JsonValue(j, key);
    if (p == std::string::npos) return def;
    if (j.compare(p, 4, "true") == 0) return true;
    if (j.compare(p, 5, "false") == 0) return false;
    return def;
}
static int JsonInt(const std::string& j, const char* key, int def)
{
    size_t p = JsonValue(j, key);
    if (p == std::string::npos || !((j[p] >= '0' && j[p] <= '9') || j[p] == '-')) return def;
    return atoi(j.c_str() + p);
}
static wstring JsonString(const std::string& j, const char* key, const wstring& def)
{
    size_t p = JsonValue(j, key);
    if (p == std::string::npos || j[p] != '"') return def;
    std::string o;
    for (++p; p < j.size() && j[p] != '"'; ++p) {
        if (j[p] == '\\' && p + 1 < j.size()) ++p;
        o += j[p];
    }
    return FromUtf8(o);
}

static void SaveSettings()
{
    wstring dir = SettingsDir();
    if (dir.empty()) return;
    CreateDirectoryW(dir.c_str(), nullptr);
    std::string path;
    for (char c : ToUtf8(g_set.lastPath)) {
        if (c == '\\' || c == '"') path += '\\';
        path += c;
    }
    std::string j = "{\r\n";
    j += std::string("  \"theme\": \"") + (g_set.dark ? "Dark" : "Light") + "\",\r\n";
    j += "  \"windowWidth\": " + std::to_string(g_set.width) + ",\r\n";
    j += "  \"windowHeight\": " + std::to_string(g_set.height) + ",\r\n";
    j += std::string("  \"maximized\": ") + (g_set.maximized ? "true" : "false") + ",\r\n";
    j += "  \"units\": \"" + ToUtf8(kUnitNames[g_set.units]) + "\",\r\n";
    j += std::string("  \"showFilesRow\": ") + (g_set.showFiles ? "true" : "false") + ",\r\n";
    j += "  \"lastPath\": \"" + path + "\"\r\n}\r\n";
    HANDLE h = CreateFileW((dir + L"\\" APP_NAME L".json").c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteAll(h, j);
    CloseHandle(h);
}

static void LoadSettings()
{
    // First run follows the Windows app theme.
    DWORD light = 1, cb = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &cb);
    g_set.dark = light == 0;

    HANDLE h = CreateFileW((SettingsDir() + L"\\" APP_NAME L".json").c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)
            SaveSettings();
        return;
    }
    std::string j(65536, 0);
    DWORD n = 0;
    if (!ReadFile(h, &j[0], (DWORD)j.size(), &n, nullptr)) n = 0;
    CloseHandle(h);
    j.resize(n);

    g_set.dark = _wcsicmp(JsonString(j, "theme", g_set.dark ? L"Dark" : L"Light").c_str(), L"Dark") == 0;
    g_set.width = std::min(std::max(JsonInt(j, "windowWidth", g_set.width), 640), 10000);
    g_set.height = std::min(std::max(JsonInt(j, "windowHeight", g_set.height), 360), 10000);
    g_set.maximized = JsonBool(j, "maximized", false);
    g_set.showFiles = JsonBool(j, "showFilesRow", true);
    g_set.lastPath = JsonString(j, "lastPath", g_set.lastPath);
    wstring u = JsonString(j, "units", L"Auto");
    for (int i = 0; i < 4; ++i)
        if (_wcsicmp(u.c_str(), kUnitNames[i]) == 0) g_set.units = i;
}

// ---------------------------------------------------------------------------
// 2. Folder tree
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

// \\?\ form, so paths longer than MAX_PATH and odd names (trailing dots) work.
static wstring LongPath(const wstring& p)
{
    if (p.compare(0, 4, L"\\\\?\\") == 0) return p;
    if (p.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + p.substr(2);
    return L"\\\\?\\" + p;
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
// 3. Multithreaded scanner
// ---------------------------------------------------------------------------

#define WM_SCANDONE (WM_APP + 1)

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
        wstring path = LongPath(NodePath(n));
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
    DWORD attr = GetFileAttributesW(LongPath(p).c_str());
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

// Lets an elevated process read folders that even administrators are denied.
static void EnableBackupPrivilege()
{
    HANDLE t;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &t)) return;
    TOKEN_PRIVILEGES tp = {};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(nullptr, L"SeBackupPrivilege", &tp.Privileges[0].Luid))
        AdjustTokenPrivileges(t, FALSE, &tp, 0, nullptr, nullptr);
    CloseHandle(t);
}

// ---------------------------------------------------------------------------
// 4. Row model: the expanded part of the tree, flattened for the list view
// ---------------------------------------------------------------------------

enum Col { C_NAME, C_SIZE, C_PCT, C_ALLOC, C_FILES, C_FOLDERS, C_NEWEST, C_COUNT };
static const struct { const wchar_t* title; int width; bool right; } kCols[C_COUNT] = {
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
    bool ownPending = g_set.showFiles && n->own.files > 0;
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
    case C_SIZE:    return FormatSize(r.t.size, g_set.units);
    case C_PCT:     return FormatDecimal(r.pct) + L" %";
    case C_ALLOC:   return FormatSize(r.t.alloc, g_set.units);
    case C_FILES:   return FormatCount(r.t.files);
    case C_FOLDERS: return r.own ? L"" : FormatCount(r.t.folders);
    case C_NEWEST:  return FormatTime(r.t.newest);
    }
    return L"";
}

// ---------------------------------------------------------------------------
// 5. Export (every folder in the tree, whether or not it is expanded)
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
    bool text = file.size() > 4 && _wcsicmp(file.c_str() + file.size() - 4, L".txt") == 0;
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
            wstring size = !SizeKnown(n) ? L"-" : FormatSize(t.size, g_set.units);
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
            out += CsvField(it.path) + num + ToUtf8(FormatTime(t.newest)) + "," + CsvField(status) + "\r\n";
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
// 6. User interface
// ---------------------------------------------------------------------------

enum {
    ID_DRIVES = 100, ID_PATH, ID_BROWSE, ID_SCAN, ID_EXPORT, ID_OPTIONS, ID_LIST, ID_ABOUT,
    IDM_LIGHT = 200, IDM_DARK, IDM_UNITS, IDM_SHOWFILES = IDM_UNITS + 4, IDM_COLLAPSE, IDM_ADMIN,
    IDM_TOGGLE, IDM_EXPANDALL, IDM_OPEN, IDM_CMD, IDM_POWERSHELL, IDM_COPY, IDM_RESCAN,
    IDM_DRIVE0 = 300,       // up to 26 drives
};

struct Palette { COLORREF bg, text, dim, list, header, line, button, press, sel, selIdle, bar, warn, accent; };
static const Palette kLight = { RGB(243,243,243), RGB(28,28,28), RGB(110,110,110), RGB(255,255,255), RGB(248,248,248),
    RGB(214,214,214), RGB(253,253,253), RGB(226,226,226), RGB(204,228,247), RGB(228,228,228), RGB(120,178,226), RGB(168,72,0), RGB(0,103,192) };
static const Palette kDark = { RGB(32,32,32), RGB(232,232,232), RGB(160,160,160), RGB(25,25,25), RGB(40,40,40),
    RGB(66,66,66), RGB(50,50,50), RGB(70,70,70), RGB(38,79,120), RGB(56,56,56), RGB(45,105,160), RGB(255,176,92), RGB(96,180,250) };
static const Palette* g_pal = &kLight;

static HINSTANCE g_inst;
static HWND g_wnd, g_path, g_list, g_header, g_about, g_btn[5];
static const int kBtnIds[5] = { ID_DRIVES, ID_BROWSE, ID_SCAN, ID_EXPORT, ID_OPTIONS };
static HFONT g_font;
static HBRUSH g_brBg, g_brList;
static HIMAGELIST g_rowHeight;
static HICON g_icoFolder, g_icoFile;
static int g_dpi = 96;
static wstring g_status;
static bool g_admin;

static int S(int v) { return MulDiv(v, g_dpi, 96); }

static void Fill(HDC dc, const RECT& r, COLORREF c)
{
    SetBkColor(dc, c);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, nullptr, 0, nullptr);
}

static void Frame(HDC dc, RECT r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    FrameRect(dc, &r, b);
    DeleteObject(b);
}

static bool IsElevated()
{
    HANDLE t;
    TOKEN_ELEVATION e = {};
    DWORD n = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    GetTokenInformation(t, TokenElevation, &e, sizeof(e), &n);
    CloseHandle(t);
    return e.TokenIsElevated != 0;
}

static wstring WindowText(HWND w)
{
    int n = GetWindowTextLengthW(w);
    wstring s(n + 1, 0);
    s.resize(GetWindowTextW(w, &s[0], n + 1));
    return s;
}

static int SelectedIndex() { return ListView_GetNextItem(g_list, -1, LVNI_SELECTED); }

static void SelectRow(int i, bool scroll)
{
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (i < 0) return;
    ListView_SetItemState(g_list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    if (scroll) ListView_EnsureVisible(g_list, i, FALSE);
}

// An elevated program normally doesn't see the user's mapped drives, so restarting on one would fail.
static bool CanRestartAsAdmin()
{
    return !g_admin && !IsMappedDrive(g_scan.root ? g_scan.root->name : WindowText(g_path));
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
            FormatCount(t.folders) + L" folders" + sep + FormatDecimal(ms / 1000.0) + L" s";
        if (t.errors)
            s += sep + FormatCount(t.errors) + (t.errors == 1 ? L" folder" : L" folders") + L" could not be read" +
                (g_scan.running || !CanRestartAsAdmin() ? L"" : L" (try Options > Restart as administrator)");
        if (g_scan.running) s = (g_scan.stop ? L"Stopping...    " : L"Scanning...    ") + s + sep + where;
        else if (t.unscanned)
            s = L"Stopped, sizes are partial (" + FormatCount(t.unscanned) +
                (t.unscanned == 1 ? L" folder" : L" folders") + L" not scanned)    " + s;
    }
    if (s == g_status) return;
    g_status = s;
    RECT rc;
    GetClientRect(g_wnd, &rc);
    rc.top = rc.bottom - S(28);
    InvalidateRect(g_wnd, &rc, FALSE);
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

static void UpdateButtons()
{
    SetWindowTextW(GetDlgItem(g_wnd, ID_SCAN), g_scan.running ? L"Stop" : L"Scan");
    EnableWindow(GetDlgItem(g_wnd, ID_SCAN), !(g_scan.running && g_scan.stop));
    EnableWindow(GetDlgItem(g_wnd, ID_EXPORT), g_scan.root && !g_scan.running);
    for (HWND b : g_btn) InvalidateRect(b, nullptr, FALSE);
}

static void BeginScan(Node* n)
{
    g_scan.notify = g_wnd;
    if (!StartScan(n, false)) MessageBoxW(g_wnd, L"Windows could not start the scan threads.", APP_NAME, MB_ICONERROR);
    SetTimer(g_wnd, 1, 300, nullptr);
    UpdateButtons();
    Rebuild(true);
    UpdateStatus();
}

static void ScanFromPathBox()
{
    if (g_scan.running) return;
    wstring p = WindowText(g_path);
    DWORD err = NormalizePath(p);
    if (err) {
        MessageBoxW(g_wnd, (L"Can't scan \"" + p + L"\".\n\n" +
            (err == ERROR_DIRECTORY ? wstring(L"That is a file, not a folder.") : ErrorText(err))).c_str(),
            APP_NAME, MB_ICONWARNING);
        SetFocus(g_path);
        return;
    }
    SetWindowTextW(g_path, p.c_str());
    g_set.lastPath = p;
    SetWindowTextW(g_wnd, (p + L" - " APP_NAME + (g_admin ? L" (Administrator)" : L"")).c_str());

    g_rows.clear();
    ListView_SetItemCountEx(g_list, 0, 0);
    if (g_scan.root) { FreeKids(g_scan.root); delete g_scan.root; }
    g_scan.root = new Node;
    g_scan.root->name = p;
    g_scan.root->expanded = true;
    BeginScan(g_scan.root);
    SelectRow(0, true);
    SetFocus(g_list);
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

static void CopyText(const wstring& s)
{
    if (!OpenClipboard(g_wnd)) return;
    EmptyClipboard();
    HGLOBAL m = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
    if (m) {
        memcpy(GlobalLock(m), s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(m);
        if (!SetClipboardData(CF_UNICODETEXT, m)) GlobalFree(m);
    }
    CloseClipboard();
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
        MessageBoxW(g_wnd, (L"Windows couldn't start " + exe + L" in " + folder).c_str(), APP_NAME, MB_ICONWARNING);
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
        if ((INT_PTR)ShellExecuteW(g_wnd, L"explore", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL) <= 32)
            MessageBoxW(g_wnd, (L"Windows couldn't open " + path).c_str(), APP_NAME, MB_ICONWARNING);
        break;
    case IDM_CMD:        OpenPrompt(L"cmd.exe", path); break;
    case IDM_POWERSHELL: OpenPrompt(L"WindowsPowerShell\\v1.0\\powershell.exe", path); break;
    }
}

static void Browse()
{
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return;
    DWORD opt = 0;
    d->GetOptions(&opt);
    d->SetOptions(opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    d->SetTitle(L"Choose a folder to scan");
    IShellItem* item = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(WindowText(g_path).c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        d->SetFolder(item);
        item->Release();
    }
    if (SUCCEEDED(d->Show(g_wnd)) && SUCCEEDED(d->GetResult(&item))) {
        wchar_t* p = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
            SetWindowTextW(g_path, p);
            CoTaskMemFree(p);
            ScanFromPathBox();
        }
        item->Release();
    }
    d->Release();
}

static void Export()
{
    if (!g_scan.root || g_scan.running) return;
    wchar_t file[MAX_PATH] = L"FolderSizes.csv";
    OPENFILENAMEW o = { sizeof(o) };
    o.hwndOwner = g_wnd;
    o.lpstrFilter = L"CSV for Excel (*.csv)\0*.csv\0Text tree (*.txt)\0*.txt\0";
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.lpstrDefExt = L"csv";
    o.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&o)) return;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    DWORD err = ExportTree(file);
    SetCursor(old);
    if (err) MessageBoxW(g_wnd, (L"The export failed.\n\n" + ErrorText(err)).c_str(), APP_NAME, MB_ICONERROR);
}

static void RestartAsAdmin()
{
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wstring arg;
    if (g_scan.root) {
        arg = L"\"" + g_scan.root->name + L"\"";     // see CommandLineArgs about "C:\"
    }
    if ((INT_PTR)ShellExecuteW(g_wnd, L"runas", exe, arg.c_str(), nullptr, SW_SHOWNORMAL) > 32)
        DestroyWindow(g_wnd);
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

static void About()
{
    TASKDIALOGCONFIG t = { sizeof(t) };
    t.hwndParent = g_wnd;
    t.hInstance = g_inst;
    t.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    t.dwCommonButtons = TDCBF_OK_BUTTON;
    t.pszWindowTitle = L"About " APP_NAME;
    t.pszMainIcon = MAKEINTRESOURCEW(1);
    t.pszMainInstruction = APP_NAME;
    // __DATE__ and __TIME__ are set by the compiler, so the date is always that of this build.
    t.pszContent = L"Version: " WIDEN(APP_VERSION) L"\nBuilt: " WIDEN(__DATE__) L" " WIDEN(__TIME__)
        L"\nAuthor: " WIDEN(APP_AUTHOR);
    TaskDialogIndirect(&t, nullptr, nullptr, nullptr);
}

static void ApplyTheme();

static void OptionsMenu()
{
    HMENU m = CreatePopupMenu(), theme = CreatePopupMenu(), units = CreatePopupMenu();
    AppendMenuW(theme, MF_STRING, IDM_LIGHT, L"&Light");
    AppendMenuW(theme, MF_STRING, IDM_DARK, L"&Dark");
    CheckMenuRadioItem(theme, IDM_LIGHT, IDM_DARK, g_set.dark ? IDM_DARK : IDM_LIGHT, MF_BYCOMMAND);
    for (int i = 0; i < 4; ++i) AppendMenuW(units, MF_STRING, IDM_UNITS + i, kUnitNames[i]);
    CheckMenuRadioItem(units, IDM_UNITS, IDM_UNITS + 3, IDM_UNITS + g_set.units, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)theme, L"&Theme");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)units, L"&Units");
    AppendMenuW(m, MF_STRING | (g_set.showFiles ? MF_CHECKED : 0), IDM_SHOWFILES, L"Show \"[&Files in this folder]\" rows");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_scan.root ? 0 : MF_GRAYED), IDM_COLLAPSE, L"&Collapse all");
    if (!g_admin) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        bool can = CanRestartAsAdmin();
        AppendMenuW(m, MF_STRING | (can ? 0 : MF_GRAYED), IDM_ADMIN,
            can ? L"Restart as &administrator" : L"Restart as &administrator (not for mapped drives)");
    }
    UINT cmd = PopupUnder(ID_OPTIONS, m);
    DestroyMenu(m);
    if (cmd == IDM_LIGHT || cmd == IDM_DARK) { g_set.dark = cmd == IDM_DARK; ApplyTheme(); }
    else if (cmd >= IDM_UNITS && cmd < IDM_UNITS + 4) { g_set.units = cmd - IDM_UNITS; InvalidateRect(g_list, nullptr, FALSE); }
    else if (cmd == IDM_SHOWFILES) { g_set.showFiles = !g_set.showFiles; Rebuild(false); }
    else if (cmd == IDM_COLLAPSE) CollapseAll();
    else if (cmd == IDM_ADMIN) { RestartAsAdmin(); return; }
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
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_scan.running || r.link ? MF_GRAYED : 0), IDM_RESCAN, L"&Rescan this folder\tF5");
    UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, x, y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (cmd) RowCommand((int)cmd);
}

// --- Painting --------------------------------------------------------------

static void DrawTextIn(HDC dc, const wstring& s, RECT r, COLORREF c, UINT flags)
{
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | flags);
}

// A chevron: direction 0 = right, 1 = down, 2 = up.
static void DrawChevron(HDC dc, int cx, int cy, int dir, COLORREF c)
{
    int a = S(4), b = S(2);
    POINT p[3];
    if (dir == 0) { p[0] = { cx - b, cy - a }; p[1] = { cx + b, cy }; p[2] = { cx - b, cy + a }; }
    else {
        int s = dir == 1 ? 1 : -1;
        p[0] = { cx - a, cy - b * s }; p[1] = { cx, cy + b * s }; p[2] = { cx + a, cy - b * s };
    }
    HPEN pen = CreatePen(PS_SOLID, std::max(1, S(3) / 2), c);
    HGDIOBJ old = SelectObject(dc, pen);
    Polyline(dc, p, 3);
    SelectObject(dc, old);
    DeleteObject(pen);
}

static int GlyphLeft(int depth) { return S(6) + depth * S(18); }

static void DrawRow(HDC dc, int i)
{
    if (i < 0 || i >= (int)g_rows.size()) return;
    const Row& r = g_rows[i];
    const Palette& p = *g_pal;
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

static LRESULT DrawHeader(NMCUSTOMDRAW* cd)
{
    const Palette& p = *g_pal;
    if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
    if (cd->dwDrawStage == CDDS_POSTPAINT) {        // the strip right of the last column
        RECT all, last;
        GetClientRect(g_header, &all);
        Header_GetItemRect(g_header, C_COUNT - 1, &last);
        all.left = last.right;
        if (all.right > all.left) {
            Fill(cd->hdc, all, p.header);
            all.top = all.bottom - 1;
            Fill(cd->hdc, all, p.line);
        }
        return CDRF_DODEFAULT;
    }
    if (cd->dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    int c = (int)cd->dwItemSpec;
    RECT r = cd->rc;
    Fill(cd->hdc, r, (cd->uItemState & CDIS_SELECTED) ? p.press : p.header);
    RECT line = { r.left, r.bottom - 1, r.right, r.bottom };
    Fill(cd->hdc, line, p.line);
    line = { r.right - 1, r.top + S(4), r.right, r.bottom - S(4) };
    Fill(cd->hdc, line, p.line);
    RECT t = { r.left + S(8), r.top, r.right - S(8), r.bottom };
    if (c == g_sortCol) {
        DrawChevron(cd->hdc, kCols[c].right ? t.left + S(4) : t.right - S(4), (r.top + r.bottom) / 2,
            g_sortDesc ? 1 : 2, p.accent);
        if (kCols[c].right) t.left += S(12); else t.right -= S(12);
    }
    HGDIOBJ old = SelectObject(cd->hdc, g_font);
    DrawTextIn(cd->hdc, kCols[c].title, t, p.text, kCols[c].right ? DT_RIGHT : DT_LEFT);
    SelectObject(cd->hdc, old);
    return CDRF_SKIPDEFAULT;
}

static void DrawButton(const DRAWITEMSTRUCT* d)
{
    const Palette& p = *g_pal;
    RECT r = d->rcItem;
    bool off = (d->itemState & ODS_DISABLED) != 0;
    Fill(d->hDC, r, (d->itemState & ODS_SELECTED) ? p.press : p.button);
    Frame(d->hDC, r, (d->itemState & ODS_FOCUS) ? p.accent : p.line);
    if (d->itemState & ODS_FOCUS) { InflateRect(&r, -1, -1); Frame(d->hDC, r, p.accent); }
    HGDIOBJ old = SelectObject(d->hDC, g_font);
    bool menu = d->CtlID == ID_DRIVES || d->CtlID == ID_OPTIONS;
    RECT t = d->rcItem;
    if (menu) {
        t.right -= S(14);
        DrawChevron(d->hDC, t.right - S(2), (t.top + t.bottom) / 2, 1, p.dim);
    }
    DrawTextIn(d->hDC, WindowText(d->hwndItem), t, off ? p.dim : p.text, DT_CENTER);
    SelectObject(d->hDC, old);
}

static void DrawLink(const DRAWITEMSTRUCT* d)
{
    Fill(d->hDC, d->rcItem, g_pal->bg);
    LOGFONTW lf;
    GetObjectW(g_font, sizeof(lf), &lf);
    lf.lfUnderline = TRUE;
    HFONT font = CreateFontIndirectW(&lf);
    HGDIOBJ old = SelectObject(d->hDC, font);
    DrawTextIn(d->hDC, WindowText(d->hwndItem), d->rcItem, g_pal->accent, DT_CENTER);
    SelectObject(d->hDC, old);
    DeleteObject(font);
    if (d->itemState & ODS_FOCUS) Frame(d->hDC, d->rcItem, g_pal->accent);
}

static RECT PathFrame()     // border drawn around the borderless edit box
{
    RECT r;
    GetWindowRect(g_path, &r);
    MapWindowPoints(nullptr, g_wnd, (POINT*)&r, 2);
    RECT b;
    GetWindowRect(g_btn[0], &b);
    MapWindowPoints(nullptr, g_wnd, (POINT*)&b, 2);
    RECT f = { r.left - S(7), b.top, r.right + S(7), b.bottom };
    return f;
}

static void PaintMain(HDC dc)
{
    const Palette& p = *g_pal;
    RECT rc;
    GetClientRect(g_wnd, &rc);
    Fill(dc, rc, p.bg);
    RECT f = PathFrame();
    Fill(dc, f, p.list);
    Frame(dc, f, GetFocus() == g_path ? p.accent : p.line);
    RECT st = { S(12), rc.bottom - S(28), rc.right - S(70), rc.bottom };
    HGDIOBJ old = SelectObject(dc, g_font);
    DrawTextIn(dc, g_status, st, p.text, DT_LEFT);
    SelectObject(dc, old);
}

// --- Theme and layout --------------------------------------------------------

static void ApplyTheme()
{
    g_pal = g_set.dark ? &kDark : &kLight;
    if (g_brBg) DeleteObject(g_brBg);
    if (g_brList) DeleteObject(g_brList);
    g_brBg = CreateSolidBrush(g_pal->bg);
    g_brList = CreateSolidBrush(g_pal->list);

    BOOL dark = g_set.dark;
    if (FAILED(DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark))))
        DwmSetWindowAttribute(g_wnd, 19 /* same, before Windows 10 2004 */, &dark, sizeof(dark));

    // Dark popup menus use an undocumented uxtheme export (SetPreferredAppMode, Windows 10 1903+).
    // If it is missing the menus just stay light.
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW*);
    OSVERSIONINFOW v = { sizeof(v) };
    RtlGetVersionFn getVersion = (RtlGetVersionFn)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (getVersion && getVersion(&v) == 0 && v.dwBuildNumber >= 18362) {
        HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
        typedef int(WINAPI * SetModeFn)(int);
        typedef void(WINAPI * FlushFn)();
        SetModeFn setMode = ux ? (SetModeFn)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(135)) : nullptr;
        FlushFn flush = ux ? (FlushFn)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(136)) : nullptr;
        if (setMode) setMode(dark ? 2 : 3);         // ForceDark : ForceLight
        if (flush) flush();
    }
    SetWindowTheme(g_list, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    ListView_SetBkColor(g_list, g_pal->list);
    ListView_SetTextBkColor(g_list, g_pal->list);
    ListView_SetTextColor(g_list, g_pal->text);
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

static void ApplyDpi()
{
    if (g_font) DeleteObject(g_font);
    g_font = CreateFontW(-MulDiv(9, g_dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    for (HWND b : g_btn) SendMessageW(b, WM_SETFONT, (WPARAM)g_font, FALSE);
    SendMessageW(g_path, WM_SETFONT, (WPARAM)g_font, FALSE);
    SendMessageW(g_list, WM_SETFONT, (WPARAM)g_font, FALSE);
    // The height of the small image list sets the row height.
    HIMAGELIST old = g_rowHeight;
    g_rowHeight = ImageList_Create(1, S(24), ILC_COLOR32, 1, 1);
    ListView_SetImageList(g_list, g_rowHeight, LVSIL_SMALL);
    if (old) ImageList_Destroy(old);
    for (int c = 0; c < C_COUNT; ++c) ListView_SetColumnWidth(g_list, c, S(kCols[c].width));
}

static void Layout()
{
    RECT rc;
    GetClientRect(g_wnd, &rc);
    int m = S(10), gap = S(6), h = S(30), y = m, status = S(28);
    static const int widths[5] = { 78, 80, 70, 76, 88 };
    int right = rc.right - m;
    HDWP d = BeginDeferWindowPos(8);
    for (int i = 4; i >= 1; --i) {
        right -= S(widths[i]);
        d = DeferWindowPos(d, g_btn[i], nullptr, right, y, S(widths[i]), h, SWP_NOZORDER);
        right -= gap;
    }
    d = DeferWindowPos(d, g_btn[0], nullptr, m, y, S(widths[0]), h, SWP_NOZORDER);
    int left = m + S(widths[0]) + gap, eh = S(16);
    d = DeferWindowPos(d, g_path, nullptr, left + S(7), y + (h - eh) / 2, std::max(10, right - left - S(14)), eh, SWP_NOZORDER);
    int top = y + h + m;
    d = DeferWindowPos(d, g_list, nullptr, 0, top, rc.right, std::max(0, (int)rc.bottom - status - top), SWP_NOZORDER);
    d = DeferWindowPos(d, g_about, nullptr, rc.right - S(62), rc.bottom - S(24), S(52), S(20), SWP_NOZORDER);
    EndDeferWindowPos(d);

    // The folder column takes whatever width the others leave.
    int others = 0;
    for (int c = 1; c < C_COUNT; ++c) others += ListView_GetColumnWidth(g_list, c);
    int avail = rc.right - others - GetSystemMetricsForDpi(SM_CXVSCROLL, g_dpi);
    ListView_SetColumnWidth(g_list, 0, std::max(avail, S(240)));
    InvalidateRect(g_wnd, nullptr, FALSE);
}

// --- List view ---------------------------------------------------------------

static LRESULT CALLBACK ListProc(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR)
{
    switch (m) {
    case WM_NOTIFY:
        if (((NMHDR*)lp)->hwndFrom == g_header && ((NMHDR*)lp)->code == (UINT)NM_CUSTOMDRAW)
            return DrawHeader((NMCUSTOMDRAW*)lp);
        break;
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
        InvalidateRect(g_header, nullptr, FALSE);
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

static void CreateControls()
{
    static const wchar_t* const labels[5] = { L"Drives", L"Browse...", L"Scan", L"Export...", L"Options" };
    auto button = [](int i) {
        g_btn[i] = CreateWindowExW(0, L"BUTTON", labels[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)kBtnIds[i], g_inst, nullptr);
    };
    button(0);      // creation order is the Tab order
    g_path = CreateWindowExW(0, L"EDIT", g_set.lastPath.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)ID_PATH, g_inst, nullptr);
    SendMessageW(g_path, EM_SETLIMITTEXT, 32000, 0);
    SHAutoComplete(g_path, SHACF_FILESYS_DIRS | SHACF_USETAB);
    for (int i = 1; i < 5; ++i) button(i);
    g_list = CreateWindowExW(0, WC_LISTVIEWW, L"Folder sizes", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT |
        LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS, 0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)ID_LIST, g_inst, nullptr);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    for (int c = 0; c < C_COUNT; ++c) {
        LVCOLUMNW col = {};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        col.fmt = kCols[c].right ? LVCFMT_RIGHT : LVCFMT_LEFT;
        col.cx = S(kCols[c].width);
        col.pszText = (LPWSTR)kCols[c].title;
        ListView_InsertColumn(g_list, c, &col);
    }
    g_about = CreateWindowExW(0, L"BUTTON", L"About", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 0, 0, g_wnd, (HMENU)(INT_PTR)ID_ABOUT, g_inst, nullptr);
    g_header = ListView_GetHeader(g_list);
    SetWindowSubclass(g_list, ListProc, 1, 0);

    SHFILEINFOW fi = {};
    const UINT flags = SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_SMALLICON;
    if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &fi, sizeof(fi), flags)) g_icoFolder = fi.hIcon;
    if (SHGetFileInfoW(L"file", FILE_ATTRIBUTE_NORMAL, &fi, sizeof(fi), flags)) g_icoFile = fi.hIcon;
}

static void RememberWindow()
{
    WINDOWPLACEMENT wp = { sizeof(wp) };
    GetWindowPlacement(g_wnd, &wp);
    g_set.maximized = wp.showCmd == SW_SHOWMAXIMIZED;
    g_set.width = MulDiv(wp.rcNormalPosition.right - wp.rcNormalPosition.left, 96, g_dpi);
    g_set.height = MulDiv(wp.rcNormalPosition.bottom - wp.rcNormalPosition.top, 96, g_dpi);
    SaveSettings();
}

static LRESULT CALLBACK MainProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE:
        g_wnd = w;
        g_dpi = (int)GetDpiForWindow(w);
        CreateControls();
        ApplyDpi();
        ApplyTheme();
        DragAcceptFiles(w, TRUE);
        UpdateButtons();
        UpdateStatus();
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) Layout();
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO*)lp)->ptMinTrackSize.x = S(640);
        ((MINMAXINFO*)lp)->ptMinTrackSize.y = S(360);
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        ApplyDpi();
        RECT* r = (RECT*)lp;
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Layout();
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps), mem;
        RECT rc;
        GetClientRect(w, &rc);
        HPAINTBUFFER pb = BeginBufferedPaint(dc, &rc, BPBF_COMPATIBLEBITMAP, nullptr, &mem);
        PaintMain(pb ? mem : dc);
        if (pb) EndBufferedPaint(pb, TRUE);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_SETCURSOR:
        if ((HWND)wp == g_about) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, g_pal->text);
        SetBkColor((HDC)wp, g_pal->list);
        return (LRESULT)g_brList;
    case WM_CTLCOLORBTN:
        return (LRESULT)g_brBg;
    case WM_DRAWITEM:
        if (wp == ID_ABOUT) DrawLink((DRAWITEMSTRUCT*)lp);
        else DrawButton((DRAWITEMSTRUCT*)lp);
        return TRUE;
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
        case ID_PATH:
            if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS) {
                RECT f = PathFrame();
                InvalidateRect(w, &f, FALSE);
            }
            return 0;
        case ID_DRIVES:  if (!g_scan.running) DrivesMenu(); return 0;
        case ID_BROWSE:  if (!g_scan.running) Browse(); return 0;
        case ID_SCAN:
            if (g_scan.running) { StopScan(); UpdateButtons(); UpdateStatus(); }
            else ScanFromPathBox();
            return 0;
        case ID_EXPORT:  Export(); return 0;
        case ID_ABOUT:   About(); return 0;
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
    case WM_SCANDONE:
        KillTimer(w, 1);
        g_scan.running = false;
        g_scan.elapsed = GetTickCount64() - g_scan.started;
        g_scan.queue.clear();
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
    case WM_DESTROY:
        RememberWindow();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

// Splits the command line, without the program name. Quotes only group words and backslashes are
// always literal. The usual C rules read "D:\\Data\\" as an escaped quote and swallow the arguments
// after it; a path can never contain a quote, so there is nothing to escape here.
static std::vector<wstring> CommandLineArgs()
{
    std::vector<wstring> args;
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

// FolderSize.exe <folder> /export <file.csv|file.txt>
// Exit codes: 0 done, 1 folder can't be scanned, 2 file can't be written, 3 wrong arguments,
// 4 done, but some folders could not be read.
static int RunExport(wstring path, const wstring& file)
{
    if (NormalizePath(path)) return 1;
    g_scan.root = new Node;
    g_scan.root->name = path;
    if (!StartScan(g_scan.root, true) || g_scan.root->err) return 1;
    if (ExportTree(file)) return 2;
    return g_scan.root->total.errors ? 4 : 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show)
{
    g_inst = inst;
    SetErrorMode(SEM_FAILCRITICALERRORS);       // no "insert a disk" prompts
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STHOUSAND, g_thousand, 8);
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, g_decimal, 8);
    g_admin = IsElevated();
    EnableBackupPrivilege();

    wstring argPath, exportFile;
    bool exporting = false, badArgs = false;
    std::vector<wstring> args = CommandLineArgs();
    for (size_t i = 0; i < args.size(); ++i) {
        if (_wcsicmp(args[i].c_str(), L"/export") == 0) {
            exporting = true;
            if (i + 1 < args.size()) exportFile = args[++i];
        } else if (argPath.empty()) argPath = args[i];
        else badArgs = true;        // most likely a path with spaces and no quotes
    }
    // Never open a window in export mode: a script would wait for it forever.
    if (exporting) {
        if (badArgs || argPath.empty() || exportFile.empty()) ExitProcess(3);
        ExitProcess((UINT)RunExport(argPath, exportFile));
    }

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    INITCOMMONCONTROLSEX ic = { sizeof(ic), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);
    BufferedPaintInit();
    LoadSettings();

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"FolderSizeMain";
    RegisterClassExW(&wc);

    int dpi = (int)GetDpiForSystem();
    g_dpi = dpi;
    HWND w = CreateWindowExW(0, wc.lpszClassName, g_admin ? APP_NAME L" (Administrator)" : APP_NAME,
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
        MulDiv(g_set.width, dpi, 96), MulDiv(g_set.height, dpi, 96), nullptr, nullptr, inst, nullptr);
    if (!w) return 1;
    ShowWindow(w, g_set.maximized ? SW_SHOWMAXIMIZED : show);
    if (argPath.empty()) {
        SetFocus(g_path);
        SendMessageW(g_path, EM_SETSEL, 0, -1);
    } else {
        SetWindowTextW(g_path, argPath.c_str());
        PostMessageW(w, WM_COMMAND, ID_SCAN, 0);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
            HWND f = msg.hwnd;
            if (f == g_path) { ScanFromPathBox(); continue; }
            if (f == g_list) { SendMessageW(f, WM_KEYDOWN, msg.wParam, msg.lParam); continue; }
            bool isButton = f == g_about;
            for (HWND b : g_btn) isButton = isButton || b == f;
            if (isButton) { SendMessageW(f, BM_CLICK, 0, 0); continue; }
        }
        if (IsDialogMessageW(w, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    // Ends any scan threads still waiting on a slow network folder.
    ExitProcess(0);
}
