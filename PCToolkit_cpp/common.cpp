// common.cpp - The one copy of everything the pages share. See common.h.

#include "common.h"
#include <bcrypt.h>

#include <iphlpapi.h>
#include <icmpapi.h>
#include <lm.h>

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------

wstring Lower(wstring s) {
    if (!s.empty()) CharLowerBuffW(&s[0], static_cast<DWORD>(s.size()));
    return s;
}
wstring Upper(wstring s) {
    if (!s.empty()) CharUpperBuffW(&s[0], static_cast<DWORD>(s.size()));
    return s;
}
wstring Trim(const wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}
std::string ToUtf8(const wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string r(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &r[0], n, nullptr, nullptr);
    return r;
}
wstring FromUtf8(const std::string& s) {
    if (s.empty()) return wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    wstring r(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &r[0], n);
    return r;
}
wstring LogText(const std::string& s) {
    if (s.empty()) return wstring();
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), static_cast<int>(s.size()), nullptr, 0)) return FromUtf8(s);
    int n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    wstring r(static_cast<size_t>(n), L'\0');
    if (n) MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), &r[0], n);
    return r;
}
bool EndsWith(const wstring& s, const wchar_t* lowerCaseEnd) {
    const wstring e = lowerCaseEnd;
    return s.size() > e.size() && Lower(s.substr(s.size() - e.size())) == e;
}

wstring TimeText(const SYSTEMTIME& t) {
    wchar_t b[32];
    swprintf(b, 32, L"%04d-%02d-%02d %02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    return b;
}
wstring FileTimeText(U64 fileTime) {
    if (!fileTime) return wstring();
    const FILETIME f = { static_cast<DWORD>(fileTime), static_cast<DWORD>(fileTime >> 32) };
    SYSTEMTIME utc, local;
    if (!FileTimeToSystemTime(&f, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return wstring();
    return TimeText(local);
}
wstring CountText(size_t n, const wchar_t* one) { return std::to_wstring(n) + L" " + one + (n == 1 ? L"" : L"s"); }
wstring DurationText(U64 sec) {
    if (sec < 60) return std::to_wstring(sec) + L" sec";
    if (sec < 3600) return std::to_wstring(sec / 60) + L" min " + std::to_wstring(sec % 60) + L" sec";
    return std::to_wstring(sec / 3600) + L" h " + std::to_wstring(sec / 60 % 60) + L" min";
}
wstring GbText(U64 bytes) {
    wchar_t b[32];
    double gb = static_cast<double>(bytes) / 1073741824.0;
    swprintf(b, 32, gb < 10 ? L"%.1f GB" : L"%.0f GB", gb);
    return b;
}

const wchar_t* const kUnitNames[4] = { L"Auto", L"KB", L"MB", L"GB" };
static wstring Separator(LCTYPE which) {
    wchar_t b[8] = L"";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, which, b, 8);
    return b;
}
wstring FormatCount(U64 v) {
    static const wstring thousand = Separator(LOCALE_STHOUSAND);
    const wstring digits = std::to_wstring(v);
    wstring out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out += thousand;
        out += digits[i];
    }
    return out;
}
wstring FormatDecimal(double v) {                   // one decimal place
    static const wstring decimal = Separator(LOCALE_SDECIMAL);
    const U64 tenths = static_cast<U64>(v * 10.0 + 0.5);
    return FormatCount(tenths / 10) + decimal + std::to_wstring(tenths % 10);
}
wstring FormatSize(U64 bytes, int units) {
    static const wchar_t* const kNames[] = { L"KB", L"MB", L"GB", L"TB", L"PB" };
    if (units == U_AUTO) {
        if (bytes < 1024) return FormatCount(bytes) + L" bytes";
        double v = static_cast<double>(bytes) / 1024.0;
        int i = 0;
        // 1023.95 would round up to "1,024.0", so move to the next unit first.
        while (v >= 1023.95 && i < 4) { v /= 1024.0; ++i; }
        return FormatDecimal(v) + L" " + kNames[i];
    }
    double div = units == U_KB ? 1024.0 : units == U_MB ? 1048576.0 : 1073741824.0;
    return FormatDecimal(static_cast<double>(bytes) / div) + L" " + kUnitNames[units];
}

wstring ErrorText(HRESULT hr) {
    DWORD e = static_cast<DWORD>(hr);
    switch (e) {
    case 0x80070005: case 0x80041003: case 5: return L"Access denied. Run this under your admin account.";
    case 0x800706BA: case 1722: return L"RPC is unavailable (usually a firewall).";
    case 0x8004100E: return L"The WMI namespace is missing.";
    case 0x80070574: case 1396: case 0x80090322:
        return L"The PC that answered isn't the one you named (likely stale DNS).";
    case 0x80041013: case 0x80041014: case 0x80080005: return L"WMI on that PC isn't working properly.";
    case 0x80040154: return L"WMI isn't available.";
    case 53: case 67: return L"The network path wasn't found.";
    case 1326: case 0x8007052E: return L"Sign-in failed for this account.";
    case 1311: return L"No domain controller could be reached to sign in.";
    default: break;
    }
    wchar_t buf[300] = L"", code[24];
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, buf, 300, nullptr);
    if (hr < 0) swprintf(code, 24, L"0x%08lX", static_cast<unsigned long>(e));
    else swprintf(code, 24, L"%lu", static_cast<unsigned long>(e));
    wstring t = Trim(buf);
    return t.empty() ? L"Error " + wstring(code) : t + L" (" + code + L")";
}
wstring LastError() { return ErrorText(static_cast<HRESULT>(GetLastError())); }

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

