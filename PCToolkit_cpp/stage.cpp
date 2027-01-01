// stage.cpp - The Stage & verify page: copies installers to PCs, proves the copies are good, and cleans up afterward.
//
// For each PC: checks it's the right one and has room, copies to C:\TEMP through the
// admin share, compares SHA-256 hashes, and can unzip on the PC itself.
//
//   - Files are written under a temporary name and renamed when complete. An
//     interrupted copy carries on where it stopped.
//   - Hashing big files and unzipping run on the PC through WMI, using Windows' own
//     certutil, tar and (only for Deflate64 ZIPs) PowerShell. No program is installed.
//   - Clean-up only removes what this program put there, listed in Staged.log.

#include "common.h"


namespace {

wstring StagedFile() { return DataFolder() + L"\\Staged.log"; }

// ---------------------------------------------------------------------------
// The record of what this program put on which PC. Lines are only ever added:
//   + <tab> time <tab> PC <tab> path      put there
//   - <tab> time <tab> PC <tab> path      removed, or no longer ours
// ---------------------------------------------------------------------------

struct Staged { wstring pc, path, when; };
std::mutex g_stagedLock;

vector<Staged> ReadStaged() {
    wstring t;
    vector<Staged> v;
    if (!ReadText(StagedFile(), t)) return v;
    size_t at = 0;
    while (at < t.size()) {
        size_t e = std::min(t.find(L'\n', at), t.size());
        wstring l = t.substr(at, e - at);
        at = e + 1;
        while (!l.empty() && l.back() == L'\r') l.pop_back();
        const size_t a = l.find(L'\t'), b = a == wstring::npos ? a : l.find(L'\t', a + 1), c = b == wstring::npos ? b : l.find(L'\t', b + 1);
        if (c == wstring::npos || a != 1) continue;
        const Staged s = { l.substr(b + 1, c - b - 1), l.substr(c + 1), l.substr(a + 1, b - a - 1) };
        v.erase(std::remove_if(v.begin(), v.end(), [&](const Staged& x) { return x.pc == s.pc && Lower(x.path) == Lower(s.path); }), v.end());
        if (l[0] == L'+') v.push_back(s);
    }
    return v;
}
wstring PcKey(const wstring& pc) { return Upper(ShortName(pc)); }
bool IsOurs(const wstring& pc, const wstring& path) {
    std::lock_guard<std::mutex> g(g_stagedLock);
    for (const Staged& s : ReadStaged()) if (s.pc == PcKey(pc) && Lower(s.path) == Lower(path)) return true;
    return false;
}
bool Mark(const wstring& pc, const wstring& path, bool ours) {
    std::lock_guard<std::mutex> g(g_stagedLock);
    SYSTEMTIME t;
    GetLocalTime(&t);
    return WriteText(StagedFile(), wstring(ours ? L"+" : L"-") + L"\t" + TimeText(t) + L"\t" + PcKey(pc) + L"\t" + path + L"\r\n", OPEN_ALWAYS);
}

// ---------------------------------------------------------------------------
// SHA-256
// ---------------------------------------------------------------------------

// certutil prints the hash on a line of its own. Older versions put spaces between the bytes.
wstring HashFromCertutil(const wstring& out) {
    wstring line;
    for (wchar_t c : out + L"\n") {
        if (c == L'\n') { if (line.size() == 64 && line.find_first_not_of(L"0123456789abcdef") == wstring::npos) return line; line.clear(); }
        else if (!iswspace(c)) line += static_cast<wchar_t>(towlower(c));
    }
    return wstring();
}

// ---------------------------------------------------------------------------
// ZIP contents list (the files themselves are unpacked by Windows on the PC)
// ---------------------------------------------------------------------------

struct ZipEntry { wstring name; U64 size = 0; bool folder = false, sure = true; };       // sure = the name can be compared exactly
struct ZipList { vector<ZipEntry> entries; U64 total = 0; size_t files = 0; bool encrypted = false, deflate64 = false; };

bool ReadAt(HANDLE f, U64 at, void* p, DWORD n) {
    LARGE_INTEGER l;
    l.QuadPart = static_cast<LONGLONG>(at);
    char* c = static_cast<char*>(p);
    if (!SetFilePointerEx(f, l, nullptr, FILE_BEGIN)) return false;
    while (n) { DWORD got = 0; if (!ReadFile(f, c, n, &got, nullptr) || !got) return false; c += got; n -= got; }
    return true;
}
wstring ReadZip(const wstring& path, ZipList& z) {       // returns a problem, or blank
    z = ZipList();
    HANDLE f = CreateFileW(Long(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return LastError();
    struct Closer { HANDLE h; ~Closer() { CloseHandle(h); } } closer = { f };
    auto u16 = [](const unsigned char* p) { return static_cast<unsigned>(p[0] | p[1] << 8); };
    auto u32 = [&](const unsigned char* p) { return static_cast<U64>(u16(p)) | static_cast<U64>(u16(p + 2)) << 16; };
    auto u64 = [&](const unsigned char* p) { return u32(p) | u32(p + 4) << 32; };
    const wchar_t* bad = L"It isn't a complete ZIP file.";
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart < 22) return bad;
    const U64 size = static_cast<U64>(sz.QuadPart), tail = std::min<U64>(size, 65535 + 22 + 20);
    vector<unsigned char> t(static_cast<size_t>(tail));
    if (!ReadAt(f, size - tail, t.data(), static_cast<DWORD>(tail))) return bad;
    size_t e = t.size() - 22 + 1;
    bool found = false;
    while (e-- > 0) if (u32(&t[e]) == 0x06054b50 && e + 22 + u16(&t[e + 20]) == t.size()) { found = true; break; }
    if (!found) return bad;
    U64 count = u16(&t[e + 10]), len = u32(&t[e + 12]), at = u32(&t[e + 16]);
    if (e >= 20 && u32(&t[e - 20]) == 0x07064b50) {             // ZIP64
        unsigned char r[56];
        const U64 where = u64(&t[e - 20 + 8]);
        if (where > size - 56 || !ReadAt(f, where, r, 56) || u32(r) != 0x06064b50) return bad;
        count = u64(r + 32); len = u64(r + 40); at = u64(r + 48);
    }
    if (len > size || at > size - len) return bad;
    if (len > 512ull * 1024 * 1024) return L"Its contents list is too large.";
    vector<unsigned char> d(static_cast<size_t>(len) + 1);
    if (len && !ReadAt(f, at, d.data(), static_cast<DWORD>(len))) return bad;
    size_t p = 0;
    for (U64 i = 0; i < count; ++i) {
        if (p + 46 > len || u32(&d[p]) != 0x02014b50) return bad;
        const unsigned flags = u16(&d[p + 8]), method = u16(&d[p + 10]), nl = u16(&d[p + 28]), xl = u16(&d[p + 30]), cl = u16(&d[p + 32]);
        if (p + 46 + nl + xl + cl > len) return bad;
        ZipEntry x;
        x.size = u32(&d[p + 24]);
        if (x.size == 0xFFFFFFFF)
            for (size_t q = p + 46 + nl; q + 4 <= p + 46 + nl + xl;) {
                const unsigned id = u16(&d[q]), n = u16(&d[q + 2]);
                if (q + 4 + n > p + 46 + nl + xl) break;
                if (id == 1 && n >= 8) { x.size = u64(&d[q + 4]); break; }
                q += 4 + n;
            }
        const std::string raw(reinterpret_cast<const char*>(&d[p + 46]), nl);
        const bool ascii = std::all_of(raw.begin(), raw.end(), [](char c) { return static_cast<unsigned char>(c) < 128; });
        x.name = LogText(raw);
        for (wchar_t& c : x.name) if (c == L'/') c = L'\\';
        x.folder = !x.name.empty() && x.name.back() == L'\\';
        while (!x.name.empty() && x.name.back() == L'\\') x.name.pop_back();
        x.sure = (ascii || (flags & 0x800)) && x.name.find_first_of(L"<>:\"|?*") == wstring::npos;
        const wstring w = L"\\" + x.name + L"\\";
        if (w.find(L"\\..\\") != wstring::npos || x.name.compare(0, 1, L"\\") == 0 || (x.name.size() > 1 && x.name[1] == L':')) return L"It contains a path that points outside its own folder.";
        if (flags & 1) z.encrypted = true;
        if (method == 9) z.deflate64 = true;
        if (!x.folder) { z.total += x.size; ++z.files; }
        if (!x.name.empty()) z.entries.push_back(x);
        p += 46 + nl + xl + cl;
    }
    return wstring();
}

// ---------------------------------------------------------------------------
// Jobs
// ---------------------------------------------------------------------------

enum class State { Waiting, Running, Done, Warning, Failed, Stopped };
enum class Kind { Stage, Clean };

struct Job {
    Kind kind = Kind::Stage;
    wstring pc, source;                     // Clean: 'source' is the path on the PC
    wstring destFolder;
    bool verify = true, unzip = false, deleteZip = false;
    int threads = 8, keepFreeGB = 5;
    std::atomic<State> state{ State::Waiting };
    std::atomic<bool> stop{ false };
    std::atomic<U64> total{ 0 }, done{ 0 };         // bytes of work, for the progress bar
    std::atomic<bool> known{ false };               // 'total' means something
    std::atomic<bool> finished{ false };            // its thread has ended
    std::atomic<bool> sourceRead{ false };          // the source is really there, so it is worth remembering

    void Step(const wstring& s) { std::lock_guard<std::mutex> g(m_); status_ = s; }
    void Log(const wstring& s) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t b[16];
        swprintf(b, 16, L"%02d:%02d:%02d  ", t.wHour, t.wMinute, t.wSecond);
        std::lock_guard<std::mutex> g(m_);
        if (log_.size() < 500000) log_ += b + s + L"\r\n";
    }
    void Free(const wstring& s) { std::lock_guard<std::mutex> g(m_); free_ = s; }
    void Read(wstring& status, wstring& freeText, wstring* log = nullptr) { std::lock_guard<std::mutex> g(m_); status = status_; freeText = free_; if (log) *log = log_; }
private:
    std::mutex m_;
    wstring status_ = L"Waiting its turn", free_, log_;
};

struct Item { wstring rel; U64 size = 0; FILETIME time = {}; wstring hash; };
struct Tree { vector<Item> files; vector<wstring> folders; U64 bytes = 0; vector<wstring> links; bool single = false; };

bool SameTime(const FILETIME& a, const FILETIME& b) {        // FAT and some servers round to 2 seconds
    const U64 x = static_cast<U64>(a.dwHighDateTime) << 32 | a.dwLowDateTime, y = static_cast<U64>(b.dwHighDateTime) << 32 | b.dwLowDateTime;
    return (x > y ? x - y : y - x) <= 20000000ull;
}
// Lists a file or folder. Doesn't follow links. Returns a problem, or blank.
wstring ListTree(const wstring& root, Tree& t, const std::atomic<bool>& stop) {
    t = Tree();
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    if (!GetFileAttributesExW(Long(root).c_str(), GetFileExInfoStandard, &a)) return LastError();
    if (!(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        Item i;
        i.size = static_cast<U64>(a.nFileSizeHigh) << 32 | a.nFileSizeLow;
        i.time = a.ftLastWriteTime;
        t.files.push_back(i);
        t.bytes = i.size;
        t.single = true;
        return wstring();
    }
    vector<wstring> todo(1);
    while (!todo.empty()) {
        if (stop) return L"Stopped.";
        const wstring rel = todo.back();
        todo.pop_back();
        WIN32_FIND_DATAW d;
        HANDLE h = FindFirstFileExW((Long(root) + rel + L"\\*").c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_NOT_FOUND) continue;
            return L"Can't list " + root + rel + L": " + LastError();
        }
        do {
            const wstring n = d.cFileName;
            if (n == L"." || n == L"..") continue;
            const wstring r = rel + L"\\" + n;
            if ((d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && (d.dwReserved0 == IO_REPARSE_TAG_SYMLINK || d.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT)) { t.links.push_back(r); continue; }
            if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { t.folders.push_back(r); todo.push_back(r); continue; }
            Item i;
            i.rel = r;
            i.size = static_cast<U64>(d.nFileSizeHigh) << 32 | d.nFileSizeLow;
            i.time = d.ftLastWriteTime;
            t.bytes += i.size;
            t.files.push_back(i);
        } while (FindNextFileW(h, &d));
        const DWORD e = GetLastError();
        FindClose(h);
        if (e != ERROR_NO_MORE_FILES) return L"Can't list " + root + rel + L": " + ErrorText(static_cast<HRESULT>(e));
    }
    std::sort(t.folders.begin(), t.folders.end());      // parents before children
    return wstring();
}

// Spreads the bandwidth limit over everything that is copying.
void Throttle(size_t bytes) {
    static std::mutex m;
    static ULONGLONG next = 0;
    const int limit = g_set.stage.limitMBps;
    if (limit <= 0) return;
    ULONGLONG wait = 0;
    {
        std::lock_guard<std::mutex> g(m);
        const ULONGLONG now = GetTickCount64();
        if (next < now) next = now;
        wait = next - now;
        next += static_cast<ULONGLONG>(bytes) * 1000 / (static_cast<ULONGLONG>(limit) * 1048576);
    }
    if (wait) Sleep(static_cast<DWORD>(std::min<ULONGLONG>(wait, 5000)));
}

struct Buffer {                             // page-aligned, as unbuffered reads need
    explicit Buffer(size_t n) : p(static_cast<char*>(VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))), size(p ? n : 0) {}
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    ~Buffer() { if (p) VirtualFree(p, 0, MEM_RELEASE); }
    char* p;
    size_t size;
};
struct File {
    explicit File(HANDLE x) : h(x) {}
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() { Close(); }
    void Close() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
    HANDLE h;
};

bool FileMatches(const wstring& path, const Item& i) {
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    return GetFileAttributesExW(Long(path).c_str(), GetFileExInfoStandard, &a) && !(a.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        && (static_cast<U64>(a.nFileSizeHigh) << 32 | a.nFileSizeLow) == i.size && SameTime(a.ftLastWriteTime, i.time);
}
wstring PartialName(const wstring& dest, const Item& i) {     // tied to this exact version of the source
    wchar_t b[48];
    swprintf(b, 48, L".%llx-%08lx%08lx.partial", i.size, static_cast<unsigned long>(i.time.dwHighDateTime), static_cast<unsigned long>(i.time.dwLowDateTime));
    return dest + b;
}
// Copies one file, hashing the source on the way. Returns a problem, or blank.
// The bytes one file added to the job's progress. Files run side by side, so when one has to be done
// again only its own share may be taken back.
struct Share {
    Job& j;
    U64 n = 0;
    bool keep = false;
    explicit Share(Job& job) : j(job) {}
    ~Share() { if (!keep) j.done -= n; }
    void Add(U64 b) { n += b; j.done += b; }
};
wstring CopyOne(Job& j, const wstring& src, const wstring& dst, Item& i, bool hash, Buffer& buf) {
    if (!buf.size) return L"Out of memory.";
    File in(CreateFileW(Long(src).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!in) return L"Can't read the source: " + LastError();
    const bool have = FileMatches(dst, i);
    const wstring part = PartialName(dst, i);
    File out(INVALID_HANDLE_VALUE);
    U64 skip = i.size;                      // bytes the PC already has
    if (!have) {
        const DWORD pa = Attributes(part);
        if (pa != INVALID_FILE_ATTRIBUTES && (pa & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) return L"Something else is in the way: " + part;
        out.h = CreateFileW(Long(part).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (!out) return L"Can't write to the PC: " + LastError();
        LARGE_INTEGER n = {};
        GetFileSizeEx(out.h, &n);
        // Go back a little: the end of an interrupted file is the part most likely to be damaged.
        const U64 safe = 16ull * 1048576;
        skip = static_cast<U64>(n.QuadPart) > safe && static_cast<U64>(n.QuadPart) <= i.size ? (static_cast<U64>(n.QuadPart) - safe) / buf.size * buf.size : 0;
        n.QuadPart = static_cast<LONGLONG>(skip);
        if (!SetFilePointerEx(out.h, n, nullptr, FILE_BEGIN) || !SetEndOfFile(out.h)) return L"Can't write to the PC: " + LastError();
        if (skip) j.Log(L"Carrying on from " + FormatSize(skip) + (i.rel.empty() ? L"" : L": " + i.rel.substr(1)));
    }
    Share share(j);
    U64 at = 0;
    if (!hash) {                            // nothing to do for the part that is already there
        LARGE_INTEGER n;
        n.QuadPart = static_cast<LONGLONG>(skip);
        if (!SetFilePointerEx(in.h, n, nullptr, FILE_BEGIN)) return L"Can't read the source: " + LastError();
        at = skip;
        share.Add(skip);
    }
    Sha256 sha;
    for (;;) {
        if (j.stop) return L"Stopped.";
        DWORD got = 0;
        if (!ReadFile(in.h, buf.p, static_cast<DWORD>(buf.size), &got, nullptr)) return L"Can't read the source: " + LastError();
        if (!got) break;
        if (hash) sha.Add(buf.p, got);
        if (at + got > i.size) return L"The source changed while it was being copied.";
        if (at >= skip) {
            DWORD put = 0;
            Throttle(got);
            if (!WriteFile(out.h, buf.p, got, &put, nullptr) || put != got) return L"Can't write to the PC: " + LastError();
        }
        at += got;
        share.Add(got);
    }
    if (at != i.size) return L"The source changed while it was being copied.";
    if (hash) i.hash = sha.Done();
    if (have) { share.keep = true; return wstring(); }
    if (!SetFileTime(out.h, nullptr, nullptr, &i.time) || !FlushFileBuffers(out.h)) return L"Can't finish the file on the PC: " + LastError();
    out.Close();
    const DWORD a = Attributes(dst);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY)) SetFileAttributesW(Long(dst).c_str(), a & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
    if (!MoveFileExW(Long(part).c_str(), Long(dst).c_str(), MOVEFILE_REPLACE_EXISTING)) return L"Can't finish the file on the PC: " + LastError();
    share.keep = true;
    return wstring();
}
// Reads a file back from the PC, not from this computer's cache.
wstring HashBack(Job& j, const wstring& path, Buffer& buf, wstring& problem) {
    File f(CreateFileW(Long(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!f || !buf.size) { problem = LastError(); return wstring(); }
    Sha256 sha;
    Share share(j);
    for (;;) {
        if (j.stop) { problem = L"Stopped."; return wstring(); }
        DWORD got = 0;
        if (!ReadFile(f.h, buf.p, static_cast<DWORD>(buf.size), &got, nullptr)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            problem = LastError();
            return wstring();
        }
        if (!got) break;
        Throttle(got);
        sha.Add(buf.p, got);
        share.Add(got);
    }
    share.keep = true;
    return sha.Done();
}

// ---- Running Windows' own tools on the PC ----

// Only plain characters may go into a command that cmd.exe reads.
bool PlainPath(const wstring& p) {
    return std::all_of(p.begin(), p.end(), [](wchar_t c) { return c < 128 && (iswalnum(c) || wcschr(L" ._-()\\:+,=@", c) != nullptr); });
}
// Starts a command on the PC and waits for it to end. 'exe' is its process name.
bool RunOnPc(Job& j, const wstring& command, const wchar_t* exe, const wchar_t* what, U64 maxMinutes, wstring& problem) {
    Wmi w;
    HRESULT hr = w.Connect(j.pc, L"root\\cimv2");
    if (FAILED(hr)) { problem = L"WMI can't be used on this PC: " + ErrorText(hr); return false; }
    wstring pid;
    if (!StartOnPc(w, command, pid, problem)) return false;
    const ULONGLONG from = GetTickCount64();
    const wstring find = L"SELECT Name FROM Win32_Process WHERE ProcessId=" + pid;
    int misses = 0;
    for (;;) {
        for (int k = 0; k < 5 && !j.stop; ++k) Sleep(200);
        const U64 sec = (GetTickCount64() - from) / 1000;
        j.Step(wstring(what) + L", " + DurationText(sec));
        vector<WmiRow> rows;
        const bool asked = SUCCEEDED(w.Query(find.c_str(), { L"Name" }, rows));
        if (asked && (rows.empty() || Lower(rows[0][0]) != Lower(exe))) return true;
        if (!asked && ++misses > 30) { problem = L"Lost the connection to the PC."; return false; }
        if (asked) misses = 0;
        if (j.stop || sec > maxMinutes * 60) {
            bool ended = false;
            if (asked) {                    // still ours: the same number and the same name
                Com<IWbemClassObject> r;
                w.Call(L"Win32_Process", L"Win32_Process.Handle=\"" + pid + L"\"", L"Terminate", nullptr, r);
                Sleep(1000);
                rows.clear();
                ended = SUCCEEDED(w.Query(find.c_str(), { L"Name" }, rows)) && rows.empty();
            }
            if (!ended) j.Log(wstring(exe) + L" couldn't be stopped on the PC, so it may carry on by itself. Anything it leaves stays in the clean-up list.");
            problem = j.stop ? L"Stopped." : L"It took too long.";
            return false;
        }
    }
}
// Has the PC hash a file by itself. Blank if that isn't possible.
wstring HashOnPc(Job& j, const wstring& pathThere, wstring& problem) {
    if (!PlainPath(pathThere)) { problem = L"its name has special characters"; return wstring(); }
    const wstring out = TempFileOnPc(), here = FromHere(j.pc, out);
    const bool ran = RunOnPc(j, L"C:\\Windows\\System32\\cmd.exe /s /c \"C:\\Windows\\System32\\certutil.exe -hashfile \"" + pathThere + L"\" SHA256 > \"" + out + L"\"\"", L"cmd.exe", L"Checking the hash on the PC", 120, problem);
    wstring text;
    ReadText(here, text);
    DeleteFileW(here.c_str());
    if (!ran) return wstring();
    const wstring h = HashFromCertutil(text);
    if (h.empty()) problem = L"certutil gave no hash";
    return h;
}

// ---- Deleting ----

wstring DeleteTree(const wstring& p, const std::atomic<bool>& stop) {     // returns a problem, or blank
    const DWORD a = Attributes(p);
    if (a == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND ? wstring() : p + L": " + LastError();
    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(Long(p).c_str(), a & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return DeleteFileW(Long(p).c_str()) ? wstring() : p + L": " + LastError();
    if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) {              // a link is removed, never followed
        WIN32_FIND_DATAW d;
        HANDLE h = FindFirstFileW(Long(p + L"\\*").c_str(), &d);
        if (h != INVALID_HANDLE_VALUE) {
            vector<wstring> names;
            do { const wstring n = d.cFileName; if (n != L"." && n != L"..") names.push_back(n); } while (FindNextFileW(h, &d));
            FindClose(h);
            for (const wstring& n : names) {
                if (stop) return L"Stopped.";
                const wstring e = DeleteTree(p + L"\\" + n, stop);
                if (!e.empty()) return e;
            }
        }
    }
    return RemoveDirectoryW(Long(p).c_str()) ? wstring() : p + L": " + LastError();
}
// Whether 'name' is an unfinished copy of 'of', as PartialName makes them.
bool IsPartialOf(const wstring& name, const wstring& of) {
    const wstring n = Lower(name), o = Lower(of) + L".", end = L".partial";
    if (n.size() <= o.size() + end.size() || n.compare(0, o.size(), o) != 0 || n.compare(n.size() - end.size(), end.size(), end) != 0) return false;
    return n.substr(o.size(), n.size() - o.size() - end.size()).find_first_not_of(L"0123456789abcdef-") == wstring::npos;
}
void DropPartials(const wstring& file) {         // unfinished copies beside a single file
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW(Long(file + L".*.partial").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return;
    vector<wstring> names;
    do { if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && IsPartialOf(d.cFileName, LastPart(file))) names.push_back(d.cFileName); } while (FindNextFileW(h, &d));
    FindClose(h);
    for (const wstring& n : names) DeleteFileW(Long(file.substr(0, file.rfind(L'\\') + 1) + n).c_str());
}
// Removes something this program put on the PC. It is renamed first, which fails if anything inside is in use.
wstring RemoveOurs(const wstring& pc, const wstring& pathThere, const std::atomic<bool>& stop) {
    if (!GoodDestFolder(pathThere, false) || pathThere.find(L'\\', 3) == wstring::npos) return L"That path isn't one this program would delete.";
    if (!IsOurs(pc, pathThere)) return L"It isn't in the record of what this program put there, so it was left alone.";
    const wstring here = FromHere(pc, pathThere);
    DropPartials(here);
    const DWORD a = Attributes(here);
    if (a == INVALID_FILE_ATTRIBUTES) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) { Mark(pc, pathThere, false); return wstring(); }
        return ErrorText(static_cast<HRESULT>(e));
    }
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) return L"It has been replaced by a link, so it was left alone.";
    const wstring away = pathThere + L".deleting-" + ShortId(), awayHere = FromHere(pc, away);
    if (!MoveFileExW(Long(here).c_str(), Long(awayHere).c_str(), 0)) {
        const DWORD e = GetLastError();
        return e == ERROR_SHARING_VIOLATION || e == ERROR_ACCESS_DENIED ? L"Something in it is in use, or access was denied. Nothing was deleted." : ErrorText(static_cast<HRESULT>(e));
    }
    Mark(pc, away, true);
    Mark(pc, pathThere, false);
    const wstring e = DeleteTree(awayHere, stop);
    if (e.empty()) Mark(pc, away, false);
    return e.empty() ? e : L"Only partly deleted. The rest is in " + away + L". " + e;
}

// ---- Staging ----

wstring MakeFolder(const wstring& p) {       // returns a problem, or blank
    if (CreateDirectoryW(Long(p).c_str(), nullptr)) return wstring();
    const DWORD e = GetLastError(), a = Attributes(p);
    if (a == INVALID_FILE_ATTRIBUTES) return L"Can't create " + p + L": " + ErrorText(static_cast<HRESULT>(e));
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) return p + L" is a link to somewhere else, so it wasn't used.";
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return p + L" is a file, not a folder.";
    return wstring();
}
// Runs 'work' for every index on several threads. Stops handing out work when 'stop' is set.
void Spread(size_t count, int threads, const std::atomic<bool>& stop, const std::function<void(size_t, Buffer&)>& work) {
    std::atomic<size_t> next(0);
    auto run = [&] {
        Buffer buf(1048576);
        for (size_t i; !stop && (i = next++) < count;) work(i, buf);
    };
    vector<std::thread> t;
    const size_t n = std::min(count, static_cast<size_t>(std::max(1, threads)));
    for (size_t i = 1; i < n; ++i) t.emplace_back(run);
    run();
    for (std::thread& x : t) x.join();
}
wstring StopText(const Job& j, const wstring& s) { return j.stop ? wstring(L"Stopped.") : s; }

// Compares an unpacked folder with the ZIP's contents list. Returns a problem, or blank.
wstring CheckUnzipped(const wstring& folder, const ZipList& z, const std::atomic<bool>& stop) {
    Tree t;
    const wstring e = ListTree(folder, t, stop);
    if (!e.empty()) return e;
    std::map<wstring, U64> have;
    for (const Item& i : t.files) have[Lower(i.rel.substr(1))] = i.size;
    size_t missing = 0, wrong = 0;
    wstring first;
    for (const ZipEntry& x : z.entries) {
        if (x.folder || !x.sure) continue;
        const auto it = have.find(Lower(x.name));
        if (it == have.end()) { if (!missing++ && first.empty()) first = x.name; }
        else if (it->second != x.size) { if (!wrong++ && first.empty()) first = x.name; }
    }
    if (missing || wrong) return CountText(missing, L"file") + L" missing and " + CountText(wrong, L"file") + L" the wrong size, such as " + first;
    if (have.size() < z.files && std::all_of(z.entries.begin(), z.entries.end(), [](const ZipEntry& x) { return x.sure; })) return L"some files share the same name";
    return wstring();
}
wstring Unzip(Job& j, const wstring& zipThere, const ZipList& z, wstring& folderThere) {
    folderThere = zipThere.substr(0, zipThere.size() - 4);
    while (!folderThere.empty() && (folderThere.back() == L' ' || folderThere.back() == L'.')) folderThere.pop_back();
    const wstring here = FromHere(j.pc, folderThere);
    const DWORD a = Attributes(here);
    if (a != INVALID_FILE_ATTRIBUTES) {
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) return folderThere + L" is a link to somewhere else, so it wasn't used.";
        j.Step(L"Checking the unzipped folder...");
        if ((a & FILE_ATTRIBUTE_DIRECTORY) && CheckUnzipped(here, z, j.stop).empty()) { j.Log(L"Already unzipped to " + folderThere + L", with every file the right size."); return wstring(); }
        if (j.stop) return L"Stopped.";
        if (!IsOurs(j.pc, folderThere)) return folderThere + L" already exists, doesn't match the ZIP, and wasn't put there by this program. Rename or remove it first.";
        j.Log(L"The unzipped folder is incomplete or out of date. Replacing it.");
        const wstring e = RemoveOurs(j.pc, folderThere, j.stop);
        if (!e.empty()) return e;
    }
    // Unpack beside it, check it, then rename. A half-unpacked folder never gets the real name.
    const wstring workThere = folderThere + L".unzipping-" + ShortId(), work = FromHere(j.pc, workThere);
    wstring e = MakeFolder(work);
    if (!e.empty()) return e;
    Mark(j.pc, workThere, true);
    auto drop = [&] { const std::atomic<bool> no(false); RemoveOurs(j.pc, workThere, no); };
    const bool tar = !z.deflate64 && Exists(FromHere(j.pc, L"C:\\Windows\\System32\\tar.exe"));
    const wstring command = tar ? L"C:\\Windows\\System32\\tar.exe -xf \"" + zipThere + L"\" -C \"" + workThere + L"\""
        : L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe -NoProfile -NonInteractive -Command \"Add-Type -AssemblyName System.IO.Compression.FileSystem; [IO.Compression.ZipFile]::ExtractToDirectory("
          + PsQuote(zipThere) + L", " + PsQuote(workThere) + L")\"";
    j.Log(wstring(L"Unzipping on the PC with ") + (tar ? L"tar" : L"PowerShell") + L": " + CountText(z.files, L"file") + L", " + FormatSize(z.total));
    wstring problem;
    if (!RunOnPc(j, command, tar ? L"tar.exe" : L"powershell.exe", L"Unzipping on the PC", 180, problem)) { drop(); return L"Unzipping failed. " + problem; }
    j.Step(L"Checking the unzipped files...");
    e = CheckUnzipped(work, z, j.stop);
    if (!e.empty()) { drop(); return j.stop ? wstring(L"Stopped.") : L"Unzipping didn't work: " + e + L"."; }
    for (int k = 0;; ++k) {                 // a virus scanner can hold new files for a moment
        if (MoveFileExW(Long(work).c_str(), Long(here).c_str(), 0)) break;
        const wstring why = LastError();
        if (k >= 20 || j.stop) return L"Unzipped to " + workThere + L", but it couldn't be renamed: " + why;
        Sleep(1000);
    }
    Mark(j.pc, folderThere, true);
    Mark(j.pc, workThere, false);
    j.Log(L"Unzipped to " + folderThere + L". All " + CountText(z.files, L"file") + L" are there and the right size.");
    return wstring();
}

struct Result { State state; wstring text; };
Result StageNow(Job& j) {
    auto fail = [&](const wstring& s) { return Result{ j.stop ? State::Stopped : State::Failed, StopText(j, s) }; };
    // The source
    j.Step(L"Reading the source...");
    Tree t;
    wstring e = ListTree(j.source, t, j.stop);
    if (!e.empty()) return fail(L"Can't read the source. " + e);
    if (t.files.empty()) return fail(L"The source folder is empty.");
    j.sourceRead = true;
    const wstring name = LastPart(j.source);
    if (name.find(L".deleting-") != wstring::npos || name.find(L".unzipping-") != wstring::npos) return fail(L"That is a leftover from this program, not an installer.");
    j.Log(L"Source: " + j.source + L" (" + CountText(t.files.size(), L"file") + L", " + FormatSize(t.bytes) + L")");
    if (!t.links.empty()) j.Log(L"Skipping " + CountText(t.links.size(), L"link") + L" in the source, such as " + t.links[0].substr(1));
    const bool zip = t.single && EndsWith(name, L".zip");
    ZipList z;
    wstring zipProblem;
    if (zip && j.unzip) {
        zipProblem = ReadZip(j.source, z);
        if (zipProblem.empty() && z.encrypted) zipProblem = L"It has a password.";
        if (!zipProblem.empty()) j.Log(L"This ZIP won't be unzipped. " + zipProblem);
    }

    // The PC
    j.Step(L"Looking for the PC...");
    Net f;
    f.pc = j.pc;
    CheckNetwork(f);
    if (!f.resolved) return fail(L"The PC isn't in DNS. Check the spelling.");
    if (!f.online) return fail(L"The PC is offline: no reply to ping or on port 445.");
    if (!f.port445 && !IsThisPc(j.pc)) return fail(L"The PC is online, but port 445 is closed.");
    if (!IsThisPc(j.pc) && !NoNameCheck(j.pc)) {
        const wstring real = RealName(j.pc);
        if (real.empty()) j.Log(L"The PC's own name couldn't be confirmed.");
        else if (!SamePc(real, j.pc)) return fail(L"Wrong PC: " + f.ip + L" is really " + Upper(real) + L" (stale DNS). Nothing was copied.");
    }
    const wstring drive = FromHere(j.pc, j.destFolder.substr(0, 3));
    ULARGE_INTEGER avail = {}, all = {}, unused = {};
    if (!GetDiskFreeSpaceExW((drive.back() == L'\\' ? drive : drive + L"\\").c_str(), &avail, &all, &unused)) return fail(L"Can't open the admin share. " + LastError());
    j.Free(GbText(avail.QuadPart));

    // Room for what isn't there yet, for the unzipped files, and some to spare
    const wstring destThere = j.destFolder + L"\\" + name, dest = FromHere(j.pc, destThere);
    vector<char> need(t.files.size(), 0);
    size_t missing = 0;
    U64 bytes = 0;
    j.Step(L"Comparing with what's on the PC...");
    for (size_t i = 0; i < t.files.size(); ++i) {
        if (j.stop) return fail(L"");
        if (!FileMatches(dest + t.files[i].rel, t.files[i])) { need[i] = 1; ++missing; bytes += t.files[i].size; }
    }
    const bool unzip = zip && j.unzip && zipProblem.empty();
    const wstring folderThere = zip ? destThere.substr(0, destThere.size() - 4) : destThere;
    if (unzip && j.deleteZip && !Exists(dest) && Exists(FromHere(j.pc, folderThere)) && !(Attributes(FromHere(j.pc, folderThere)) & FILE_ATTRIBUTE_REPARSE_POINT) && CheckUnzipped(FromHere(j.pc, folderThere), z, j.stop).empty())
        return { State::Done, L"Already unzipped in " + folderThere + L", with every file the right size. The ZIP isn't kept on the PC." };
    if (j.stop) return fail(L"");
    const U64 want = bytes + (unzip && !Exists(FromHere(j.pc, folderThere)) ? z.total : 0), keep = static_cast<U64>(j.keepFreeGB) * 1073741824ull;
    if (want && want + keep > avail.QuadPart)
        return fail(L"Not enough room: this needs " + GbText(want) + L" and leaves " + std::to_wstring(j.keepFreeGB) + L" GB spare, but only " + GbText(avail.QuadPart) + L" is free. Nothing was copied.");

    // Copy
    for (size_t at = 3; at != wstring::npos;) {             // C:\TEMP, one level at a time
        at = j.destFolder.find(L'\\', at + 1);
        e = MakeFolder(FromHere(j.pc, j.destFolder.substr(0, at)));
        if (!e.empty()) return fail(e);
    }
    const DWORD was = Attributes(dest);
    if (was != INVALID_FILE_ATTRIBUTES) {
        if (was & FILE_ATTRIBUTE_REPARSE_POINT) return fail(destThere + L" is a link to somewhere else, so it wasn't used.");
        if (((was & FILE_ATTRIBUTE_DIRECTORY) != 0) == t.single) return fail(destThere + (t.single ? L" is a folder on the PC." : L" is a file on the PC."));
        if (!IsOurs(j.pc, destThere)) j.Log(destThere + L" was already there, so clean-up won't offer to delete it.");
    } else if (!Mark(j.pc, destThere, true)) return fail(L"Can't write to " + StagedFile() + L", so nothing was copied.");
    if (!t.single) {
        e = MakeFolder(dest);
        for (size_t i = 0; e.empty() && i < t.folders.size() && !j.stop; ++i) e = MakeFolder(dest + t.folders[i]);
        if (!e.empty() || j.stop) return fail(e);
    }
    j.total = t.bytes * (j.verify ? 2 : 1);
    j.known = true;
    if (missing) j.Log(L"Copying " + CountText(missing, L"file") + L", " + FormatSize(bytes) + L", to " + destThere);
    else j.Log(L"Everything is already on the PC.");
    j.Step(missing ? L"Copying" : L"Reading the source");
    std::mutex m;
    vector<wstring> problems;
    auto problem = [&](const Item& i, const wstring& s) { std::lock_guard<std::mutex> g(m); if (problems.size() < 20) problems.push_back((i.rel.empty() ? name : i.rel.substr(1)) + L": " + s); };
    const ULONGLONG started = GetTickCount64();
    auto copy = [&](Item& i, Buffer& buf) {
        for (int tries = 1;; ++tries) {
            const wstring p = CopyOne(j, j.source + i.rel, dest + i.rel, i, j.verify, buf);
            if (p.empty()) return true;
            if (j.stop) return false;
            if (tries >= 4) { problem(i, p); return false; }
            j.Log(L"Trying again in " + std::to_wstring(tries * 5) + L" seconds. " + (i.rel.empty() ? L"" : i.rel.substr(1) + L": ") + p);
            for (int k = 0; k < tries * 25 && !j.stop; ++k) Sleep(200);
        }
    };
    std::atomic<bool> giveUp(false);
    Spread(t.files.size(), j.threads, j.stop, [&](size_t i, Buffer& buf) {
        if (giveUp || (!j.verify && !need[i])) { if (!need[i]) j.done += t.files[i].size; return; }
        if (!copy(t.files[i], buf)) giveUp = true;
    });
    if (j.stop) return fail(L"");
    if (!problems.empty()) { for (const wstring& p : problems) j.Log(p); return fail(L"Copy failed. " + problems[0]); }
    if (missing) {
        const U64 ms = std::max<U64>(1, GetTickCount64() - started);
        j.Log(L"Copied in " + DurationText(ms / 1000) + L", " + FormatSize(bytes * 1000 / ms) + L" per second.");
    }

    // Verify
    wstring checked = L"not verified";
    if (j.verify) {
        std::atomic<size_t> redone(0);
        std::atomic<bool> bad(false);
        j.done = t.bytes;
        auto check = [&](size_t n, Buffer& buf) {
            Item& i = t.files[n];
            const wstring path = dest + i.rel;
            for (int round = 0; round < 2; ++round) {
                wstring why, h;
                bool byPc = false;
                if (i.size >= 64ull * 1048576 && !IsThisPc(j.pc)) {
                    h = HashOnPc(j, destThere + i.rel, why);
                    if (j.stop) return;
                    byPc = !h.empty();
                    if (byPc) j.done += i.size;
                    else j.Log(L"The PC couldn't check the hash itself (" + why + L"), so the file is being read back over the network.");
                }
                if (h.empty()) { why.clear(); j.Step(L"Verifying"); h = HashBack(j, path, buf, why); }
                if (j.stop) return;
                if (!h.empty() && !i.hash.empty() && h == i.hash) {
                    if (t.single) j.Log(L"SHA-256 " + h + (byPc ? L", checked on the PC" : L", read back from the PC"));
                    return;
                }
                if (round == 1) { problem(i, h.empty() ? L"couldn't be checked: " + why : wstring(L"still doesn't match the source after a second copy")); bad = true; return; }
                j.Log((i.rel.empty() ? name : i.rel.substr(1)) + (h.empty() ? L" couldn't be read back (" + why + L")" : wstring(L" doesn't match the source")) + L". Copying it again.");
                DeleteFileW(Long(path).c_str());
                if (!h.empty()) j.done -= i.size;   // it will be checked again
                if (!copy(i, buf)) { bad = true; return; }
                j.done -= i.size;                   // this copy was counted the first time
                ++redone;
            }
        };
        j.Step(L"Verifying");
        Spread(t.files.size(), j.threads, j.stop, [&](size_t i, Buffer& buf) { if (!bad) check(i, buf); });
        if (j.stop) return fail(L"");
        if (bad) { for (const wstring& p : problems) j.Log(p); return fail(L"Verification failed. " + (problems.empty() ? L"" : problems[0])); }
        checked = L"verified";
        j.Log(L"Verified " + CountText(t.files.size(), L"file") + L" with SHA-256." + (redone ? L" " + CountText(redone, L"file") + L" had to be copied twice." : L""));
    } else j.Log(L"Not verified, because checking is turned off.");
    // Tidy up after earlier tries, and mention anything that isn't from this source
    if (t.single) DropPartials(dest);
    else if (was != INVALID_FILE_ATTRIBUTES) {
        Tree there;
        if (ListTree(dest, there, j.stop).empty()) {
            std::map<wstring, bool> known;
            for (const Item& i : t.files) known[Lower(i.rel)] = true;
            size_t extra = 0;
            wstring first;
            for (const Item& i : there.files) {
                const wstring l = Lower(i.rel);
                if (known.count(l)) continue;
                const size_t end = l.size() > 8 ? l.rfind(L'.', l.size() - 9) : wstring::npos;       // the dot before "<size>-<time>.partial"
                if (end != wstring::npos && known.count(l.substr(0, end)) && IsPartialOf(LastPart(l), LastPart(l.substr(0, end)))) { DeleteFileW(Long(dest + i.rel).c_str()); continue; }
                if (!extra++) first = i.rel.substr(1);
            }
            if (extra) j.Log(L"The folder on the PC also has " + CountText(extra, L"file") + L" that the source doesn't, such as " + first + L". Left alone.");
        }
    }
    j.done = j.total.load();

    // Unzip
    wstring where = destThere;
    if (unzip) {
        wstring folder;
        e = Unzip(j, destThere, z, folder);
        if (j.stop) return { State::Stopped, L"Stopped. The ZIP was copied and " + checked + L", but not unzipped." };
        if (!e.empty()) { j.Log(e); return { State::Warning, L"ZIP copied and " + checked + L", but not unzipped. " + e }; }
        where = folder;
        if (j.deleteZip) {
            if (!IsOurs(j.pc, destThere)) j.Log(L"The ZIP was already on the PC before, so it wasn't deleted.");
            else { e = RemoveOurs(j.pc, destThere, j.stop); j.Log(e.empty() ? L"Deleted the ZIP from the PC." : L"The ZIP couldn't be deleted. " + e); }
        }
    }
    if (GetDiskFreeSpaceExW((drive.back() == L'\\' ? drive : drive + L"\\").c_str(), &avail, &all, &unused)) j.Free(GbText(avail.QuadPart));
    if (zip && j.unzip && !unzip) return { State::Warning, L"ZIP copied and " + checked + L", but not unzipped. " + zipProblem };
    if (!t.links.empty()) return { State::Warning, L"In " + where + L", " + checked + L". " + CountText(t.links.size(), L"link") + L" in the source skipped." };
    return { j.verify ? State::Done : State::Warning, L"In " + where + L", " + checked + (unzip ? L" and unzipped" : L"") };
}
Result CleanNow(Job& j) {
    j.Step(L"Looking for the PC...");
    Net f;
    f.pc = j.pc;
    CheckNetwork(f);
    if (!f.online) return { State::Failed, L"The PC is offline. It stays in the clean-up list." };
    if (!IsThisPc(j.pc)) {                  // never delete on a PC whose name can't be confirmed
        const wstring real = RealName(j.pc);
        if (real.empty()) return { State::Failed, L"The PC's own name couldn't be confirmed, so nothing was deleted." };
        if (!NoNameCheck(j.pc) && !SamePc(real, j.pc)) return { State::Failed, L"Wrong PC: it's really " + Upper(real) + L" (stale DNS). Nothing was deleted." };
    }
    j.Step(L"Deleting...");
    const wstring e = RemoveOurs(j.pc, j.source, j.stop);
    if (!e.empty()) return { j.stop ? State::Stopped : State::Failed, e };
    j.Log(L"Deleted " + j.source);
    return { State::Done, L"Deleted " + j.source };
}
void RunJob(std::shared_ptr<Job> j) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const Result r = j->kind == Kind::Stage ? StageNow(*j) : CleanNow(*j);
    j->Step(r.text);
    j->Log(r.text);
    j->state = r.state;
    j->finished = true;
    CoUninitialize();
}

// ---------------------------------------------------------------------------
// The page
// ---------------------------------------------------------------------------

enum {
    idSource = 100, idFile, idFolder, idPcs, idVerify, idUnzip, idDeleteZip, idStage, idStop, idList, idDetails, idCopy, idClean,
    idmAgain = 200, idmStop, idmOpen, idmClean, idmRemove
};
enum { timerRefresh = 1 };
enum { cPc, cWhat, cStatus, cProgress, cSpeed, cFree, cCount };
const Column kCols[cCount] = { { L"PC", 120, false }, { L"What", 165, false }, { L"Status", 350, false }, { L"Progress", 125, false }, { L"Speed", 155, false }, { L"Free", 60, false } };

struct Row { std::shared_ptr<Job> job; State shown = State::Waiting; U64 lastDone = 0; ULONGLONG lastTick = 0; double speed = 0; };

HWND g_wnd, g_source, g_file, g_folder, g_pcs, g_verify, g_unzip, g_deleteZip, g_stage, g_stop, g_list, g_details, g_copy, g_clean;
vector<Row> g_rows;
wstring g_notice;
History g_recent(g_set.stage.recentSources, g_set.stage.recentCount);

void SetStatus(const wstring& s) { PageStatus(pgStage, s); }
bool Active(State s) { return s == State::Waiting || s == State::Running; }
wstring SourceText() {               // also takes a path pasted with quotes around it
    wstring s = Trim(WindowText(g_source));
    if (s.size() > 1 && s.front() == L'"' && s.back() == L'"') s = Trim(s.substr(1, s.size() - 2));
    for (wchar_t& c : s) if (c == L'/') c = L'\\';
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    return s;
}
wstring RowDest(const Job& j) { return j.kind == Kind::Clean ? j.source : j.destFolder + L"\\" + LastPart(j.source); }

wstring ReportText(const vector<int>& idx) {
    wstring t;
    for (int i : idx) {
        Job& j = *g_rows[static_cast<size_t>(i)].job;
        wstring status, freeText, log;
        j.Read(status, freeText, &log);
        t += (t.empty() ? L"" : L"\r\n") + j.pc + L": " + (j.kind == Kind::Clean ? L"clean up " : L"") + LastPart(j.source) + L"\r\n" + (log.empty() ? status + L"\r\n" : log);
    }
    return t;
}
void ShowDetails() {
    vector<int> sel = SelectedRows(g_list, g_rows.size());
    if (sel.empty() && g_rows.size() == 1) sel.push_back(0);
    if (sel.size() > 20) sel.resize(20);
    const wstring t = sel.empty() ? (g_rows.empty() ? L"" : L"Select a row above to see what happened.") : ReportText(sel);
    if (WindowText(g_details) == t) return;
    const LRESULT line = SendMessageW(g_details, EM_GETFIRSTVISIBLELINE, 0, 0);
    SetWindowTextW(g_details, t.c_str());
    SendMessageW(g_details, EM_LINESCROLL, 0, line);
}
void UpdateButtons() {
    const bool any = std::any_of(g_rows.begin(), g_rows.end(), [](const Row& r) { return Active(r.job->state); });
    Enable(g_stop, any, g_list);
    Enable(g_copy, !g_rows.empty(), g_list);
    Enable(g_unzip, EndsWith(SourceText(), L".zip"), g_list);
    Enable(g_deleteZip, EndsWith(SourceText(), L".zip") && g_set.stage.unzip, g_list);
}
void Summary() {
    size_t n[6] = {};
    for (const Row& r : g_rows) ++n[static_cast<size_t>(r.job->state.load())];
    wstring s;
    auto add = [&](size_t k, const wchar_t* t) { if (k) s += (s.empty() ? L"" : L",  ") + std::to_wstring(k) + L" " + t; };
    add(n[1], L"working"); add(n[0], L"waiting"); add(n[2], L"done"); add(n[3], L"to check"); add(n[4], L"failed"); add(n[5], L"stopped");
    SetStatus((s.empty() ? wstring(L"Choose what to copy, paste PC names, then press Stage (F5).") : s) + g_notice);
}
// Starts waiting jobs and keeps the list up to date. Runs from a timer.
void Refresh() {
    int running = 0;
    for (const Row& r : g_rows) if (r.job->state == State::Running) ++running;
    for (Row& r : g_rows) {
        if (running >= g_set.stage.parallelPCs) break;
        if (r.job->state != State::Waiting) continue;
        // One thing at a time per PC.
        if (std::any_of(g_rows.begin(), g_rows.end(), [&](const Row& o) { return o.job != r.job && o.job->state == State::Running && PcKey(o.job->pc) == PcKey(r.job->pc); })) continue;
        r.job->state = State::Running;
        r.lastTick = 0;
        std::thread(RunJob, r.job).detach();
        ++running;
    }
    SetThreadExecutionState(running ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
    PageBusy(pgStage, running > 0);
    const ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_rows.size(); ++i) {
        Row& r = g_rows[i];
        if (r.job->sourceRead.exchange(false)) g_recent.Add(r.job->source);
        const State s = r.job->state;
        if (s == State::Running) {
            const U64 d = r.job->done;
            if (!r.lastTick) { r.lastTick = now; r.lastDone = d; r.speed = 0; }
            else if (now - r.lastTick >= 1000) {
                const double v = d > r.lastDone ? static_cast<double>(d - r.lastDone) * 1000.0 / static_cast<double>(now - r.lastTick) : 0;
                r.speed = r.speed > 0 ? r.speed * 0.7 + v * 0.3 : v;
                r.lastTick = now;
                r.lastDone = d;
            }
        }
        if (s == State::Running || s != r.shown) ListView_RedrawItems(g_list, static_cast<int>(i), static_cast<int>(i));
        r.shown = s;
    }
    Summary();
    ShowDetails();
    UpdateButtons();
}
void AddJob(const std::shared_ptr<Job>& j) { Row r; r.job = j; g_rows.push_back(r); }
void ListChanged() {
    ListView_SetItemCountEx(g_list, static_cast<int>(g_rows.size()), LVSICF_NOSCROLL);
    InvalidateRect(g_list, nullptr, TRUE);
    Refresh();
}
bool Clash(const wstring& pc, const wstring& path) {     // already queued for the same place
    return std::any_of(g_rows.begin(), g_rows.end(), [&](const Row& r) { return Active(r.job->state) && PcKey(r.job->pc) == PcKey(pc) && Lower(RowDest(*r.job)) == Lower(path); });
}
void StartStage() {
    g_notice.clear();
    const wstring src = SourceText();
    if (src.empty()) { SetStatus(L"Choose a file or folder to copy first."); SetFocus(g_source); return; }
    const bool unc = src.compare(0, 2, L"\\\\") == 0 && src.find(L'\\', 2) != wstring::npos, drive = src.size() > 3 && iswalpha(src[0]) && src[1] == L':' && src[2] == L'\\';
    if ((!unc && !drive) || src.find_first_of(L"\"<>|*?") != wstring::npos) { SetStatus(L"The source has to be a full path, such as \\\\server\\share\\AutoCAD_2017.ZIP."); SetFocus(g_source); return; }
    vector<wstring> rejected;
    const vector<wstring> pcs = ParsePcNames(WindowText(g_pcs), &rejected);
    if (pcs.empty()) { SetStatus(rejected.empty() ? L"Type or paste at least one PC name." : L"\"" + rejected[0] + L"\" isn't a valid PC name."); SetFocus(g_pcs); return; }
    size_t skipped = 0;
    for (const wstring& pc : pcs) {
        if (Clash(pc, g_set.stage.destFolder + L"\\" + LastPart(src))) { ++skipped; continue; }
        auto j = std::make_shared<Job>();
        j->pc = pc;
        j->source = src;
        j->destFolder = g_set.stage.destFolder;
        j->verify = g_set.stage.verify;
        j->unzip = g_set.stage.unzip && EndsWith(src, L".zip");
        j->deleteZip = j->unzip && g_set.stage.deleteZip;
        j->threads = g_set.stage.filesAtOnce;
        j->keepFreeGB = g_set.stage.keepFreeGB;
        // An earlier, finished try at the same thing makes way for this one.
        g_rows.erase(std::remove_if(g_rows.begin(), g_rows.end(), [&](const Row& r) { return !Active(r.job->state) && r.job->kind == Kind::Stage && r.job->pc == pc && Lower(r.job->source) == Lower(src); }), g_rows.end());
        AddJob(j);
    }
    if (skipped) g_notice += L"   " + CountText(skipped, L"PC") + L" already in the queue.";
    if (!rejected.empty()) g_notice += L"   Skipped " + (rejected.size() == 1 ? wstring(L"an invalid name") : std::to_wstring(rejected.size()) + L" invalid names, such as") + L" \"" + rejected[0] + L"\".";
    ClearSelection(g_list);
    ListChanged();
}
void StopRows(const vector<int>& idx) {
    for (int i : idx) {
        Job& j = *g_rows[static_cast<size_t>(i)].job;
        if (!Active(j.state)) continue;
        j.stop = true;
        if (j.state == State::Waiting) { j.Step(L"Stopped before it started."); j.state = State::Stopped; }
        else j.Step(L"Stopping...");
    }
    Refresh();
}
vector<int> AllRows() { vector<int> v; for (int i = 0; i < static_cast<int>(g_rows.size()); ++i) v.push_back(i); return v; }
void QueueClean(const vector<Staged>& items) {
    if (items.empty()) return;
    wstring q = items.size() == 1 ? L"Delete this from the PC?\n\n" : L"Delete these " + std::to_wstring(items.size()) + L" items from the PCs?\n\n";
    for (size_t i = 0; i < items.size() && i < 12; ++i) q += items[i].pc + L":  " + items[i].path + L"\n";
    if (items.size() > 12) q += L"and " + std::to_wstring(items.size() - 12) + L" more\n";
    if (Ask(q + L"\nEverything in them is deleted for good, including files added since.", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    size_t skipped = 0;
    for (const Staged& s : items) {
        if (Clash(s.pc, s.path)) { ++skipped; continue; }
        auto j = std::make_shared<Job>();
        j->kind = Kind::Clean;
        j->pc = s.pc;
        j->source = s.path;
        AddJob(j);
    }
    g_notice = skipped ? L"   " + CountText(skipped, L"item") + L" still being copied, so left alone." : L"";
    ListChanged();
}

// ---- The clean-up list ----

INT_PTR CALLBACK CleanProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    static vector<Staged> items;            // only one of these can be open
    static vector<Staged>* chosen;
    HWND box = GetDlgItem(d, IDC_ITEMS);
    auto fill = [&] {
        { std::lock_guard<std::mutex> g(g_stagedLock); items = ReadStaged(); }
        SendMessageW(box, LB_RESETCONTENT, 0, 0);
        for (const Staged& s : items) SendMessageW(box, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>((s.when + L"\t" + s.pc + L"\t" + s.path).c_str()));
        SetDlgItemTextW(d, IDC_NOTE, items.empty() ? L"Nothing to clean up." : L"Everything this program has put on a PC and not removed. Use Ctrl or Shift to select several.");
    };
    auto picked = [&] {
        vector<Staged> v;
        for (size_t i = 0; i < items.size(); ++i) if (SendMessageW(box, LB_GETSEL, i, 0) > 0) v.push_back(items[i]);
        return v;
    };
    switch (m) {
    case WM_INITDIALOG: {
        chosen = reinterpret_cast<vector<Staged>*>(l);
        int stops[2] = { 75, 145 };
        SendMessageW(box, LB_SETTABSTOPS, 2, reinterpret_cast<LPARAM>(stops));
        SendMessageW(box, LB_SETHORIZONTALEXTENT, static_cast<WPARAM>(S(900)), 0);
        fill();
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, 0); return TRUE; }
        if (LOWORD(w) == IDC_ALL) { SendMessageW(box, LB_SETSEL, TRUE, -1); return TRUE; }
        if (LOWORD(w) == IDC_FORGET) {
            const vector<Staged> v = picked();
            if (!v.empty() && MessageBoxW(d, (L"Take " + CountText(v.size(), L"item") + L" off this list without deleting anything from the PCs?").c_str(), TEXT(APP_NAME), MB_YESNO | MB_ICONQUESTION) == IDYES) {
                for (const Staged& s : v) Mark(s.pc, s.path, false);
                fill();
            }
            return TRUE;
        }
        if (LOWORD(w) == IDOK) { *chosen = picked(); if (!chosen->empty()) EndDialog(d, 1); return TRUE; }
        return FALSE;
    default: return FALSE;
    }
}
void CleanUp() {
    vector<Staged> v;
    if (DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_CLEAN), g_main, CleanProc, reinterpret_cast<LPARAM>(&v)) == 1) QueueClean(v);
}
void RemoveRows(const vector<int>& sel) {
    bool kept = false;
    for (size_t k = sel.size(); k-- > 0;) {
        if (Active(g_rows[static_cast<size_t>(sel[k])].job->state)) { kept = true; continue; }
        g_rows.erase(g_rows.begin() + sel[k]);
    }
    g_notice = kept ? L"   Stop a row before removing it." : L"";
    ClearSelection(g_list);
    ListChanged();
}
void RowMenu(POINT pt) {
    vector<int> sel = SelectedRows(g_list, g_rows.size());
    if (sel.empty()) return;
    pt = MenuPoint(g_list, sel[0], pt);
    vector<std::shared_ptr<Job>> jobs;      // rows can change while the menu is open
    vector<wstring> pcs;
    for (int i : sel) {
        jobs.push_back(g_rows[static_cast<size_t>(i)].job);
        if (std::find(pcs.begin(), pcs.end(), jobs.back()->pc) == pcs.end()) pcs.push_back(jobs.back()->pc);
    }
    const bool active = std::any_of(jobs.begin(), jobs.end(), [](const std::shared_ptr<Job>& j) { return Active(j->state); });
    const bool stage = std::all_of(jobs.begin(), jobs.end(), [](const std::shared_ptr<Job>& j) { return j->kind == Kind::Stage; });
    auto on = [](bool b) { return static_cast<UINT>(b ? MF_STRING : MF_STRING | MF_GRAYED); };
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, on(!active), idmAgain, stage ? L"Check again, and copy anything missing or changed" : L"Try again");
    AppendMenuW(m, on(active), idmStop, L"Stop");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, on(jobs.size() == 1), idmOpen, L"Open the folder it went to");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, on(!active && stage), idmClean, L"Clean up: delete it from the PC...");
    AppendMenuW(m, on(!active), idmRemove, L"Remove from this list\tDel");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendPcMenu(m, pcs, pgStage);
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (PcMenuCommand(cmd, pcs)) return;
    vector<int> now;
    for (size_t i = 0; i < g_rows.size(); ++i) if (std::find(jobs.begin(), jobs.end(), g_rows[i].job) != jobs.end()) now.push_back(static_cast<int>(i));
    switch (cmd) {
    case idmAgain:
        for (int i : now) {
            Row& r = g_rows[static_cast<size_t>(i)];
            if (Active(r.job->state) || Clash(r.job->pc, RowDest(*r.job))) continue;
            auto j = std::make_shared<Job>();
            j->kind = r.job->kind; j->pc = r.job->pc; j->source = r.job->source; j->destFolder = r.job->destFolder;
            j->verify = r.job->verify; j->unzip = r.job->unzip; j->deleteZip = r.job->deleteZip; j->threads = g_set.stage.filesAtOnce; j->keepFreeGB = g_set.stage.keepFreeGB;
            r.job = j;
        }
        ListChanged();
        break;
    case idmStop: StopRows(now); break;
    case idmOpen: Launch(FromHere(jobs[0]->pc, jobs[0]->kind == Kind::Stage ? jobs[0]->destFolder : jobs[0]->source.substr(0, jobs[0]->source.rfind(L'\\')))); break;
    case idmClean: {
        vector<Staged> all, v;
        { std::lock_guard<std::mutex> g(g_stagedLock); all = ReadStaged(); }
        for (const auto& j : jobs) {
            const wstring p = RowDest(*j), folder = EndsWith(p, L".zip") ? p.substr(0, p.size() - 4) : p;
            for (const Staged& s : all) if (s.pc == PcKey(j->pc) && (Lower(s.path) == Lower(p) || Lower(s.path) == Lower(folder))) v.push_back(s);
        }
        if (v.empty()) { g_notice = L"   There's nothing on the PC that this program put there."; Summary(); }
        else QueueClean(v);
        break;
    }
    case idmRemove: RemoveRows(now); break;
    default: break;
    }
}

void Layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    const int w = rc.right, pad = S(12), gap = S(6), btn = S(30), lab = S(20), left = S(250), x2 = pad + left + pad, bottom = rc.bottom - pad, half = (left - gap) / 2;
    Placer put;
    int y = pad + lab;
    put(g_source, pad, y, left, S(320));            // with its list open
    y += S(26) + gap;
    put(g_file, pad, y, half, btn);
    put(g_folder, pad + half + gap, y, left - half - gap, btn);
    const int pcsTop = y + btn + S(12) + lab;
    y = bottom - btn;
    put(g_copy, pad, y, half, btn);
    put(g_clean, pad + half + gap, y, left - half - gap, btn);
    y -= S(14) + S(34);
    put(g_stage, pad, y, left - S(76), S(34));
    put(g_stop, pad + left - S(70), y, S(70), S(34));
    y -= S(12);
    for (HWND c : { g_deleteZip, g_unzip, g_verify }) { y -= S(24); put(c, pad, y, left, S(24)); }
    put(g_pcs, pad, pcsTop, left, y - S(10) - pcsTop);
    const int dh = std::max(S(120), (bottom - pad) * 40 / 100);
    put(g_list, x2, pad, w - x2 - pad, bottom - dh - S(8) - pad);
    put(g_details, x2, bottom - dh, w - x2 - pad, dh);
    InvalidateRect(g_wnd, nullptr, TRUE);
}
void Look(int oldDpi) {
    ScaleColumns(g_list, oldDpi);
    ThemeList(g_list);
    for (HWND c : { g_pcs, g_details }) ThemeScroll(c);
    g_recent.Look();
}
void ShowOptions() {
    SetChecked(g_verify, g_set.stage.verify);
    SetChecked(g_unzip, g_set.stage.unzip);
    SetChecked(g_deleteZip, g_set.stage.deleteZip);
    UpdateButtons();
}
void SettingsChanged() {
    ShowOptions();
    g_recent.Trim();
    InvalidateRect(g_wnd, nullptr, TRUE);           // the folder is named above the PCs
    g_notice = g_setBroken ? L"   PCToolkit.json has a mistake, so it was ignored. In paths, use \\\\ for each \\." : L"   Settings updated.";
    Refresh();
}
bool* Flag(int id) { return id == idVerify ? &g_set.stage.verify : id == idUnzip ? &g_set.stage.unzip : id == idDeleteZip ? &g_set.stage.deleteZip : nullptr; }
int Percent(const Job& j) {
    const U64 t = j.total, d = j.done;
    if (!j.known) return -1;
    return d >= t ? 100 : static_cast<int>(static_cast<double>(d) * 100.0 / static_cast<double>(t));
}
wstring CellText(const Row& r, int c) {
    Job& j = *r.job;
    const State s = j.state;
    wstring status, freeText;
    j.Read(status, freeText);
    switch (c) {
    case cPc: return j.pc;
    case cWhat: return (j.kind == Kind::Clean ? L"Clean up " : L"") + LastPart(j.source);
    case cStatus: return (s == State::Done ? L"Done. " : s == State::Warning ? L"Check. " : s == State::Failed ? L"Failed. " : L"") + status;
    case cProgress: return s == State::Running && Percent(j) >= 0 ? std::to_wstring(Percent(j)) + L"%" : L"";
    case cSpeed: {
        const U64 t = j.total, d = j.done;
        if (s != State::Running || !j.known || r.speed < 1024 || d >= t) return L"";
        return FormatSize(static_cast<U64>(r.speed)) + L"/s" + L", " + DurationText(static_cast<U64>(static_cast<double>(t - d) / r.speed));
    }
    default: return freeText;
    }
}
LRESULT ListDraw(NMLVCUSTOMDRAW* c) {
    const size_t i = c->nmcd.dwItemSpec;
    const LRESULT r = DrawListRow(c, g_rows.size(), [](size_t row, int col, bool& bold) {
        const State s = g_rows[row].job->state;
        bold = col == cPc;
        return col != cStatus || s == State::Running ? Tone::Plain : s == State::Done ? Tone::Good : s == State::Warning ? Tone::Warn : s == State::Failed ? Tone::Bad : Tone::Muted;
    });
    if (r != CDRF_NEWFONT || c->iSubItem != cProgress) return r;
    const int p = Percent(*g_rows[i].job);
    if (g_rows[i].job->state != State::Running || p < 0) return r;
    RECT x = {};                                    // a progress bar
    ListView_GetSubItemRect(g_list, static_cast<int>(i), cProgress, LVIR_BOUNDS, &x);
    const RECT track = { x.left + S(6), x.top + S(3), x.right - S(44), x.bottom - S(3) };
    Fill(c->nmcd.hdc, x, c->clrTextBk);
    Fill(c->nmcd.hdc, track, T().line);
    Fill(c->nmcd.hdc, { track.left, track.top, track.left + (track.right - track.left) * p / 100, track.bottom }, T().accent);
    DrawTextIn(c->nmcd.hdc, std::to_wstring(p) + L"%", { track.right + S(6), x.top, x.right, x.bottom }, T().text);
    return CDRF_SKIPDEFAULT;
}
void Browse(bool folder) {
    wstring p;
    if (BrowseFor(folder, folder ? L"Choose a folder to copy" : L"Choose a file to copy", L"", p)) SetWindowTextW(g_source, p.c_str());
}
void Command(int id) {
    if (bool* flag = Flag(id)) { *flag = !*flag; SaveSettings(); ShowOptions(); return; }
    switch (id) {
    case idFile: Browse(false); break;
    case idFolder: Browse(true); break;
    case idStage: StartStage(); break;
    case idStop: StopRows(AllRows()); break;
    case idCopy: { const vector<int> v = SelectedRows(g_list, g_rows.size()); g_notice = CopyText(ReportText(v.empty() ? AllRows() : v)) ? L"   Copied the report." : L"   The clipboard is busy. Try again."; Summary(); break; }
    case idClean: CleanUp(); break;
    default: break;
    }
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        g_wnd = h;
        g_source    = g_recent.Make(h, idSource);
        g_file      = MakeButton(h, L"File...", idFile);
        g_folder    = MakeButton(h, L"Folder...", idFolder);
        g_pcs       = MakeControl(h, L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL, idPcs);
        g_verify    = MakeButton(h, L"Verify every file (SHA-256)", idVerify, btCheck);
        g_unzip     = MakeButton(h, L"Unzip it on the PC", idUnzip, btCheck);
        g_deleteZip = MakeButton(h, L"Then delete the ZIP from the PC", idDeleteZip, btCheck);
        g_stage     = MakeButton(h, L"Stage  (F5)", idStage, btPrimary);
        g_stop      = MakeButton(h, L"Stop all", idStop);
        g_copy      = MakeButton(h, L"Copy report", idCopy);
        g_clean     = MakeButton(h, L"Clean up...", idClean);
        g_list      = MakeList(h, L"Queue", WS_BORDER | LVS_NOSORTHEADER, idList, kCols, cCount);
        g_details   = MakeControl(h, L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, idDetails);
        SendMessageW(g_pcs, EM_SETLIMITTEXT, 1024 * 1024, 0);
        SendMessageW(g_details, EM_SETLIMITTEXT, 0, 0);
        for (HWND e : { g_pcs, g_details }) SetUpEdit(e);
        AcceptDrops(h);
        g_page[pgStage].lastFocus = g_source;
        ShowOptions();
        Summary();
        SetTimer(h, timerRefresh, 400, nullptr);
        return 0;
    case WM_SIZE: Layout(); return 0;
    case WM_TIMER:
        if (w == timerRefresh) Refresh();
        return 0;
    case WM_DROPFILES: {
        HDROP d = reinterpret_cast<HDROP>(w);
        const UINT n = DragQueryFileW(d, 0, nullptr, 0);
        vector<wchar_t> b(static_cast<size_t>(n) + 1);
        if (n && DragQueryFileW(d, 0, b.data(), n + 1)) SetWindowTextW(g_source, b.data());
        if (DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0) > 1) { g_notice = L"   Only the first item was used. Put several files in one folder to copy them together."; Summary(); }
        DragFinish(d);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        HGDIOBJ old = SelectObject(dc, g_font);
        for (HWND c : { g_source, g_pcs }) {
            const RECT e = InParent(c);
            DrawTextIn(dc, c == g_source ? wstring(L"File or folder to copy") : L"PCs  (goes to " + g_set.stage.destFolder + L")", { e.left, e.top - S(20), e.right, e.top - S(2) }, T().text);
        }
        SelectObject(dc, old);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_NOTIFY: {
        NMHDR* n = reinterpret_cast<NMHDR*>(l);
        if (n->idFrom != idList) break;
        if (n->code == LVN_GETDISPINFOW) {
            LVITEMW& it = reinterpret_cast<NMLVDISPINFOW*>(l)->item;
            if ((it.mask & LVIF_TEXT) && it.iItem >= 0 && it.iItem < static_cast<int>(g_rows.size())) lstrcpynW(it.pszText, CellText(g_rows[static_cast<size_t>(it.iItem)], it.iSubItem).c_str(), it.cchTextMax);
            return 0;
        }
        if (n->code == NM_CUSTOMDRAW) return ListDraw(reinterpret_cast<NMLVCUSTOMDRAW*>(l));
        if (n->code == LVN_ITEMCHANGED || n->code == LVN_ODSTATECHANGED) { ShowDetails(); return 0; }
        if (n->code == LVN_KEYDOWN) {
            const WORD k = reinterpret_cast<NMLVKEYDOWN*>(l)->wVKey;
            if (k == VK_DELETE) RemoveRows(SelectedRows(g_list, g_rows.size()));
            else if (GetKeyState(VK_CONTROL) < 0 && k == 'C') Command(idCopy);
            else if (GetKeyState(VK_CONTROL) < 0 && k == 'A') ListView_SetItemState(g_list, -1, LVIS_SELECTED, LVIS_SELECTED);
            return 0;
        }
        break;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(w) == g_list) { RowMenu({ GET_X_LPARAM(l), GET_Y_LPARAM(l) }); return 0; }
        break;
    case WM_COMMAND:
        if (LOWORD(w) == idSource) {
            if (HIWORD(w) == CBN_DROPDOWN) g_recent.Fill();
            if (HIWORD(w) == CBN_EDITCHANGE && g_details) UpdateButtons();
            return 0;
        }
        if (HIWORD(w) <= 1 || (HIWORD(w) == BN_DOUBLECLICKED && Flag(LOWORD(w)))) Command(LOWORD(w));
        return 0;
    default: break;
    }
    LRESULT r = 0;
    return PageMessage(pgStage, h, m, w, l, r) ? r : DefWindowProcW(h, m, w, l);
}
HWND Create(HWND parent) {
    const wstring now = StagedFile(), before = OldFolder(L"StageAndVerify") + L"\\Staged.log";
    CopyFileW(before.c_str(), now.c_str(), TRUE);   // what the separate program staged can still be cleaned up. Never overwrites
    return MakePageWindow(parent, L"PCToolkitStage", WndProc);
}
bool Key(MSG& m) {
    if (m.message != WM_KEYDOWN || m.wParam != VK_F5) return false;
    StartStage();
    return true;
}
bool Working() { return std::any_of(g_rows.begin(), g_rows.end(), [](const Row& r) { return r.job->state == State::Running; }); }
bool CanClose() {
    if (std::none_of(g_rows.begin(), g_rows.end(), [](const Row& r) { return Active(r.job->state); })) return true;
    ShowPage(pgStage);
    return Ask(L"Copying isn't finished. Stop everything and exit?\n\nIf you stage the same thing again later, it carries on where it stopped.", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}
void Close() {
    for (Row& r : g_rows) { r.job->stop = true; if (r.job->state == State::Waiting) { r.job->state = State::Stopped; r.job->finished = true; } }
    // Give running jobs a moment to stop commands on the PCs and tidy up.
    const ULONGLONG end = GetTickCount64() + 15000;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    while (GetTickCount64() < end && std::any_of(g_rows.begin(), g_rows.end(), [](const Row& r) { return r.job->state == State::Running && !r.job->finished; })) Sleep(50);
    SetCursor(old);
}
}

const Page kStage = { L"Stage & verify", IDI_STAGE, Create, Look, SettingsChanged, Key, CanClose, Working, Close, nullptr, nullptr, wstring(), false };

void StageOpen(const wstring& source, const vector<wstring>& pcs) {
    ShowPage(pgStage);
    if (!source.empty()) SetWindowTextW(g_source, source.c_str());
    if (pcs.empty()) return;
    wstring t;
    for (const wstring& p : pcs) t += p + L"\r\n";
    SetWindowTextW(g_pcs, t.c_str());
}