wstring Long(const wstring& p) {
    if (p.compare(0, 4, L"\\\\?\\") == 0) return p;
    if (p.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + p.substr(2);
    return p.size() > 2 && p[1] == L':' ? L"\\\\?\\" + p : p;
}
wstring PsQuote(const wstring& s) {
    wstring r = L"'";
    for (wchar_t c : s) { r += c; if (c == L'\'' || (c >= 0x2018 && c <= 0x201B)) r += c; }      // PowerShell also takes curly quotes as quotes
    return r + L"'";
}
wstring LastPart(const wstring& p) { return p.substr(p.find_last_of(L"\\/") + 1); }
DWORD Attributes(const wstring& p) { return GetFileAttributesW(Long(p).c_str()); }
Sha256::Sha256() {
    static BCRYPT_ALG_HANDLE alg = [] { BCRYPT_ALG_HANDLE a = nullptr; BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0); return a; }();
    ok_ = alg && BCRYPT_SUCCESS(BCryptCreateHash(alg, &h_, nullptr, 0, nullptr, 0, 0));
}
Sha256::~Sha256() { if (h_) BCryptDestroyHash(h_); }
void Sha256::Add(const void* p, size_t n) { if (ok_ && n) ok_ = BCRYPT_SUCCESS(BCryptHashData(h_, static_cast<PUCHAR>(const_cast<void*>(p)), static_cast<ULONG>(n), 0)); }
wstring Sha256::Done() {
    unsigned char d[32];
    if (!ok_ || !BCRYPT_SUCCESS(BCryptFinishHash(h_, d, sizeof d, 0))) return wstring();
    wstring r;
    wchar_t b[4];
    for (unsigned char c : d) { swprintf(b, 4, L"%02x", static_cast<unsigned>(c)); r += b; }
    return r;
}
bool OnNetwork(const wstring& p) {
    if (_wcsnicmp(p.c_str(), L"\\\\?\\UNC\\", 8) == 0) return true;
    if (p.compare(0, 2, L"\\\\") == 0) return p.size() > 2 && p[2] != L'?' && p[2] != L'.';
    if (p.size() < 2 || p[1] != L':') return false;
    const wchar_t root[] = { p[0], L':', L'\\', 0 };
    return GetDriveTypeW(root) == DRIVE_REMOTE;
}
bool Exists(const wstring& p) { return Attributes(p) != INVALID_FILE_ATTRIBUTES; }
bool FileExists(const wstring& p) { const DWORD a = Attributes(p); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
FILETIME FileTimeOf(const wstring& f) {
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    if (!GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &a)) return FILETIME{};
    return a.ftLastWriteTime;
}
DWORD ReadRange(const wstring& path, U64 from, size_t most, std::string& out, BY_HANDLE_FILE_INFORMATION* info) {
    out.clear();
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD e = 0;
    LARGE_INTEGER size = {}, at = {};
    if ((info && !GetFileInformationByHandle(f, info)) || !GetFileSizeEx(f, &size)) e = GetLastError();
    at.QuadPart = static_cast<LONGLONG>(from);
    if (!e && most && from < static_cast<U64>(size.QuadPart)) {
        out.reserve(static_cast<size_t>(std::min<U64>(most, static_cast<U64>(size.QuadPart) - from)));
        if (!SetFilePointerEx(f, at, nullptr, FILE_BEGIN)) e = GetLastError();
        vector<char> buf(256 * 1024);
        DWORD got = 0;
        while (!e && out.size() < most) {
            if (!ReadFile(f, buf.data(), static_cast<DWORD>(std::min(buf.size(), most - out.size())), &got, nullptr)) { e = GetLastError(); break; }
            if (!got) break;
            out.append(buf.data(), got);
        }
    }
    CloseHandle(f);
    return e;
}
DWORD ReadTail(const wstring& path, size_t most, std::string& out, long long* size, long long from) {
    BY_HANDLE_FILE_INFORMATION i = {};
    const DWORD e = ReadRange(path, 0, 0, out, &i);
    if (e) return e;
    const long long n = static_cast<long long>(static_cast<U64>(i.nFileSizeHigh) << 32 | i.nFileSizeLow);
    if (size) *size = n;
    if (from > n) from = 0;                         // the file was started over
    return ReadRange(path, static_cast<U64>(std::max(std::max(from, 0LL), n - static_cast<long long>(most))), most, out);
}
bool ReadText(const wstring& path, wstring& out) {
    std::string s;
    if (ReadRange(path, 0, 32u * 1024 * 1024, s) != 0) return false;
    if (s.compare(0, 2, "\xFF\xFE") == 0) {         // UTF-16 LE
        out.clear();
        for (size_t i = 2; i + 1 < s.size(); i += 2) out += static_cast<wchar_t>(static_cast<unsigned char>(s[i]) | (static_cast<unsigned char>(s[i + 1]) << 8));
        return true;
    }
    if (s.compare(0, 3, "\xEF\xBB\xBF") == 0) s.erase(0, 3);
    out = LogText(s);
    return true;
}
bool WriteAll(HANDLE h, const std::string& s) {
    for (size_t at = 0; at < s.size();) {
        DWORD put = 0;
        if (!WriteFile(h, s.data() + at, static_cast<DWORD>(std::min<size_t>(s.size() - at, 1u << 20)), &put, nullptr) || !put) return false;
        at += put;
    }
    return true;
}
bool WriteText(const wstring& path, const wstring& text, DWORD how, bool bom) {
    HANDLE f = CreateFileW(path.c_str(), how == OPEN_ALWAYS ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, how, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const bool ok = WriteAll(f, (bom ? "\xEF\xBB\xBF" : "") + ToUtf8(text));
    const DWORD e = GetLastError();
    CloseHandle(f);
    if (!ok) SetLastError(e);
    return ok;
}
wstring ShortId() {
    GUID g = {};
    wchar_t b[16];
    if (FAILED(CoCreateGuid(&g))) g.Data1 = GetTickCount();
    swprintf(b, 16, L"%08lx", static_cast<unsigned long>(g.Data1));
    return b;
}

// ---------------------------------------------------------------------------
// PC names
// ---------------------------------------------------------------------------

// Letters, digits, dash, underscore, dot. Nothing else is accepted, so a name is
// always safe to use in a path, a query or a command line.
bool ValidPcName(const wstring& s) {
    if (s.empty() || s.size() > 253 || s[0] == L'-' || s[0] == L'.') return false;
    for (wchar_t c : s)
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'-' || c == L'_' || c == L'.')) return false;
    return true;
}
vector<wstring> ParsePcNames(const wstring& text, vector<wstring>* rejected) {
    vector<wstring> out;
    wstring cur;
    auto flush = [&] {
        while (!cur.empty() && cur[0] == L'\\') cur.erase(0, 1);
        while (!cur.empty() && cur.back() == L'.') cur.pop_back();
        if (cur.empty()) return;
        if (ValidPcName(cur)) {
            wstring n = Upper(cur);
            if (std::find(out.begin(), out.end(), n) == out.end()) out.push_back(n);
        } else if (rejected) rejected->push_back(cur);
        cur.clear();
    };
    for (wchar_t c : text) {
        if (iswspace(c) || c == L',' || c == L';' || c == 0xFEFF || c == 0xA0 || c == L'"') flush();
        else cur += c;
    }
    flush();
    return out;
}
wstring CleanPcName(const wstring& typed) {
    wstring n = Trim(typed);
    while (!n.empty() && (n[0] == L'\\' || n[0] == L'/')) n.erase(0, 1);
    while (!n.empty() && (n.back() == L'\\' || n.back() == L'/' || n.back() == L'.')) n.pop_back();
    return Upper(n);
}
bool IsIpAddress(const wstring& s) {
    IN_ADDR a;
    return InetPtonW(AF_INET, s.c_str(), &a) == 1;
}
bool NoNameCheck(const wstring& s) { return IsIpAddress(s) || Upper(s) == L"LOCALHOST"; }
wstring ShortName(const wstring& s) {
    if (IsIpAddress(s)) return s;
    return s.substr(0, s.find(L'.'));
}
// NetBIOS names stop at 15 characters, so that is all we can compare safely.
bool SamePc(const wstring& a, const wstring& b) {
    return Upper(ShortName(a)).substr(0, 15) == Upper(ShortName(b)).substr(0, 15);
}
bool IsThisPc(const wstring& pc) {
    wchar_t n[256] = L"";
    DWORD c = 256;
    GetComputerNameW(n, &c);
    return Upper(pc) == L"LOCALHOST" || (!IsIpAddress(pc) && SamePc(pc, n));
}
wstring FromHere(const wstring& pc, const wstring& path) {
    if (IsThisPc(pc) || path.size() < 3 || path[1] != L':') return path;
    return L"\\\\" + pc + L"\\" + path[0] + L"$" + path.substr(2);
}
wstring RealName(const wstring& pc) {
    const wstring host = L"\\\\" + pc;
    vector<wchar_t> buf(host.c_str(), host.c_str() + host.size() + 1);
    LPBYTE info = nullptr;
    if (NetWkstaGetInfo(buf.data(), 100, &info) != NERR_Success || !info) return wstring();
    const wstring name = reinterpret_cast<WKSTA_INFO_100*>(info)->wki100_computername;
    NetApiBufferFree(info);
    return name;
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

Settings g_set;
bool g_setMerged = false;
bool g_setBroken = false;
static FILETIME g_setTime = {};

// Parses one flat JSON object into key -> value text. Returns false on a syntax error.
bool ParseFlatJson(const wstring& s, std::map<wstring, wstring>& out) {
    size_t i = 0;
    auto ws = [&] { while (i < s.size() && iswspace(s[i])) ++i; };
    auto str = [&](wstring& r) -> bool {
        if (i >= s.size() || s[i] != L'"') return false;
        for (++i; i < s.size(); ++i) {
            if (s[i] == L'"') { ++i; return true; }
            if (s[i] != L'\\') { r += s[i]; continue; }
            if (++i >= s.size()) return false;
            switch (s[i]) {
            case L'n': r += L'\n'; break;
            case L't': r += L'\t'; break;
            case L'r': r += L'\r'; break;
            case L'b': case L'f': break;
            case L'"': case L'\\': case L'/': r += s[i]; break;
            case L'u':
                if (i + 4 >= s.size()) return false;
                r += static_cast<wchar_t>(wcstoul(s.substr(i + 1, 4).c_str(), nullptr, 16));
                i += 4;
                break;
            default: return false;                  // e.g. a single \ in a path
            }
        }
        return false;
    };
    ws();
    if (i >= s.size() || s[i++] != L'{') return false;
    ws();
    if (i < s.size() && s[i] == L'}') return true;
    for (;;) {
        wstring k, v;
        ws();
        if (!str(k)) return false;
        ws();
        if (i >= s.size() || s[i++] != L':') return false;
        ws();
        if (i < s.size() && s[i] == L'"') { if (!str(v)) return false; }
        else if (i < s.size() && s[i] == L'[') {                 // a list of numbers, kept as text
            const size_t e = s.find(L']', i);
            if (e == wstring::npos || s.find_first_of(L"{\"", i) < e) return false;
            v = s.substr(i + 1, e - i - 1);
            i = e + 1;
        } else {
            while (i < s.size() && s[i] != L',' && s[i] != L'}' && !iswspace(s[i])) v += s[i++];
            if (v.empty() || v[0] == L'{') return false;
        }
        out[k] = v;
        ws();
        if (i >= s.size()) return false;
        if (s[i] == L'}') return true;
        if (s[i++] != L',') return false;
    }
}
wstring JsonEscape(const wstring& s) {
    wstring r;
    for (wchar_t c : s) {
        if (c == L'"' || c == L'\\') { r += L'\\'; r += c; }
        else if (c >= 32) r += c;
    }
    return r;
}

static wstring ProfileFolder() {
    wchar_t b[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", b, MAX_PATH);
    return n == 0 || n >= MAX_PATH ? wstring(L".") : wstring(b);
}
wstring DataFolder() {
    static const wstring d = [] { const wstring f = ProfileFolder() + L"\\PCToolkit"; CreateDirectoryW(f.c_str(), nullptr); return f; }();
    return d;
}
wstring SettingsFile() { return DataFolder() + L"\\PCToolkit.json"; }
wstring OldFolder(const wchar_t* tool) { return ProfileFolder() + L"\\" + tool; }

// A folder of its own on a local drive: not a drive root, and not one of Windows' own folders.
bool GoodDestFolder(const wstring& p, bool setting) {
    if (p.size() < 4 || !iswalpha(p[0]) || p[1] != L':' || p[2] != L'\\' || p.back() == L'\\' || p.back() == L'.' || p.back() == L' ') return false;
    if (p.find_first_of(setting ? L"\"<>|*?/%!&^" : L"\"<>|*?/") != wstring::npos || p.find(L':', 2) != wstring::npos || p.find(L"\\\\") != wstring::npos || p.find(L"..") != wstring::npos) return false;
    const wstring l = Lower(p.substr(3)), top = l.substr(0, l.find(L'\\'));
    if (top == L"windows") return false;
    for (const wchar_t* no : { L"users", L"program files", L"program files (x86)", L"programdata" }) if (l == no) return false;
    return true;
}

// Every setting, in the order it is written. 'from' and 'old' say where the separate
// program that this page used to be kept it, so the first run can bring it over.
namespace {
enum Kind { kBool, kInt, kText, kList };
enum Old { fromNone, fromReady, fromStage, fromDoctor, fromLogs, fromFolders, fromInspector, fromCount };
const wchar_t* const kOldName[fromCount] = { nullptr, L"PCReadyCheck", L"StageAndVerify", L"MECMClientDoctor", L"CMLogView", L"FolderSize", L"PackageInspector" };
struct Field { const wchar_t* key; Kind kind; void* p; int lo, hi; Old from; const wchar_t* old; };

vector<Field> Fields(Settings& s) {
    return {
        { L"width",                     kInt,  &s.width, 600, 10000, fromNone, nullptr },
        { L"height",                    kInt,  &s.height, 400, 10000, fromNone, nullptr },
        { L"left",                      kInt,  &s.left, kNoPlace, 100000, fromNone, nullptr },
        { L"top",                       kInt,  &s.top, kNoPlace, 100000, fromNone, nullptr },
        { L"maximized",                 kBool, &s.maximized, 0, 0, fromNone, nullptr },
        { L"page",                      kInt,  &s.page, 0, pgCount - 1, fromNone, nullptr },
        { L"remoteControlViewer",       kText, &s.remoteControlViewer, 0, 0, fromReady, L"remoteControlViewer" },
        { L"psexecPath",                kText, &s.psexecPath, 0, 0, fromDoctor, L"psexecPath" },
        { L"ready.watchOffline",        kBool, &s.ready.watchOffline, 0, 0, fromReady, L"watchOffline" },
        { L"ready.watchMinutes",        kInt,  &s.ready.watchMinutes, 1, 1440, fromReady, L"watchMinutes" },
        { L"ready.minFreeGB",           kInt,  &s.ready.minFreeGB, 0, 100000, fromReady, L"minFreeGB" },
        { L"ready.maxUptimeDays",       kInt,  &s.ready.maxUptimeDays, 1, 10000, fromReady, L"maxUptimeDays" },
        { L"ready.parallelChecks",      kInt,  &s.ready.parallelChecks, 1, 64, fromReady, L"parallelChecks" },
        { L"stage.destFolder",          kText, &s.stage.destFolder, 0, 0, fromStage, L"destFolder" },
        { L"stage.verify",              kBool, &s.stage.verify, 0, 0, fromStage, L"verify" },
        { L"stage.unzip",               kBool, &s.stage.unzip, 0, 0, fromStage, L"unzip" },
        { L"stage.deleteZip",           kBool, &s.stage.deleteZip, 0, 0, fromStage, L"deleteZip" },
        { L"stage.parallelPCs",         kInt,  &s.stage.parallelPCs, 1, 32, fromStage, L"parallelPCs" },
        { L"stage.filesAtOnce",         kInt,  &s.stage.filesAtOnce, 1, 64, fromStage, L"filesAtOnce" },
        { L"stage.limitMBps",           kInt,  &s.stage.limitMBps, 0, 100000, fromStage, L"limitMBps" },
        { L"stage.keepFreeGB",          kInt,  &s.stage.keepFreeGB, 0, 100000, fromStage, L"keepFreeGB" },
        { L"stage.recentCount",         kInt,  &s.stage.recentCount, 0, 50, fromNone, nullptr },
        { L"stage.recentSources",       kText, &s.stage.recentSources, 0, 0, fromNone, nullptr },
        { L"doctor.reinstallCommand",   kText, &s.doctor.reinstallCommand, 0, 0, fromDoctor, L"reinstallCommand" },
        { L"doctor.minFreeGB",          kInt,  &s.doctor.minFreeGB, 0, 100000, fromDoctor, L"minFreeGB" },
        { L"doctor.logDays",            kInt,  &s.doctor.logDays, 1, 90, fromDoctor, L"logDays" },
        { L"logs.tail",                 kBool, &s.logs.tail, 0, 0, fromLogs, L"tail" },
        { L"logs.utcTimes",             kBool, &s.logs.utcTimes, 0, 0, fromLogs, L"utcTimes" },
        { L"logs.tintKeywordRows",      kBool, &s.logs.tintKeywordRows, 0, 0, fromLogs, L"tintKeywordRows" },
        { L"logs.remoteComputer",       kText, &s.logs.remoteComputer, 0, 0, fromLogs, L"remoteComputer" },
        { L"logs.detailPaneHeight",     kInt,  &s.logs.detailPaneHeight, 0, 5000, fromLogs, L"detailPaneHeight" },
        { L"logs.columnWidths",         kList, &s.logs.columnWidths, 0, 5000, fromLogs, L"columnWidths" },
        { L"logs.columnOrder",          kList, &s.logs.columnOrder, 0, 100, fromLogs, L"columnOrder" },
        { L"folders.showFilesRow",      kBool, &s.folders.showFilesRow, 0, 0, fromFolders, L"showFilesRow" },
        { L"folders.recentCount",       kInt,  &s.folders.recentCount, 0, 50, fromNone, nullptr },
        { L"folders.recentFolders",     kText, &s.folders.recentFolders, 0, 0, fromNone, nullptr },
        { L"folders.lastPath",          kText, &s.folders.lastPath, 0, 0, fromFolders, L"lastPath" },
        { L"media.sortBy",              kInt,  &s.media.sortBy, 0, 1, fromNone, nullptr },
        { L"media.sortDown",            kBool, &s.media.sortDown, 0, 0, fromNone, nullptr },
        { L"inspect.fullPath",          kBool, &s.inspect.fullPath, 0, 0, fromInspector, L"fullPathInCommands" },
        { L"inspect.lastFolder",        kText, &s.inspect.lastFolder, 0, 0, fromInspector, L"lastFolder" },
    };
}
void Take(const Field& f, const wstring& v) {
    const bool number = !v.empty() && v.find_first_of(L"0123456789") <= (v[0] == L'-' ? 1u : 0u);
    switch (f.kind) {
    case kBool: if (v == L"true" || v == L"false") *static_cast<bool*>(f.p) = v == L"true"; break;
    case kInt:  if (number) *static_cast<int*>(f.p) = std::min(f.hi, std::max(f.lo, _wtoi(v.c_str()))); break;
    case kText: *static_cast<wstring*>(f.p) = Trim(v); break;
    case kList: {
        vector<int> n;
        for (size_t i = 0; i < v.size(); i = std::min(v.find(L',', i), v.size() - 1) + 1) n.push_back(std::min(f.hi, std::max(f.lo, _wtoi(v.c_str() + i))));
        *static_cast<vector<int>*>(f.p) = n;
        break;
    }
    }
}
void TakeUnits(const wstring& v, Settings& s) { for (int i = 0; i < 4; ++i) if (Lower(v) == Lower(kUnitNames[i])) s.folders.units = i; }
bool TidyDest(Settings& s) {
    wstring& d = s.stage.destFolder;
    while (d.size() > 3 && d.back() == L'\\') d.pop_back();
    return GoodDestFolder(d);
}
bool Apply(const wstring& json, Settings& s) {
    std::map<wstring, wstring> m;
    if (!ParseFlatJson(json, m)) return false;
    if (m.count(L"theme")) s.dark = Lower(m[L"theme"]) != L"light";
    if (m.count(L"folders.units")) TakeUnits(m[L"folders.units"], s);
    for (const Field& f : Fields(s)) { const auto it = m.find(f.key); if (it != m.end()) Take(f, it->second); }
    return TidyDest(s);
}
// First run: start from what the separate programs were set to. Their files are only read.
bool BringOver(Settings& s) {
    std::map<wstring, wstring> m[fromCount];
    bool any = false;
    for (int i = 1; i < fromCount; ++i) {
        wstring t;
        const wstring file = OldFolder(kOldName[i]) + L"\\" + kOldName[i] + L".json";
        if (!ReadText(file, t) || !ParseFlatJson(t, m[i])) m[i].clear();
        any = any || !m[i].empty();
    }
    DWORD light = 1, cb = sizeof light;             // with nothing to go by, follow the Windows app theme
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &cb);
    s.dark = light == 0;
    if (m[fromLogs].count(L"darkTheme")) s.dark = m[fromLogs][L"darkTheme"] == L"true";
    for (int i : { fromFolders, fromDoctor, fromStage, fromReady }) if (m[i].count(L"theme")) s.dark = Lower(m[i][L"theme"]) != L"light";
    if (m[fromLogs][L"version"] != L"2") for (const wchar_t* k : { L"detailPaneHeight", L"columnWidths" }) m[fromLogs].erase(k);     // plain pixels, not 96-DPI units
    if (m[fromFolders].count(L"units")) TakeUnits(m[fromFolders][L"units"], s);
    for (const Field& f : Fields(s)) if (f.from) { const auto it = m[f.from].find(f.old); if (it != m[f.from].end()) Take(f, it->second); }
    if (!TidyDest(s)) s.stage.destFolder = L"C:\\TEMP";
    return any;
}
}

// What the file held when this program last read or wrote it. Tells who changed a setting since.
static Settings g_onDisk;
static wstring ValueText(const Field& f) {
    wstring v;
    switch (f.kind) {
    case kBool: return *static_cast<bool*>(f.p) ? L"true" : L"false";
    case kInt:  return std::to_wstring(*static_cast<int*>(f.p));
    case kText: return L"\"" + JsonEscape(*static_cast<wstring*>(f.p)) + L"\"";
    case kList: for (int n : *static_cast<vector<int>*>(f.p)) v += (v.empty() ? L"" : L", ") + std::to_wstring(n); return L"[" + v + L"]";
    }
    return v;
}
static void CopyValue(const Field& to, const Field& from) {
    switch (to.kind) {
    case kBool: *static_cast<bool*>(to.p) = *static_cast<bool*>(from.p); break;
    case kInt:  *static_cast<int*>(to.p) = *static_cast<int*>(from.p); break;
    case kText: *static_cast<wstring*>(to.p) = *static_cast<wstring*>(from.p); break;
    case kList: *static_cast<vector<int>*>(to.p) = *static_cast<vector<int>*>(from.p); break;
    }
}
static bool WriteSettings() {
    wstring j = wstring(L"{\r\n  \"theme\": \"") + (g_set.dark ? L"dark" : L"light") + L"\"";
    for (const Field& f : Fields(g_set))
        if (f.kind != kInt || *static_cast<int*>(f.p) != kNoPlace) j += wstring(L",\r\n  \"") + f.key + L"\": " + ValueText(f);
    j += wstring(L",\r\n  \"folders.units\": \"") + kUnitNames[g_set.folders.units] + L"\"\r\n}\r\n";
    const wstring f = SettingsFile(), tmp = f + L".tmp";
    const bool ok = WriteText(tmp, j, CREATE_ALWAYS) && MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING);
    const DWORD e = GetLastError();
    if (ok) { g_setTime = FileTimeOf(f); g_onDisk = g_set; }
    else SetLastError(e);
    return ok;
}
// The file was changed by someone else: Notepad, or a second copy of this program. Takes over every
// setting that was changed there and not here. False if the file can't be read or has a mistake,
// which may only mean that it is half written.
static bool MergeEdits() {
    wstring j;
    Settings file;
    if (!Exists(SettingsFile())) return true;
    const FILETIME t = FileTimeOf(SettingsFile());
    if (!ReadText(SettingsFile(), j) || !Apply(j, file)) { SetLastError(ERROR_INVALID_DATA); return false; }
    const vector<Field> mine = Fields(g_set), was = Fields(g_onDisk), now = Fields(file);
    for (size_t i = 0; i < mine.size(); ++i)
        if (ValueText(mine[i]) == ValueText(was[i]) && ValueText(now[i]) != ValueText(was[i])) { CopyValue(mine[i], now[i]); g_setMerged = true; }
    if (g_set.dark == g_onDisk.dark && file.dark != g_onDisk.dark) { g_set.dark = file.dark; g_setMerged = true; }
    if (g_set.folders.units == g_onDisk.folders.units && file.folders.units != g_onDisk.folders.units) { g_set.folders.units = file.folders.units; g_setMerged = true; }
    g_setTime = t;
    if (g_setMerged) SettingsMerged();
    return true;
}
bool SaveSettings() {
    if (g_setBroken || (SettingsEdited() && !MergeEdits())) return false;
    return WriteSettings();
}
bool ReplaceSettings() {
    const bool was = g_setBroken;
    if (was && !CopyFileW(SettingsFile().c_str(), (DataFolder() + L"\\PCToolkit-old.json").c_str(), FALSE)) return false;
    g_setBroken = false;
    const bool ok = WriteSettings();
    if (!ok) g_setBroken = was;
    return ok;
}
SettingRef FindSetting(Settings& s, const wchar_t* key) {
    for (const Field& f : Fields(s)) if (lstrcmpW(f.key, key) == 0) return { f.p, f.lo, f.hi };
    return { nullptr, 0, 0 };
}
bool LoadSettings() {
    const wstring f = SettingsFile();
    if (!Exists(f)) {
        const bool any = BringOver(g_set);
        g_setBroken = false;
        WriteSettings();
        return any;
    }
    g_setTime = FileTimeOf(f);
    Settings s;
    wstring j;
    g_setBroken = !ReadText(f, j) || !Apply(j, s);
    if (!g_setBroken) g_set = g_onDisk = s;
    return false;
}
void ReloadSettings() {
    const Settings was = g_set;
    LoadSettings();
    g_set.left = was.left; g_set.top = was.top; g_set.width = was.width; g_set.height = was.height; g_set.maximized = was.maximized; g_set.page = was.page;
}
bool SettingsEdited() {
    const FILETIME t = FileTimeOf(SettingsFile());
    return CompareFileTime(&t, &g_setTime) != 0;
}

// ---------------------------------------------------------------------------
// WMI
// ---------------------------------------------------------------------------

wstring Variant::Text() const {
    switch (v.vt) {
    case VT_BSTR: return v.bstrVal ? wstring(v.bstrVal) : wstring();
    case VT_BOOL: return v.boolVal ? L"true" : L"false";
    case VT_I4:   return std::to_wstring(v.lVal);
    case VT_UI4:  return std::to_wstring(v.ulVal);
    case VT_I2:   return std::to_wstring(v.iVal);
    case VT_UI1:  return std::to_wstring(v.bVal);
    default:      return wstring();
    }
}
static void Blanket(IUnknown* p) {
    CoSetProxyBlanket(p, RPC_C_AUTHN_DEFAULT, RPC_C_AUTHZ_DEFAULT, COLE_DEFAULT_PRINCIPAL,
                      RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_DEFAULT);
}
HRESULT Wmi::Connect(const wstring& pc, const wchar_t* ns) {
    Com<IWbemLocator> loc;
    HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, reinterpret_cast<void**>(loc.Put()));
    if (FAILED(hr)) return hr;
    hr = loc->ConnectServer(Bstr(L"\\\\" + pc + L"\\" + ns), nullptr, nullptr, nullptr, WBEM_FLAG_CONNECT_USE_MAX_WAIT, nullptr, nullptr, svc_.Put());
    if (SUCCEEDED(hr)) Blanket(svc_.Get());
    return hr;
}
HRESULT Wmi::Query(const wchar_t* wql, const vector<const wchar_t*>& props, vector<WmiRow>& rows) {
    Com<IEnumWbemClassObject> en;
    HRESULT hr = svc_->ExecQuery(Bstr(L"WQL"), Bstr(wql), WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, en.Put());
    if (FAILED(hr)) return hr;
    Blanket(en.Get());
    for (;;) {
        Com<IWbemClassObject> obj;
        ULONG got = 0;
        hr = en->Next(20000, 1, obj.Put(), &got);
        if (FAILED(hr)) return hr;
        if (hr == WBEM_S_TIMEDOUT) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (got == 0) return S_OK;
        WmiRow r;
        for (const wchar_t* p : props) {
            Variant v;
            r.push_back(SUCCEEDED(obj->Get(p, 0, &v.v, nullptr, nullptr)) ? v.Text() : wstring());
        }
        rows.push_back(r);
    }
}
HRESULT Wmi::Call(const wchar_t* cls, const wstring& path, const wchar_t* method, const std::function<void(IWbemClassObject*)>& fill, Com<IWbemClassObject>& out) {
    Com<IWbemClassObject>& def = defs_[wstring(cls) + L"." + method];
    HRESULT hr;
    if (fill && !def) {
        Com<IWbemClassObject> c;
        hr = svc_->GetObject(Bstr(cls), 0, nullptr, c.Put(), nullptr);
        if (FAILED(hr)) return hr;
        hr = c->GetMethod(method, 0, def.Put(), nullptr);
        if (FAILED(hr)) return hr;
    }
    Com<IWbemClassObject> in;
    if (def) {
        hr = def->SpawnInstance(0, in.Put());
        if (FAILED(hr)) return hr;
        fill(in.Get());
    }
    return svc_->ExecMethod(Bstr(path), Bstr(method), 0, nullptr, in.Get(), out.Put(), nullptr);
}
wstring PropText(IWbemClassObject* o, const wchar_t* name) {
    Variant v;
    return o && SUCCEEDED(o->Get(name, 0, &v.v, nullptr, nullptr)) ? v.Text() : wstring();
}
void PutText(IWbemClassObject* in, const wchar_t* name, const wstring& value) {
    Bstr b(value);
    VARIANT v;
    v.vt = VT_BSTR;
    v.bstrVal = b;
    in->Put(name, 0, &v, 0);
}
static long long Seconds(const FILETIME& t) { return static_cast<long long>((static_cast<U64>(t.dwHighDateTime) << 32 | t.dwLowDateTime) / 10000000ull); }
long long NowSeconds() {
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    return Seconds(t);
}
long long WmiSeconds(const wstring& s) {
    if (s.size() < 23) return 0;
    auto n = [&](size_t at, size_t len) { return static_cast<WORD>(_wtoi(s.substr(at, len).c_str())); };
    SYSTEMTIME t = {};
    t.wYear = n(0, 4); t.wMonth = n(4, 2); t.wDay = n(6, 2);
    t.wHour = n(8, 2); t.wMinute = n(10, 2); t.wSecond = n(12, 2);
    FILETIME ft;
    if (!SystemTimeToFileTime(&t, &ft)) return 0;
    const long long v = Seconds(ft);
    int off = _wtoi(s.substr(22, 3).c_str());
    return s[21] == L'-' ? v + off * 60LL : v - off * 60LL;
}
bool StartOnPc(Wmi& w, const wstring& command, wstring& pid, wstring& problem) {
    Com<IWbemClassObject> out;
    const HRESULT hr = w.Call(L"Win32_Process", L"Win32_Process", L"Create", [&](IWbemClassObject* in) { PutText(in, L"CommandLine", command); }, out);
    if (FAILED(hr) || !out) { problem = FAILED(hr) ? ErrorText(hr) : wstring(L"The PC didn't answer."); return false; }
    const wstring code = PropText(out.Get(), L"ReturnValue");
    pid = PropText(out.Get(), L"ProcessId");
    if (code == L"0") return true;
    problem = code == L"2" ? L"Access denied. Security software may be blocking commands sent through WMI."
        : code == L"9" ? L"The program wasn't found on the PC." : L"Windows on the PC refused to start it (code " + code + L").";
    return false;
}
wstring TempFileOnPc() { return L"C:\\Windows\\Temp\\PCToolkit-" + ShortId() + ShortId() + L".txt"; }

// ---------------------------------------------------------------------------
// Registry on another PC
// ---------------------------------------------------------------------------

DWORD WmiReg::Keys(Hive h, const wstring& path, vector<wstring>& out) {
    Com<IWbemClassObject> r;
    DWORD e = Run(L"EnumKey", h, path, nullptr, r);
    if (e == 0) Strings(r, L"sNames", &out);
    return e;
}
DWORD WmiReg::Text(Hive h, const wstring& path, const wchar_t* value, wstring& out) {
    Com<IWbemClassObject> r;
    DWORD e = Run(L"GetStringValue", h, path, value, r);
    if (e != 0 && e != ERROR_FILE_NOT_FOUND && e != kLost) e = Run(L"GetExpandedStringValue", h, path, value, r);      // REG_EXPAND_SZ
    if (e == 0) { Variant v; if (SUCCEEDED(r->Get(L"sValue", 0, &v.v, nullptr, nullptr))) out = v.Text(); }
    return e;
}
DWORD WmiReg::Number(Hive h, const wstring& path, const wchar_t* value, DWORD& out) {
    Com<IWbemClassObject> r;
    DWORD e = Run(L"GetDWORDValue", h, path, value, r);
    if (e == 0) { Variant v; if (SUCCEEDED(r->Get(L"uValue", 0, &v.v, nullptr, nullptr))) out = static_cast<DWORD>(v.v.lVal); }
    return e;
}
DWORD WmiReg::MultiCount(Hive h, const wstring& path, const wchar_t* value, size_t& count) {
    Com<IWbemClassObject> r;
    DWORD e = Run(L"GetMultiStringValue", h, path, value, r);
    if (e == 0) count = Strings(r, L"sValue", nullptr);
    return e;
}
DWORD WmiReg::Run(const wchar_t* method, Hive h, const wstring& path, const wchar_t* value, Com<IWbemClassObject>& out) {
    HRESULT hr = w_.Call(L"StdRegProv", L"StdRegProv", method, [&](IWbemClassObject* in) {
        VARIANT v;
        v.vt = VT_I4;
        v.lVal = static_cast<LONG>(h);
        in->Put(L"hDefKey", 0, &v, 0);
        Bstr p(path);
        v.vt = VT_BSTR;
        v.bstrVal = p;
        in->Put(L"sSubKeyName", 0, &v, 0);
        if (value) {
            Bstr n(value);
            v.bstrVal = n;
            in->Put(L"sValueName", 0, &v, 0);
        }
    }, out);
    if (FAILED(hr)) return kLost;
    if (!out) return ERROR_INVALID_DATA;
    Variant rv;
    hr = out->Get(L"ReturnValue", 0, &rv.v, nullptr, nullptr);
    if (FAILED(hr)) return static_cast<DWORD>(hr);
    DWORD e = static_cast<DWORD>(rv.v.lVal);
    return e == 1 ? static_cast<DWORD>(ERROR_FILE_NOT_FOUND) : e;     // StdRegProv says 1 for a missing value
}
size_t WmiReg::Strings(Com<IWbemClassObject>& r, const wchar_t* prop, vector<wstring>* out) {
    Variant v;
    if (FAILED(r->Get(prop, 0, &v.v, nullptr, nullptr)) || v.v.vt != (VT_ARRAY | VT_BSTR) || !v.v.parray) return 0;
    LONG lo = 0, hi = -1;
    SafeArrayGetLBound(v.v.parray, 1, &lo);
    SafeArrayGetUBound(v.v.parray, 1, &hi);
    size_t n = 0;
    for (LONG i = lo; i <= hi; ++i) {
        BSTR b = nullptr;
        if (FAILED(SafeArrayGetElement(v.v.parray, &i, &b))) continue;
        if (b && *b) { ++n; if (out) out->push_back(b); }
        SysFreeString(b);
    }
    return n;
}
RemoteReg::~RemoteReg() { for (HKEY k : root_) if (k) RegCloseKey(k); }
DWORD RemoteReg::Connect(const wstring& pc) {
    LONG e = RegConnectRegistryW((L"\\\\" + pc).c_str(), HKEY_LOCAL_MACHINE, &root_[0]);
    if (e == 0) RegConnectRegistryW((L"\\\\" + pc).c_str(), HKEY_USERS, &root_[1]);
    return static_cast<DWORD>(e);
}
DWORD RemoteReg::Keys(Hive h, const wstring& path, vector<wstring>& out) {
    HKEY k = nullptr;
    DWORD e = Open(h, path, k);
    if (e) return e;
    for (DWORD i = 0;; ++i) {
        wchar_t n[256];
        DWORD c = 256;
        LONG r = RegEnumKeyExW(k, i, n, &c, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r) { e = static_cast<DWORD>(r); break; }
        out.push_back(n);
    }
    RegCloseKey(k);
    return e;
}
DWORD RemoteReg::Text(Hive h, const wstring& path, const wchar_t* value, wstring& out) {
    vector<wchar_t> b;
    DWORD type = 0, e = Raw(h, path, value, type, b);
    if (e == 0 && (type == REG_SZ || type == REG_EXPAND_SZ)) out = b.data();
    return e;
}
DWORD RemoteReg::Number(Hive h, const wstring& path, const wchar_t* value, DWORD& out) {
    vector<wchar_t> b;
    DWORD type = 0, e = Raw(h, path, value, type, b);
    if (e == 0 && type == REG_DWORD) memcpy(&out, b.data(), sizeof out);
    return e;
}
DWORD RemoteReg::MultiCount(Hive h, const wstring& path, const wchar_t* value, size_t& count) {
    vector<wchar_t> b;
    DWORD type = 0, e = Raw(h, path, value, type, b);
    bool word = false;
    count = 0;
    if (e == 0) for (wchar_t c : b) { if (c && !word) { ++count; word = true; } else if (!c) word = false; }
    return e;
}
DWORD RemoteReg::Open(Hive h, const wstring& path, HKEY& k) {
    HKEY r = root_[h == hUsers ? 1 : 0];
    if (!r) return ERROR_INVALID_HANDLE;
    return static_cast<DWORD>(RegOpenKeyExW(r, path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k));
}
DWORD RemoteReg::Raw(Hive h, const wstring& path, const wchar_t* value, DWORD& type, vector<wchar_t>& b) {
    HKEY k = nullptr;
    DWORD e = Open(h, path, k);
    if (e) return e;
    DWORD cb = 0;
    e = static_cast<DWORD>(RegQueryValueExW(k, value, nullptr, &type, nullptr, &cb));
    if (e == 0) {
        b.assign(cb / sizeof(wchar_t) + 4, L'\0');
        e = static_cast<DWORD>(RegQueryValueExW(k, value, nullptr, &type, reinterpret_cast<LPBYTE>(b.data()), &cb));
    }
    RegCloseKey(k);
    return e;
}
bool ConnectionLost(DWORD e) {
    switch (e) {
    case kLost: case ERROR_BAD_NETPATH: case ERROR_UNEXP_NET_ERR: case ERROR_NETNAME_DELETED: case ERROR_BROKEN_PIPE: case ERROR_SEM_TIMEOUT:
    case ERROR_NO_DATA: case ERROR_PIPE_NOT_CONNECTED: case RPC_S_SERVER_UNAVAILABLE: case RPC_S_SERVER_TOO_BUSY: case RPC_S_CALL_FAILED: case RPC_S_CALL_FAILED_DNE:
        return true;
    default: return false;
    }
}
bool Missing(DWORD e) { return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND; }

// ---------------------------------------------------------------------------
// Looking at a PC
// ---------------------------------------------------------------------------

static wstring AddressText(const sockaddr* sa) {
    wchar_t b[64] = L"";
    if (sa->sa_family == AF_INET) InetNtopW(AF_INET, const_cast<IN_ADDR*>(&reinterpret_cast<const sockaddr_in*>(sa)->sin_addr), b, 64);
    else if (sa->sa_family == AF_INET6) InetNtopW(AF_INET6, const_cast<IN6_ADDR*>(&reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr), b, 64);
    return b;
}
static int PingMs(const sockaddr_in& a) {
    HANDLE h = IcmpCreateFile();
    if (h == INVALID_HANDLE_VALUE) return -1;
    char data[] = "PCToolkit";
    vector<char> buf(sizeof(ICMP_ECHO_REPLY) + sizeof data + 64);
    int ms = -1;
    for (int i = 0; i < 2 && ms < 0; ++i) {
        DWORD n = IcmpSendEcho(h, a.sin_addr.s_addr, data, sizeof data, nullptr, buf.data(), static_cast<DWORD>(buf.size()), 1000);
        const ICMP_ECHO_REPLY* r = reinterpret_cast<const ICMP_ECHO_REPLY*>(buf.data());
        if (n && r->Status == IP_SUCCESS) ms = static_cast<int>(r->RoundTripTime);
    }
    IcmpCloseHandle(h);
    return ms;
}
// Tries both ports at once. 'alive' is also set when the PC actively refuses a port.
static void ProbePorts(const sockaddr* sa, int len, bool& p445, bool& p135, bool& alive) {
    const u_short port[2] = { 445, 135 };
    bool open[2] = { false, false };
    SOCKET s[2] = { INVALID_SOCKET, INVALID_SOCKET };
    for (int i = 0; i < 2; ++i) {
        sockaddr_storage a = {};
        memcpy(&a, sa, static_cast<size_t>(len));
        if (a.ss_family == AF_INET) reinterpret_cast<sockaddr_in*>(&a)->sin_port = htons(port[i]);
        else reinterpret_cast<sockaddr_in6*>(&a)->sin6_port = htons(port[i]);
        s[i] = socket(a.ss_family, SOCK_STREAM, IPPROTO_TCP);
        if (s[i] == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s[i], FIONBIO, &nb);
        if (connect(s[i], reinterpret_cast<sockaddr*>(&a), len) == 0) { open[i] = true; closesocket(s[i]); s[i] = INVALID_SOCKET; }
    }
    ULONGLONG end = GetTickCount64() + 3000;
    while (s[0] != INVALID_SOCKET || s[1] != INVALID_SOCKET) {
        ULONGLONG now = GetTickCount64();
        if (now >= end) break;
        fd_set w, x;
        FD_ZERO(&w);
        FD_ZERO(&x);
        for (SOCKET k : s) if (k != INVALID_SOCKET) { FD_SET(k, &w); FD_SET(k, &x); }
        timeval tv = { static_cast<long>((end - now) / 1000), static_cast<long>((end - now) % 1000 * 1000) };
        if (select(0, nullptr, &w, &x, &tv) <= 0) break;
        for (int i = 0; i < 2; ++i) {
            if (s[i] == INVALID_SOCKET || !(FD_ISSET(s[i], &w) || FD_ISSET(s[i], &x))) continue;
            int err = 0, cb = sizeof err;
            getsockopt(s[i], SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &cb);
            if (FD_ISSET(s[i], &w) && err == 0) open[i] = true;
            else if (err == WSAECONNREFUSED) alive = true;
            closesocket(s[i]);
            s[i] = INVALID_SOCKET;
        }
    }
    for (SOCKET k : s) if (k != INVALID_SOCKET) closesocket(k);
    p445 = open[0];
    p135 = open[1];
    if (open[0] || open[1]) alive = true;
}
void CheckNetwork(Net& f) {
    ADDRINFOW hint = {}, *list = nullptr;
    hint.ai_family = AF_UNSPEC;
    hint.ai_socktype = SOCK_STREAM;
    int e = GetAddrInfoW(f.pc.c_str(), nullptr, &hint, &list);
    if (e != 0 || !list) { f.dnsError = e == WSAHOST_NOT_FOUND || e == WSANO_DATA ? L"no record found" : ErrorText(e); return; }
    f.resolved = true;
    vector<ADDRINFOW*> v4first;
    for (int pass = 0; pass < 2; ++pass)
        for (ADDRINFOW* p = list; p; p = p->ai_next)
            if ((p->ai_family == AF_INET) == (pass == 0) && (p->ai_family == AF_INET || p->ai_family == AF_INET6)) {
                wstring t = AddressText(p->ai_addr);
                if (std::find(f.ips.begin(), f.ips.end(), t) == f.ips.end()) { f.ips.push_back(t); v4first.push_back(p); }
            }
    const ADDRINFOW* used = v4first.empty() ? nullptr : v4first[0];
    for (size_t i = 0; i < v4first.size() && i < 4 && !f.online; ++i) {
        const ADDRINFOW* p = v4first[i];
        if (p->ai_family == AF_INET) f.pingMs = PingMs(*reinterpret_cast<sockaddr_in*>(p->ai_addr));
        bool alive = f.pingMs >= 0;
        ProbePorts(p->ai_addr, static_cast<int>(p->ai_addrlen), f.port445, f.port135, alive);
        if (alive) { f.online = true; f.ip = AddressText(p->ai_addr); used = p; }
    }
    if (used) {
        wchar_t host[NI_MAXHOST] = L"";
        if (GetNameInfoW(used->ai_addr, static_cast<socklen_t>(used->ai_addrlen), host, NI_MAXHOST, nullptr, 0, NI_NAMEREQD) == 0) f.reverseName = host;
    }
    FreeAddrInfoW(list);
}

SC_HANDLE OpenServices(const wstring& pc) {
    return OpenSCManagerW(IsThisPc(pc) ? nullptr : (L"\\\\" + pc).c_str(), nullptr, SC_MANAGER_CONNECT);
}
Service ReadService(SC_HANDLE scm, const wchar_t* name) {
    Service r;
    SC_HANDLE s = OpenServiceW(scm, name, SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
    if (!s && GetLastError() == ERROR_ACCESS_DENIED) s = OpenServiceW(scm, name, SERVICE_QUERY_STATUS);
    if (!s) { if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) r.state = Svc::Missing; return r; }
    SERVICE_STATUS st = {};
    if (QueryServiceStatus(s, &st)) r.state = st.dwCurrentState == SERVICE_RUNNING ? Svc::Running : Svc::Stopped;
    vector<BYTE> buf(8192);
    DWORD need = 0;
    QUERY_SERVICE_CONFIGW* c = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buf.data());
    if (QueryServiceConfigW(s, c, static_cast<DWORD>(buf.size()), &need)) r.disabled = c->dwStartType == SERVICE_DISABLED;
    CloseServiceHandle(s);
    return r;
}

wstring FileVersion(const wstring& path, DWORD* build) {
    DWORD z = 0, n = GetFileVersionInfoSizeW(path.c_str(), &z);
    if (!n) return wstring();
    vector<char> b(n);
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT cb = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, n, b.data()) || !VerQueryValueW(b.data(), L"\\", reinterpret_cast<void**>(&fi), &cb) || !fi) return wstring();
    if (build) *build = HIWORD(fi->dwFileVersionLS);
    wchar_t t[64];
    swprintf(t, 64, L"%u.%02u.%04u.%04u", static_cast<unsigned>(HIWORD(fi->dwFileVersionMS)), static_cast<unsigned>(LOWORD(fi->dwFileVersionMS)),
             static_cast<unsigned>(HIWORD(fi->dwFileVersionLS)), static_cast<unsigned>(LOWORD(fi->dwFileVersionLS)));
    return t;
}
static wstring DescribeWindows(DWORD build, const wstring& ubr, const wstring& release, const wstring& edition, const wstring& product, bool server) {
    if (!build) return wstring();
    wstring s = server && !product.empty() ? product : build >= 22000 ? L"11" : build >= 10240 ? L"10" : product;    // ProductName still says 10 on 11
    if (!server && !edition.empty()) s += L" " + edition;
    if (!release.empty()) s += L" " + release;
    return s + L" (" + std::to_wstring(build) + (ubr.empty() ? L"" : L"." + ubr) + L")";
}
wstring ReadWindows(RegSource& reg) {
    const wstring cv = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    wstring build, release, edition, product, type;
    DWORD ubr = 0;
    if (reg.Text(hMachine, cv, L"CurrentBuildNumber", build) != 0) return wstring();
    const bool haveUbr = reg.Number(hMachine, cv, L"UBR", ubr) == 0;
    reg.Text(hMachine, cv, L"DisplayVersion", release);
    if (release.empty()) reg.Text(hMachine, cv, L"ReleaseId", release);
    reg.Text(hMachine, cv, L"EditionID", edition);
    reg.Text(hMachine, cv, L"ProductName", product);
    reg.Text(hMachine, cv, L"InstallationType", type);
    return DescribeWindows(wcstoul(build.c_str(), nullptr, 10), haveUbr ? std::to_wstring(ubr) : L"", release, edition, product, Lower(type).find(L"server") != wstring::npos);
}
void ReadClient(RegSource& reg, wstring& version, wstring& site) {
    const wstring sms = L"SOFTWARE\\Microsoft\\SMS\\Mobile Client";
    reg.Text(hMachine, sms, L"SmsClientVersion", version);
    if (version.empty()) reg.Text(hMachine, sms, L"ProductVersion", version);
    reg.Text(hMachine, sms, L"AssignedSiteCode", site);
    site = Trim(site);
}
Tri PendingRestart(RegSource& reg, wstring& why) {
    const wstring win = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion", control = L"SYSTEM\\CurrentControlSet\\Control\\";
    vector<wstring> none;
    bool yes = false, maybe = false, unknown = false;
    auto because = [&](const wstring& t) { why += (why.empty() ? L"" : L", ") + t; };
    auto key = [&](const wstring& p, const wchar_t* reason) {
        const DWORD e = reg.Keys(hMachine, p, none);
        if (e == 0) { yes = true; because(reason); }
        else if (!Missing(e)) unknown = true;
    };
    key(win + L"\\Component Based Servicing\\RebootPending", L"Windows servicing");
    key(win + L"\\WindowsUpdate\\Auto Update\\RebootRequired", L"Windows Update");
    wstring now, next;
    if (reg.Text(hMachine, control + L"ComputerName\\ActiveComputerName", L"ComputerName", now) == 0 &&
        reg.Text(hMachine, control + L"ComputerName\\ComputerName", L"ComputerName", next) == 0 && Upper(now) != Upper(next)) { yes = true; because(L"computer rename to " + next); }
    size_t renames = 0;
    const DWORD e = reg.MultiCount(hMachine, control + L"Session Manager", L"PendingFileRenameOperations", renames);
    if (e == 0 && renames) { maybe = true; because(L"files waiting to be replaced"); }
    else if (e != 0 && !Missing(e)) unknown = true;
    return yes ? Tri::Yes : maybe ? Tri::Maybe : unknown ? Tri::Unknown : Tri::No;
}
