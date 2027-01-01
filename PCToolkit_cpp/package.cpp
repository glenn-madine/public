// package.cpp - Reading MSI and EXE installers, comparing them, and snapshots of this PC.

#include "package.h"
#include <bcrypt.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include <msi.h>
#include <msiquery.h>
#include <taskschd.h>

#include <exception>
#include <iterator>
#include <unordered_set>
#include <utility>

#ifdef _MSC_VER
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "msi.lib")
#endif

namespace pkg {

static const wchar_t kPatch[]  = L"This is a patch (.msp). Package Inspector reads .msi and .exe files.";
static const wchar_t kUninst[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";

// ---------------------------------------------------------------------------
// String helpers
// ---------------------------------------------------------------------------

bool ContainsNoCase(const wstring& text, const wstring& what) {
    return what.empty() || Lower(text).find(Lower(what)) != wstring::npos;
}

static bool StartsWithNoCase(const wstring& text, const wstring& what) {
    return text.size() >= what.size() &&
           CompareStringOrdinal(text.c_str(), static_cast<int>(what.size()),
                                what.c_str(), static_cast<int>(what.size()), TRUE) == CSTR_EQUAL;
}

wstring ReplaceAll(wstring s, const wstring& from, const wstring& to) {
    for (size_t p = 0; (p = s.find(from, p)) != wstring::npos; p += to.size())
        s.replace(p, from.size(), to);
    return s;
}

wstring OneLine(wstring s) {
    for (auto& c : s) if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
    return Trim(s);
}

// A name that is safe to use in a log file or folder name.
wstring SafeName(const wstring& s) {
    wstring out;
    for (wchar_t c : s) {
        if (iswalnum(c) || c == L'.' || c == L'-') out += c;
        else if (!out.empty() && out.back() != L'_') out += L'_';
    }
    while (!out.empty() && (out.back() == L'_' || out.back() == L'.')) out.pop_back();
    return out.empty() ? L"Package" : out;
}

// "Name 1.2.3", without repeating a version that is already in the name.
wstring NameAndVersion(const wstring& name, const wstring& version) {
    return version.empty() || name.find(version) != wstring::npos ? name : name + L" " + version;
}

// True when PowerShell's [version] type can parse the string (2 to 4 numbers).
static bool IsDotNetVersion(const wstring& v) {
    int parts = 1, digits = 0;
    for (wchar_t c : v) {
        if (c == L'.') { if (!digits) return false; ++parts; digits = 0; }
        else if (c >= L'0' && c <= L'9') { if (++digits > 9) return false; }
        else return false;
    }
    return digits > 0 && parts >= 2 && parts <= 4;
}

// Exactly {8-4-4-4-12}. Codes go into command lines, so anything else is rejected.
static bool IsGuid(const wstring& s) {
    if (s.size() != 38 || s[0] != L'{' || s[37] != L'}') return false;
    for (size_t i = 1; i < 37; ++i) {
        const bool dash = i == 9 || i == 14 || i == 19 || i == 24;
        if (dash ? s[i] != L'-' : !((s[i] >= L'0' && s[i] <= L'9') || (s[i] >= L'A' && s[i] <= L'F') || (s[i] >= L'a' && s[i] <= L'f'))) return false;
    }
    return true;
}

// Tidies the version text found in EXE files so it matches what installers usually
// register: "2, 5, 0, 1" -> 2.5.0.1, "2.5.0+3fa9c1d" -> 2.5.0, "2.5.0.0" -> 2.5.0.
static wstring CleanExeVersion(const wstring& raw) {
    wstring v = ReplaceAll(ReplaceAll(Trim(raw), L", ", L"."), L",", L".");
    wstring head = v.substr(0, v.find_first_of(L"+ ("));
    if (!IsDotNetVersion(head)) return Trim(raw);
    if (std::count(head.begin(), head.end(), L'.') == 3 && EndsWith(head, L".0")) head.resize(head.size() - 2);
    return head;
}

// True when two versions agree on every part that both of them have.
static bool SameVersion(const wstring& a, const wstring& b) {
    if (a == b) return true;
    if (!IsDotNetVersion(a) || !IsDotNetVersion(b)) return false;
    const wchar_t* x = a.c_str();
    const wchar_t* y = b.c_str();
    for (;;) {
        wchar_t* ex = nullptr;
        wchar_t* ey = nullptr;
        if (wcstoul(x, &ex, 10) != wcstoul(y, &ey, 10)) return false;
        if (!*ex || !*ey) return true;
        x = ex + 1;
        y = ey + 1;
    }
}

static wstring SizeText(U64 n) {
    wchar_t buf[64];
    if (n >= 1024ull * 1024 * 1024) swprintf_s(buf, L"%.2f GB", static_cast<double>(n) / (1024.0 * 1024 * 1024));
    else if (n >= 1024 * 1024)      swprintf_s(buf, L"%.1f MB", static_cast<double>(n) / (1024.0 * 1024));
    else                            swprintf_s(buf, L"%.1f KB", static_cast<double>(n) / 1024.0);
    return wstring(buf) + L" (" + FormatCount(n) + L" bytes)";
}

static U64 HashBytes(const void* data, size_t n, U64 h = 14695981039346656037ull) {     // FNV-1a
    const BYTE* p = static_cast<const BYTE*>(data);
    while (n--) h = (h ^ *p++) * 1099511628211ull;
    return h;
}

static void AddSection(vector<Field>& v, const wchar_t* title) {
    Field f; f.name = title; f.section = true; v.push_back(f);
}

static void AddField(vector<Field>& v, const wchar_t* name, const wstring& value) {
    Field f; f.name = name; f.value = value.empty() ? L"-" : OneLine(value); v.push_back(f);
}

// ---------------------------------------------------------------------------
// File facts shared by MSI and EXE: size, SHA-256, signature
// ---------------------------------------------------------------------------

struct FileFacts {
    bool              ok = false;
    U64         size = 0;
    wstring           modified;
    wstring           sha256;
    vector<BYTE>      head;             // first 16 MB, used for installer detection
};

static bool ReadFacts(const wstring& path, const CancelFlag& cancel, FileFacts& facts, wstring& error) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"Windows could not open the file. " + LastError();
        return false;
    }

    LARGE_INTEGER size = {};
    GetFileSizeEx(f, &size);
    facts.size = static_cast<U64>(size.QuadPart);

    FILETIME ft = {};
    if (GetFileTime(f, nullptr, nullptr, &ft)) facts.modified = FileTimeText((static_cast<U64>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);

    Sha256 sha;
    const size_t kHead = 16u * 1024 * 1024;
    vector<BYTE> buf(1024 * 1024);
    bool ok = true;
    for (;;) {
        if (cancel && *cancel) { ok = false; break; }
        DWORD got = 0;
        if (!ReadFile(f, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
            error = L"Windows could not read the file. " + LastError();
            ok = false;
            break;
        }
        if (!got) break;
        sha.Add(buf.data(), got);
        if (facts.head.size() < kHead) {
            size_t n = std::min<size_t>(got, kHead - facts.head.size());
            facts.head.insert(facts.head.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n));
        }
    }

    if (ok) facts.sha256 = Upper(sha.Done());
    CloseHandle(f);
    facts.ok = ok;
    return ok;
}

struct Signature { wstring status, signer; bool trusted = false, present = false; };

static Signature CheckSignature(const wstring& path) {
    WINTRUST_FILE_INFO file = {};
    file.cbStruct = sizeof file;
    file.pcwszFilePath = path.c_str();

    WINTRUST_DATA data = {};
    data.cbStruct = sizeof data;
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;    // stay off the network

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    HWND none = static_cast<HWND>(INVALID_HANDLE_VALUE);
    LONG rc = WinVerifyTrust(none, &action, &data);

    Signature sig;
    if (data.hWVTStateData) {
        CRYPT_PROVIDER_DATA* prov = WTHelperProvDataFromStateData(data.hWVTStateData);
        CRYPT_PROVIDER_SGNR* signer = prov ? WTHelperGetProvSignerFromChain(prov, 0, FALSE, 0) : nullptr;
        if (signer && signer->csCertChain && signer->pasCertChain && signer->pasCertChain[0].pCert) {
            wchar_t name[512] = L"";
            CertGetNameStringW(signer->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr,
                               name, static_cast<DWORD>(sizeof name / sizeof name[0]));
            sig.signer = name;
        }
    }
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(none, &action, &data);

    switch (static_cast<DWORD>(rc)) {
    case 0:                                          sig.status = L"Valid"; sig.trusted = sig.present = true; break;
    case static_cast<DWORD>(TRUST_E_NOSIGNATURE):
    case static_cast<DWORD>(TRUST_E_SUBJECT_FORM_UNKNOWN):
    case static_cast<DWORD>(TRUST_E_PROVIDER_UNKNOWN): sig.status = L"Not signed"; break;
    case static_cast<DWORD>(TRUST_E_BAD_DIGEST):     sig.status = L"Invalid: the file was changed after signing"; sig.present = true; break;
    case static_cast<DWORD>(CERT_E_EXPIRED):         sig.status = L"Signed, but the certificate has expired"; sig.present = true; break;
    case static_cast<DWORD>(CERT_E_UNTRUSTEDROOT):
    case static_cast<DWORD>(CERT_E_CHAINING):        sig.status = L"Signed, but not trusted on this PC"; sig.present = true; break;
    default: {
        wchar_t buf[64];
        swprintf_s(buf, L"Could not be verified (0x%08lX)", static_cast<unsigned long>(rc));
        sig.status = buf;
        sig.present = !sig.signer.empty();
        break;
    }
    }
    return sig;
}

static void AddFileSection(Package& p, const FileFacts& facts, const Signature& sig) {
    AddSection(p.summary, L"File");
    AddField(p.summary, L"Path", p.path);
    AddField(p.summary, L"Size", SizeText(facts.size));
    AddField(p.summary, L"Modified", facts.modified);
    AddField(p.summary, L"SHA-256", facts.sha256);
    AddField(p.summary, L"Signature", sig.status);
    if (!sig.signer.empty()) AddField(p.summary, L"Signed by", sig.signer);

    if (sig.present && !sig.trusted) p.notes.push_back(L"Signature problem: " + sig.status + L".");
    if (sig.status == L"Not signed") p.notes.push_back(L"The package is not signed. AppLocker or WDAC publisher rules will not cover it.");
    if (GetFileAttributesW((p.path + L":Zone.Identifier").c_str()) != INVALID_FILE_ATTRIBUTES)
        p.notes.push_back(L"The file is marked as downloaded from the internet. Unblock it before copying it to your source share, or users may see a security prompt.");
}

// ---------------------------------------------------------------------------
// Change lists: shared by transforms, package comparison and snapshots
// ---------------------------------------------------------------------------

static void AddChange(vector<Change>& v, char type, const wstring& item, const wstring& before, const wstring& after) {
    Change c;
    c.type = type;
    c.item = OneLine(item);
    c.before = OneLine(before);
    c.after = OneLine(after);
    v.push_back(std::move(c));
}

static void AddGroup(ChangeSet& set, const wstring& title, vector<Change>& rows) {
    if (rows.empty()) return;
    Change head;
    head.type = 's';
    head.item = title + L" (" + FormatCount(rows.size()) + L")";
    set.rows.push_back(head);
    set.total += rows.size();
    std::move(rows.begin(), rows.end(), std::back_inserter(set.rows));
    rows.clear();
}

const wchar_t* ChangeName(char type) {
    return type == '+' ? L"Added" : type == '-' ? L"Removed" : type == '~' ? L"Changed" : L"";
}

wstring ChangeText(const ChangeSet& set) {
    wstring r = set.title + L"\r\n";
    if (!set.error.empty()) return r + L"\r\nERROR: " + set.error + L"\r\n";
    if (!set.note.empty()) r += set.note + L"\r\n";
    r += FormatCount(set.total) + L" difference" + (set.total == 1 ? L"" : L"s") + L"\r\n";
    for (const Change& c : set.rows) {
        if (c.type == 's') { r += L"\r\n[" + c.item + L"]\r\n"; continue; }
        r += wstring(L"  ") + static_cast<wchar_t>(c.type) + L" " + c.item;
        if (c.type == '~' && c.before.empty()) r += L"  =  " + c.after;
        else if (c.type == '~') r += L"\r\n        was: " + c.before + L"\r\n        now: " + c.after;
        else if (c.type == '+' && !c.after.empty()) r += L"  =  " + c.after;
        else if (c.type == '-' && !c.before.empty()) r += L"  =  " + c.before;
        r += L"\r\n";
    }
    return r;
}

wstring ChangeCsv(const ChangeSet& set) {
    // Excel runs cells that start with these characters as formulas, so mark them as text.
    auto cell = [](const wstring& s) {
        const bool formula = !s.empty() && wcschr(L"=+-@", s[0]);
        return (formula ? L"\"'" : L"\"") + ReplaceAll(s, L"\"", L"\"\"") + L"\"";
    };
    wstring r = L"Section,Change,Item,Before,After\r\n", section;
    for (const Change& c : set.rows) {
        if (c.type == 's') { section = c.item.substr(0, c.item.rfind(L" (")); continue; }
        r += cell(section) + L"," + ChangeName(c.type) + L"," + cell(c.item) + L"," + cell(c.before) + L"," + cell(c.after) + L"\r\n";
    }
    return r;
}

// ---------------------------------------------------------------------------
// Programs already installed on this PC
// ---------------------------------------------------------------------------

static wstring RegString(HKEY key, const wchar_t* value) {
    DWORD bytes = 0;
    if (RegGetValueW(key, nullptr, value, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS || !bytes) return L"";
    wstring s(bytes / sizeof(wchar_t) + 1, L'\0');
    bytes = static_cast<DWORD>(s.size() * sizeof(wchar_t));
    if (RegGetValueW(key, nullptr, value, RRF_RT_REG_SZ, nullptr, &s[0], &bytes) != ERROR_SUCCESS) return L"";
    s.resize(wcslen(s.c_str()));
    return s;
}

static vector<InstalledApp> ListInstalled() {
    struct Root { HKEY hive; REGSAM view; bool wow32, perUser; };
    const Root roots[] = {
        { HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, false, false },
        { HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, true,  false },
        { HKEY_CURRENT_USER,  0,               false, true  },
    };
    vector<InstalledApp> out;
    for (const Root& r : roots) {
        HKEY root;
        if (RegOpenKeyExW(r.hive, kUninst, 0, KEY_READ | r.view, &root) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; ++i) {
            wchar_t name[256];
            DWORD len = 256;
            if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            HKEY sub;
            if (RegOpenKeyExW(root, name, 0, KEY_READ | r.view, &sub) != ERROR_SUCCESS) continue;
            InstalledApp a;
            a.key = name;
            a.name = RegString(sub, L"DisplayName");
            a.version = RegString(sub, L"DisplayVersion");
            a.uninstall = RegString(sub, L"UninstallString");
            a.quiet = RegString(sub, L"QuietUninstallString");
            a.wow32 = r.wow32;
            a.perUser = r.perUser;
            RegCloseKey(sub);
            if (!a.name.empty()) out.push_back(a);
        }
        RegCloseKey(root);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Detection scripts. SCCM treats "exit 0 with output" as installed and
// "exit 0 with no output" as not installed.
// ---------------------------------------------------------------------------

static wstring ScriptPaths(bool perUser) {
    if (perUser)
        return L"$roots = @('HKCU:\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall')\r\n";
    return L"$roots = @(\r\n"
           L"    'HKLM:\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall',\r\n"
           L"    'HKLM:\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall'\r\n)\r\n";
}

static wstring ScriptVersionTest(const wstring& version, const wchar_t* indent) {
    wstring in = indent;
    if (IsDotNetVersion(version))
        return in + L"$found = $null\r\n" +
               in + L"if ([version]::TryParse([string]$app.DisplayVersion, [ref]$found) -and $found -ge $wanted) {\r\n" +
               in + L"    Write-Output \"Installed: $($app.DisplayName) $found\"\r\n" +
               in + L"    exit 0\r\n" + in + L"}\r\n";
    if (!version.empty())
        return in + L"if ($app.DisplayVersion -eq $wanted) {\r\n" +
               in + L"    Write-Output \"Installed: $($app.DisplayName) $($app.DisplayVersion)\"\r\n" +
               in + L"    exit 0\r\n" + in + L"}\r\n";
    return in + L"Write-Output \"Installed: $($app.DisplayName)\"\r\n" + in + L"exit 0\r\n";
}

static wstring ScriptWanted(const wstring& version) {
    if (version.empty()) return L"";
    return (IsDotNetVersion(version) ? L"$wanted = [version]" : L"$wanted = ") + PsQuote(OneLine(version)) + L"\r\n";
}

static wstring ScriptByKey(const wstring& title, const wstring& key, const wstring& version, bool perUser) {
    return L"# Detection script: " + OneLine(title) + L"\r\n"
           L"$key    = " + PsQuote(OneLine(key)) + L"\r\n" + ScriptWanted(version) + ScriptPaths(perUser) +
           L"\r\nforeach ($root in $roots) {\r\n"
           L"    $app = Get-ItemProperty -LiteralPath \"$root\\$key\" -ErrorAction SilentlyContinue\r\n"
           L"    if (-not $app) { continue }\r\n" +
           ScriptVersionTest(version, L"    ") +
           L"}\r\nexit 0\r\n";
}

static wstring ScriptByName(const wstring& title, const wstring& name, const wstring& version) {
    return L"# Detection script: " + OneLine(title) + L"\r\n"
           L"# Matches by display name. Check it against a real install before you deploy it.\r\n"
           L"$name   = " + PsQuote(OneLine(name)) + L"\r\n" + ScriptWanted(version) + ScriptPaths(false) +
           L"\r\nforeach ($root in $roots) {\r\n"
           L"    foreach ($item in Get-ChildItem -LiteralPath $root -ErrorAction SilentlyContinue) {\r\n"
           L"        $app = Get-ItemProperty -LiteralPath $item.PSPath -ErrorAction SilentlyContinue\r\n"
           L"        if (-not ([string]$app.DisplayName).StartsWith($name, 'OrdinalIgnoreCase')) { continue }\r\n" +
           ScriptVersionTest(version, L"        ") +
           L"    }\r\n}\r\nexit 0\r\n";
}

static void AddRegistryRule(vector<Field>& d, const wstring& key, const wstring& version, bool wow32, bool perUser) {
    AddField(d, L"Hive", perUser ? L"HKEY_CURRENT_USER" : L"HKEY_LOCAL_MACHINE");
    AddField(d, L"Key", wstring(kUninst) + L"\\" + key);
    AddField(d, L"Value", version.empty() ? L"(key must exist)" : L"DisplayVersion");
    if (!version.empty()) {
        bool v = IsDotNetVersion(version);
        AddField(d, L"Data type", v ? L"Version" : L"String");
        AddField(d, L"Operator", v ? L"Greater than or equal to" : L"Equals");
        AddField(d, L"Data", version);
    }
    if (!perUser)
        AddField(d, L"32-bit app on 64-bit clients", wow32 ? L"Yes, tick this box in SCCM" : L"No, leave the box clear");
}

// ---------------------------------------------------------------------------
// MSI
// ---------------------------------------------------------------------------

class MsiHandle {
public:
    MsiHandle() : h_(0) {}
    ~MsiHandle() { if (h_) MsiCloseHandle(h_); }
    MsiHandle(const MsiHandle&) = delete;
    MsiHandle& operator=(const MsiHandle&) = delete;
    MSIHANDLE* Put() { if (h_) { MsiCloseHandle(h_); h_ = 0; } return &h_; }
    operator MSIHANDLE() const { return h_; }
private:
    MSIHANDLE h_;
};

static wstring RecordString(MSIHANDLE rec, UINT field) {
    wchar_t buf[256];
    DWORD len = 256;
    UINT rc = MsiRecordGetStringW(rec, field, buf, &len);
    if (rc == ERROR_SUCCESS) return wstring(buf, len);
    if (rc != ERROR_MORE_DATA) return L"";
    wstring s(static_cast<size_t>(++len), L'\0');
    if (MsiRecordGetStringW(rec, field, &s[0], &len) != ERROR_SUCCESS) return L"";
    s.resize(len);
    return s;
}

static wstring StreamText(MSIHANDLE rec, UINT field, bool hash) {
    if (MsiRecordIsNull(rec, field)) return L"";
    if (!hash) return L"[binary data]";
    vector<char> buf(65536);
    U64 size = 0, h = HashBytes(nullptr, 0);
    for (;;) {
        DWORD n = static_cast<DWORD>(buf.size());
        if (MsiRecordReadStream(rec, field, buf.data(), &n) != ERROR_SUCCESS || !n) break;
        h = HashBytes(buf.data(), n, h);
        size += n;
    }
    wchar_t text[64];
    swprintf_s(text, L"#%016llX", static_cast<unsigned long long>(h));
    return L"binary, " + FormatCount(size) + L" bytes, " + text;
}

// Runs a query. A missing table simply returns false.
static bool MsiSelect(MSIHANDLE db, const wstring& sql, TableData& out, bool hashStreams = false) {
    out.columns.clear();
    out.rows.clear();
    MsiHandle view;
    if (MsiDatabaseOpenViewW(db, sql.c_str(), view.Put()) != ERROR_SUCCESS) return false;
    if (MsiViewExecute(view, 0) != ERROR_SUCCESS) return false;

    MsiHandle names, types;
    if (MsiViewGetColumnInfo(view, MSICOLINFO_NAMES, names.Put()) != ERROR_SUCCESS) return false;
    MsiViewGetColumnInfo(view, MSICOLINFO_TYPES, types.Put());
    UINT n = MsiRecordGetFieldCount(names);
    vector<bool> binary(n);
    for (UINT i = 1; i <= n; ++i) {
        out.columns.push_back(RecordString(names, i));
        wstring t = RecordString(types, i);
        binary[i - 1] = !t.empty() && (t[0] == L'v' || t[0] == L'V');
    }
    for (;;) {
        MsiHandle rec;
        if (MsiViewFetch(view, rec.Put()) != ERROR_SUCCESS) break;
        vector<wstring> row(n);
        for (UINT i = 1; i <= n; ++i)
            row[i - 1] = binary[i - 1] ? StreamText(rec, i, hashStreams) : RecordString(rec, i);
        out.rows.push_back(std::move(row));
    }
    MsiViewClose(view);
    return true;
}

static wstring SummaryString(MSIHANDLE info, UINT pid) {
    UINT type = 0;
    INT num = 0;
    FILETIME ft;
    wchar_t probe[1] = L"";
    DWORD len = 0;
    UINT rc = MsiSummaryInfoGetPropertyW(info, pid, &type, &num, &ft, probe, &len);
    if (type == VT_I2 || type == VT_I4) return std::to_wstring(num);
    if (rc != ERROR_MORE_DATA && rc != ERROR_SUCCESS) return L"";
    if (type != VT_LPSTR) return L"";
    wstring s(static_cast<size_t>(++len), L'\0');
    if (MsiSummaryInfoGetPropertyW(info, pid, &type, &num, &ft, &s[0], &len) != ERROR_SUCCESS) return L"";
    s.resize(len);
    return s;
}

static wstring ProductInfo(const wstring& code, const wchar_t* what) {
    wchar_t buf[512];
    DWORD len = 512;
    return MsiGetProductInfoW(code.c_str(), what, buf, &len) == ERROR_SUCCESS ? wstring(buf, len) : L"";
}

static wstring JoinSome(const vector<wstring>& v, size_t most) {
    wstring s;
    for (size_t i = 0; i < v.size() && i < most; ++i) s += (i ? L", " : L"") + v[i];
    if (v.size() > most) s += L" and " + std::to_wstring(v.size() - most) + L" more";
    return s;
}

static bool OpenMsi(const wstring& path, const vector<wstring>& transforms, MsiHandle& db, wstring& error, bool& transformFailed) {
    transformFailed = false;
    UINT rc = MsiOpenDatabaseW(path.c_str(), MSIDBOPEN_READONLY, db.Put());
    if (rc != ERROR_SUCCESS) {
        error = EndsWith(path, L".msp")
            ? wstring(kPatch)
            : L"Windows Installer could not open this file (error " + std::to_wstring(rc) + L"). It may be damaged or not an MSI.";
        return false;
    }
    // The database is open read-only, so transforms only change the copy in memory.
    for (const wstring& t : transforms) {
        rc = MsiDatabaseApplyTransformW(db, t.c_str(), 0);
        if (rc != ERROR_SUCCESS) {
            transformFailed = true;
            error = L"The transform " + LastPart(t) + L" could not be applied (error " + std::to_wstring(rc) +
                    L"). It is probably made for a different version of this MSI.";
            return false;
        }
    }
    return true;
}

static vector<wstring> ListTables(MSIHANDLE db) {
    vector<wstring> out;
    TableData t;
    if (MsiSelect(db, L"SELECT `Name` FROM `_Tables`", t))
        for (auto& r : t.rows) out.push_back(r[0]);
    std::sort(out.begin(), out.end());
    return out;
}

// A table indexed by its primary key, so rows can be matched between packages.
struct KeyedTable {
    vector<wstring> columns;
    vector<size_t>  keys;
    std::map<wstring, vector<wstring>> rows;
};

static KeyedTable LoadKeyed(MSIHANDLE db, const wstring& name) {
    KeyedTable k;
    TableData t;
    if (!MsiSelect(db, L"SELECT * FROM `" + name + L"`", t, true)) return k;
    k.columns = t.columns;
    MsiHandle rec;
    if (MsiDatabaseGetPrimaryKeysW(db, name.c_str(), rec.Put()) == ERROR_SUCCESS) {
        UINT n = MsiRecordGetFieldCount(rec);
        for (UINT i = 1; i <= n; ++i) {
            wstring key = RecordString(rec, i);
            for (size_t c = 0; c < k.columns.size(); ++c) if (k.columns[c] == key) k.keys.push_back(c);
        }
    }
    if (k.keys.empty()) for (size_t c = 0; c < k.columns.size(); ++c) k.keys.push_back(c);
    for (auto& r : t.rows) {
        wstring key;
        for (size_t c : k.keys) key += r[c] + L'\x1f';
        k.rows[key] = std::move(r);
    }
    return k;
}

static wstring LongName(const wstring& msiName) {               // "SHORT~1.EXE|Long name.exe"
    size_t bar = msiName.find(L'|');
    return bar == wstring::npos ? msiName : msiName.substr(bar + 1);
}

static wstring Cell(const KeyedTable& t, const vector<wstring>& row, const wchar_t* column) {
    for (size_t c = 0; c < t.columns.size() && c < row.size(); ++c) if (t.columns[c] == column) return row[c];
    return L"";
}

static wstring RowLabel(const wstring& table, const KeyedTable& t, const vector<wstring>& row, const std::map<wstring, wstring>& files) {
    if (table == L"Registry") {
        wstring root = Cell(t, row, L"Root"), name = Cell(t, row, L"Name");
        const wchar_t* hive = root == L"0" ? L"HKCR" : root == L"1" ? L"HKCU" : root == L"2" ? L"HKLM" : root == L"3" ? L"HKU" : L"HKLM or HKCU";
        return wstring(hive) + L"\\" + Cell(t, row, L"Key") + L" : " + (name.empty() ? L"(Default)" : name);
    }
    wstring label;
    for (size_t c : t.keys) label += (label.empty() ? L"" : L" / ") + row[c];
    if (table == L"File") label = LongName(Cell(t, row, L"FileName")) + L"  [" + label + L"]";
    if (table == L"MsiFileHash") {
        auto f = files.find(label);
        if (f != files.end()) label = f->second + L"  [" + label + L"]";
    }
    return label;
}

static wstring RowValue(const wstring& table, const KeyedTable& t, const vector<wstring>& row) {
    if (table == L"Property" || table == L"Registry") return Cell(t, row, L"Value");
    if (table == L"File") {
        wstring v = Cell(t, row, L"Version");
        return (v.empty() ? L"" : L"version " + v + L", ") + Cell(t, row, L"FileSize") + L" bytes";
    }
    wstring s;
    for (size_t c = 0; c < t.columns.size(); ++c)
        if (std::find(t.keys.begin(), t.keys.end(), c) == t.keys.end() && !row[c].empty())
            s += (s.empty() ? L"" : L"; ") + t.columns[c] + L"=" + row[c];
    return s;
}

static void DiffDatabases(MSIHANDLE a, MSIHANDLE b, ChangeSet& set) {
    static const struct { const wchar_t* table; const wchar_t* title; } order[] = {
        { L"Property", L"Properties" }, { L"Feature", L"Features" }, { L"File", L"Files" }, { L"MsiFileHash", L"File contents (files without a version)" },
        { L"ServiceInstall", L"Services" }, { L"Shortcut", L"Shortcuts" }, { L"Registry", L"Registry" }, { L"LaunchCondition", L"Launch conditions" },
        { L"CustomAction", L"Custom actions" }, { L"Upgrade", L"Upgrade rules" },
    };
    vector<wstring> ta = ListTables(a), tb = ListTables(b), all;
    std::set_union(ta.begin(), ta.end(), tb.begin(), tb.end(), std::back_inserter(all));
    vector<std::pair<wstring, wstring>> plan;
    for (auto& o : order)
        if (std::binary_search(all.begin(), all.end(), wstring(o.table))) plan.push_back({ o.table, o.title });
    for (auto& t : all)
        if (t != L"_Validation" && std::none_of(plan.begin(), plan.end(), [&t](const std::pair<wstring, wstring>& p) { return p.first == t; }))
            plan.push_back({ t, L"Table " + t });

    std::map<wstring, wstring> files;
    for (auto& entry : plan) {
        const wstring& name = entry.first;
        KeyedTable x, y;
        if (std::binary_search(ta.begin(), ta.end(), name)) x = LoadKeyed(a, name);
        if (std::binary_search(tb.begin(), tb.end(), name)) y = LoadKeyed(b, name);
        if (name == L"File")
            for (const KeyedTable* t : { &x, &y })
                for (auto& r : t->rows) files[Cell(*t, r.second, L"File")] = LongName(Cell(*t, r.second, L"FileName"));

        vector<Change> rows;
        for (auto& r : y.rows) {
            auto old = x.rows.find(r.first);
            wstring label = RowLabel(name, y, r.second, files);
            if (old == x.rows.end()) {
                if (name != L"MsiFileHash") AddChange(rows, '+', label, L"", RowValue(name, y, r.second));
                continue;
            }
            if (name == L"MsiFileHash") {
                if (old->second != r.second) AddChange(rows, '~', label, L"", L"contents changed");
                continue;
            }
            for (size_t c = 0; c < y.columns.size(); ++c) {
                // Sequence numbers shift whenever any file is added, so they say nothing useful.
                if ((name == L"File" && y.columns[c] == L"Sequence") || (name == L"Media" && y.columns[c] == L"LastSequence")) continue;
                wstring before = Cell(x, old->second, y.columns[c].c_str());
                if (before == r.second[c]) continue;
                bool obvious = y.columns[c] == L"Value" && (name == L"Property" || name == L"Registry");
                AddChange(rows, '~', obvious ? label : label + L"  \x2022  " + y.columns[c], before, r.second[c]);
            }
        }
        if (name != L"MsiFileHash")
            for (auto& r : x.rows)
                if (!y.rows.count(r.first)) AddChange(rows, '-', RowLabel(name, x, r.second, files), RowValue(name, x, r.second), L"");
        AddGroup(set, entry.second, rows);
    }
}

static void InspectMsi(Package& p, const FileFacts& facts) {
    MsiHandle db;
    if (!OpenMsi(p.path, p.opts.transforms, db, p.error, p.transformFailed)) return;
    if (!p.opts.transforms.empty()) {
        vector<wstring> names;
        for (auto& f : p.opts.transforms) names.push_back(LastPart(f));
        MsiHandle plain;
        bool bad = false;
        p.transformChanges.title = L"Changes made by " + JoinSome(names, 10);
        if (OpenMsi(p.path, vector<wstring>(), plain, p.transformChanges.error, bad)) DiffDatabases(plain, db, p.transformChanges);
        p.notes.push_back(L"Transforms applied: " + JoinSome(names, 10) + L". Everything shown here includes them. Copy them to the source folder along with the MSI.");
    }
    TableData t;
    if (!MsiSelect(db, L"SELECT `Property`, `Value` FROM `Property`", t)) {
        p.error = L"The file opened, but it has no Property table, so it is not an installable MSI.";
        return;
    }
    for (auto& r : t.rows) { Field f; f.name = r[0]; f.value = r[1]; p.properties.push_back(f); }
    // MSI's own ORDER BY sorts by internal string number, not alphabetically.
    std::sort(p.properties.begin(), p.properties.end(), [](const Field& a, const Field& b) { return a.name < b.name; });
    auto prop = [&p](const wchar_t* name) -> wstring {
        for (auto& f : p.properties) if (f.name == name) return f.value;
        return L"";
    };

    p.tables = ListTables(db);

    wstring templ, creator, words;
    {
        MsiHandle info;
        if (MsiGetSummaryInformationW(db, nullptr, 0, info.Put()) == ERROR_SUCCESS) {
            templ = SummaryString(info, 7);
            words = SummaryString(info, 15);
            creator = SummaryString(info, 18);
        }
    }
    wstring platform = templ.substr(0, templ.find(L';'));
    bool x86 = platform.empty() || (ContainsNoCase(platform, L"Intel") && !ContainsNoCase(platform, L"Intel64"));
    wstring arch = ContainsNoCase(platform, L"x64") ? L"x64 (64-bit)"
                 : ContainsNoCase(platform, L"Arm64") ? L"ARM64"
                 : x86 ? L"x86 (32-bit)" : platform;

    p.name = prop(L"ProductName");
    p.version = prop(L"ProductVersion");
    const wstring rawCode = prop(L"ProductCode"), code = IsGuid(rawCode) ? rawCode : L"", upgrade = prop(L"UpgradeCode"), allUsers = prop(L"ALLUSERS");
    const long wordCount = words.empty() ? 0 : wcstol(words.c_str(), nullptr, 10);
    const bool noElevation = (wordCount & 8) != 0;
    const bool perUser = allUsers.empty() || (allUsers == L"2" && prop(L"MSIINSTALLPERUSER") == L"1");
    wstring context = allUsers == L"1" ? L"Per machine (ALLUSERS=1)"
                    : allUsers == L"2" ? (perUser ? L"Per user by default (ALLUSERS=2, MSIINSTALLPERUSER=1)" : L"Per machine when elevated (ALLUSERS=2)")
                    : L"Per user by default (ALLUSERS not set)";

    AddSection(p.summary, L"Product");
    AddField(p.summary, L"Name", p.name);
    AddField(p.summary, L"Version", p.version);
    AddField(p.summary, L"Manufacturer", prop(L"Manufacturer"));
    AddField(p.summary, L"Product code", rawCode);
    AddField(p.summary, L"Upgrade code", upgrade);
    AddField(p.summary, L"Package type", L"Windows Installer (MSI)");
    AddField(p.summary, L"Architecture", arch);
    AddField(p.summary, L"Install context", context);
    AddField(p.summary, L"Language", prop(L"ProductLanguage"));
    AddField(p.summary, L"Built with", creator);
    for (auto& f : p.opts.transforms) AddField(p.summary, L"Transform", LastPart(f));

    // State on this PC
    AddSection(p.summary, L"On this PC");
    bool installed = !code.empty() && MsiQueryProductStateW(code.c_str()) == INSTALLSTATE_DEFAULT;
    AddField(p.summary, L"This version", installed ? L"Installed" : L"Not installed");
    if (!upgrade.empty()) {
        vector<wstring> related;
        wchar_t other[39];
        for (DWORD i = 0; MsiEnumRelatedProductsW(upgrade.c_str(), 0, i, other) == ERROR_SUCCESS; ++i) {
            if (_wcsicmp(other, code.c_str()) == 0) continue;
            wstring v = ProductInfo(other, INSTALLPROPERTY_VERSIONSTRING);
            related.push_back(ProductInfo(other, INSTALLPROPERTY_INSTALLEDPRODUCTNAME) + L" " + v + L" " + other);
        }
        AddField(p.summary, L"Related versions", related.empty() ? L"None" : JoinSome(related, 5));
    }

    // Packaging notes
    if (code.empty())
        p.notes.push_back(L"The product code is missing or is not a valid GUID, so there is no uninstall command or detection rule. Treat this package with caution.");
    if (allUsers.empty())
        p.notes.push_back(noElevation
            ? L"This is a per-user package. Deploy it as \"Install for user\" in SCCM."
            : L"ALLUSERS is not set, so a system-context install can end up registered to the SYSTEM account only. The install commands here add ALLUSERS=1.");
    const bool addAllUsers = allUsers.empty() && !noElevation;
    const bool detectUser = perUser && !addAllUsers;

    if (MsiSelect(db, L"SELECT `Cabinet` FROM `Media`", t)) {
        vector<wstring> cabs;
        for (auto& r : t.rows) if (!r[0].empty() && r[0][0] != L'#') cabs.push_back(r[0]);
        if (!cabs.empty())
            p.notes.push_back(L"Needs external files next to the MSI: " + JoinSome(cabs, 6) + L". Copy the whole source folder to your content share.");
    }
    TableData files;
    if (MsiSelect(db, L"SELECT `File` FROM `File`", files) && !files.rows.empty() && !(wordCount & 2))
        p.notes.push_back(L"The package is marked as uncompressed, so its files may sit in folders beside the MSI. Copy the whole source folder.");

    if (MsiSelect(db, L"SELECT `Condition`, `Description` FROM `LaunchCondition`", t))
        for (auto& r : t.rows)
            p.notes.push_back(L"Launch condition: " + OneLine(r[0]) + (r[1].empty() ? L"" : L"  (message: " + OneLine(r[1]) + L")"));

    if (MsiSelect(db, L"SELECT `Action` FROM `InstallExecuteSequence`", t)) {
        bool removesOld = false;
        for (auto& r : t.rows) {
            if (r[0] == L"ForceReboot" || r[0] == L"ScheduleReboot")
                p.notes.push_back(L"The install sequence contains " + r[0] + L". Expect exit code 3010 or 1641, and keep /norestart.");
            if (r[0] == L"RemoveExistingProducts") removesOld = true;
        }
        if (!removesOld)
            p.notes.push_back(L"No RemoveExistingProducts action, so older versions are not removed for you. Plan an uninstall or supersedence.");
    }
    if (upgrade.empty()) p.notes.push_back(L"There is no upgrade code, so this package cannot find or upgrade earlier versions.");

    if (MsiSelect(db, L"SELECT `Action`, `Type` FROM `CustomAction`", t) && !t.rows.empty()) {
        vector<wstring> exes;
        for (auto& r : t.rows) {
            long base = wcstol(r[1].c_str(), nullptr, 10) & 0x3F;
            if (base == 2 || base == 18 || base == 34 || base == 50) exes.push_back(r[0]);
        }
        if (!exes.empty())
            p.notes.push_back(L"Custom actions that launch programs: " + JoinSome(exes, 6) + L". Check that they stay silent under the SYSTEM account.");
    }
    if (MsiSelect(db, L"SELECT `Name` FROM `ServiceInstall`", t) && !t.rows.empty()) {
        vector<wstring> names;
        for (auto& r : t.rows) names.push_back(r[0]);
        p.notes.push_back(L"Installs services: " + JoinSome(names, 8) + L".");
    }
    vector<wstring> license;
    for (auto& f : p.properties)
        if (f.name == ReplaceAll(f.name, L" ", L"") && std::none_of(f.name.begin(), f.name.end(), [](wchar_t c) { return iswlower(c) != 0; }) &&
            (ContainsNoCase(f.name, L"EULA") || ContainsNoCase(f.name, L"ACCEPT") || ContainsNoCase(f.name, L"LICENSE")))
            license.push_back(f.name);
    if (!license.empty())
        p.notes.push_back(L"License-related properties you may need to set on the command line: " + JoinSome(license, 6) + L".");

    AddFileSection(p, facts, CheckSignature(p.path));

    // Commands
    const wstring log = L"C:\\Windows\\Temp\\" + SafeName(NameAndVersion(p.name, p.version));
    const wstring extra = (p.opts.transforms.empty() ? L"" : L" TRANSFORMS=\"@MST@\"") + wstring(addAllUsers ? L" ALLUSERS=1" : L"");
    p.commands.push_back({ L"Silent install", L"msiexec.exe /i \"@FILE@\"" + extra + L" /qn /norestart", L"No user interface, no restart." });
    p.commands.push_back({ L"Silent install with log", L"msiexec.exe /i \"@FILE@\"" + extra + L" /qn /norestart /l*v \"" + log + L"_install.log\"", L"Verbose log. Search it for \"Return value 3\" when an install fails." });
    if (!code.empty()) {
        p.commands.push_back({ L"Silent uninstall", L"msiexec.exe /x " + code + L" /qn /norestart", L"Uses the product code, so the MSI is not needed." });
        p.commands.push_back({ L"Silent repair", L"msiexec.exe /fomus " + code + L" /qn /norestart", L"Reinstalls missing or older files, registry entries and shortcuts." });
    }
    p.commands.push_back({ L"Extract files", L"msiexec.exe /a \"@FILE@\" /qb TARGETDIR=\"C:\\Temp\\" + SafeName(p.name) + L"\"", L"Administrative install: unpacks the files without installing them." });

    // Detection
    if (code.empty()) {
        AddSection(p.detection, L"No rule");
        AddField(p.detection, L"Why", L"The package has no valid product code.");
        return;
    }
    AddSection(p.detection, L"Option 1: Windows Installer rule (simplest)");
    AddField(p.detection, L"Setting type", L"Windows Installer");
    AddField(p.detection, L"Product code", code);
    AddField(p.detection, L"Condition", L"Product code must exist on the target system");
    AddSection(p.detection, L"Option 2: Registry rule");
    AddRegistryRule(p.detection, code, p.version, x86, detectUser);
    p.script = ScriptByKey(NameAndVersion(p.name, p.version), code, p.version, detectUser);
}

// ---------------------------------------------------------------------------
// EXE
// ---------------------------------------------------------------------------

struct PeInfo {
    wstring machine;
    bool    ok = false, is32 = false;
    wstring bundleId;                   // WiX Burn bundles only
};

template <class T> static bool Peek(const vector<BYTE>& d, size_t at, T& out) {
    if (at > d.size() || d.size() - at < sizeof(T)) return false;
    memcpy(&out, d.data() + at, sizeof(T));
    return true;
}

static PeInfo ReadPe(const vector<BYTE>& d) {
    PeInfo pe;
    IMAGE_DOS_HEADER dos;
    DWORD sig;
    IMAGE_FILE_HEADER fh;
    if (!Peek(d, 0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) return pe;
    size_t at = static_cast<size_t>(dos.e_lfanew);
    if (!Peek(d, at, sig) || sig != IMAGE_NT_SIGNATURE || !Peek(d, at + 4, fh)) return pe;
    pe.ok = true;
    switch (fh.Machine) {
    case IMAGE_FILE_MACHINE_I386:  pe.machine = L"x86 (32-bit)"; pe.is32 = true; break;
    case IMAGE_FILE_MACHINE_AMD64: pe.machine = L"x64 (64-bit)"; break;
    case 0xAA64:                   pe.machine = L"ARM64"; break;
    default:                       pe.machine = L"Other"; break;
    }
    size_t sec = at + 4 + sizeof fh + fh.SizeOfOptionalHeader;
    for (WORD i = 0; i < fh.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sh;
        if (!Peek(d, sec + i * sizeof sh, sh)) break;
        if (memcmp(sh.Name, ".wixburn", 8) != 0) continue;
        DWORD magic;
        GUID id;
        if (Peek(d, sh.PointerToRawData, magic) && magic == 0x00F14300 && Peek(d, sh.PointerToRawData + 8u, id)) {
            wchar_t buf[64];
            swprintf_s(buf, L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", static_cast<unsigned long>(id.Data1), id.Data2, id.Data3,
                       id.Data4[0], id.Data4[1], id.Data4[2], id.Data4[3], id.Data4[4], id.Data4[5], id.Data4[6], id.Data4[7]);
            pe.bundleId = buf;
        }
    }
    return pe;
}

static vector<Field> ReadVersionInfo(const wstring& path) {
    vector<Field> out;
    DWORD dummy = 0, size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size) return out;
    vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return out;

    struct Lang { WORD lang, page; };
    vector<Lang> langs;
    void* ptr = nullptr;
    UINT len = 0;
    if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", &ptr, &len))
        for (UINT i = 0; i < len / sizeof(Lang); ++i) langs.push_back(static_cast<Lang*>(ptr)[i]);
    langs.push_back({ 0x0409, 0x04B0 });
    langs.push_back({ 0x0409, 0x04E4 });
    langs.push_back({ 0x0000, 0x04B0 });

    static const wchar_t* const names[] = { L"ProductName", L"ProductVersion", L"FileDescription", L"FileVersion", L"CompanyName",
        L"OriginalFilename", L"InternalName", L"LegalCopyright", L"LegalTrademarks", L"Comments", L"PrivateBuild", L"SpecialBuild" };
    for (const wchar_t* n : names) {
        for (const Lang& l : langs) {
            wchar_t q[128];
            swprintf_s(q, L"\\StringFileInfo\\%04x%04x\\%ls", l.lang, l.page, n);
            if (!VerQueryValueW(data.data(), q, &ptr, &len) || !len) continue;
            const wchar_t* w = static_cast<const wchar_t*>(ptr);
            size_t used = 0;
            while (used < len && w[used]) ++used;
            wstring v = Trim(wstring(w, used));
            if (v.empty()) continue;
            Field f; f.name = n; f.value = v; out.push_back(f);
            break;
        }
    }
    if (VerQueryValueW(data.data(), L"\\", &ptr, &len) && len >= sizeof(VS_FIXEDFILEINFO)) {
        const VS_FIXEDFILEINFO* v = static_cast<const VS_FIXEDFILEINFO*>(ptr);
        wchar_t buf[64];
        swprintf_s(buf, L"%u.%u.%u.%u", HIWORD(v->dwFileVersionMS), LOWORD(v->dwFileVersionMS), HIWORD(v->dwFileVersionLS), LOWORD(v->dwFileVersionLS));
        Field f; f.name = L"FixedFileVersion"; f.value = buf; out.push_back(f);
    }
    return out;
}

static bool FindBytes(const vector<BYTE>& d, const std::string& needle) {
    if (needle.empty() || d.size() < needle.size()) return false;
    const BYTE* p = d.data();
    const BYTE* last = p + (d.size() - needle.size());
    while (p <= last) {
        p = static_cast<const BYTE*>(memchr(p, static_cast<BYTE>(needle[0]), static_cast<size_t>(last - p) + 1));
        if (!p) return false;
        if (memcmp(p, needle.data(), needle.size()) == 0) return true;
        ++p;
    }
    return false;
}

// Markers are stored backwards so Package Inspector does not match itself.
static bool HasMarker(const vector<BYTE>& d, const char* backwards) {
    std::string a(backwards);
    std::reverse(a.begin(), a.end());
    if (FindBytes(d, a)) return true;
    std::string w;
    for (char c : a) { w += c; w += '\0'; }
    return FindBytes(d, w);
}

struct InstallerType {
    const wchar_t* name;
    const char*    markers[3];          // reversed text, any one is enough
    const wchar_t* install;             // null: no known silent switch
    const wchar_t* installLog;
    const wchar_t* uninstallArgs;       // appended to the registered UninstallString
    const wchar_t* note;
};

// First match wins, so the most specific markers come first.
static const InstallerType kTypes[] = {
    { L"Inno Setup", { "ataD puteS puteS onnI", "puteS.onnI.RJ", nullptr },
      L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /SP-", L"/LOG=", L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART",
      L"Inno Setup: run it once with /SAVEINF=settings.inf to record component and task choices, then deploy with /LOADINF=settings.inf." },
    { L"NSIS (Nullsoft)", { "tsnItfoslluN\xDE\xAD\xBE\xEF", "daehexe.SISN.tfoslluN", nullptr },
      L"/S", nullptr, L"/S",
      L"NSIS: /S is case-sensitive. To set the folder, add /D=C:\\Path as the last argument, without quotes. The uninstaller can return before it finishes." },
    { L"Advanced Installer", { "noyhpaC", "bdp.iUlanretxE", "IAesaeleR" },
      L"/exenoui /qn /norestart", L"/exenoui /qn /norestart /L*V ", nullptr,
      L"Advanced Installer: this usually wraps an MSI. Try /extract:C:\\Temp\\Out to get the MSI, then inspect that instead." },
    { L"InstallShield", { "noitpircseDlanretnISI", "puteS.dleihSllatsnI", "rehcnuaL puteS )R( dleihSllatsnI" },
      L"/s /v\"/qn /norestart\"", nullptr, nullptr,
      L"InstallShield: this command suits setups that wrap an MSI. For InstallScript setups, record answers with /r /f1\"C:\\Temp\\setup.iss\", then deploy with /s /f1\"setup.iss\"." },
    { L"Setup Factory", { "emitnuR yrotcaF puteS", "yrotcaF puteS htiw detaerC", nullptr }, L"/S", nullptr, nullptr, L"Setup Factory: silent mode only works if the author turned it on." },
    { L"Squirrel", { "pmeTlerriuqS", nullptr, nullptr }, L"--silent", nullptr, L"--silent",
      L"Squirrel installs per user into %LocalAppData%. Look for a machine-wide MSI from the vendor before deploying this one." },
    { L"WinRAR self-extractor", { "XFS RARniW", nullptr, nullptr }, L"/s", nullptr, nullptr,
      L"Self-extracting archive: /s hides only the unpacking. The setup inside needs its own silent switches." },
    { L"7-Zip self-extractor", { "XFS piZ-7", "!8-FTU!@llatsnI@!;", "xfs.Sz7" }, L"-y", nullptr, nullptr,
      L"Self-extracting archive: open it in 7-Zip and inspect the setup inside." },
    { L"IExpress (Microsoft)", { "bdp.tcartxew", "TCARTXEW", nullptr }, L"/Q:A /R:N", nullptr, nullptr,
      L"IExpress: use /T:C:\\Temp\\Out /C to unpack it and inspect what is inside." },
};

static const InstallerType kBurn = { L"WiX Burn bundle", { nullptr, nullptr, nullptr },
    L"/quiet /norestart", L"/quiet /norestart /log ", nullptr,
    L"WiX bundle: it can install several packages. Run it with /layout C:\\Temp\\Out to download everything it needs for offline use." };

static wstring CleanProductName(wstring n) {
    n = Trim(n);
    for (const wchar_t* tail : { L" Setup", L" Installer", L" Installation" })
        if (EndsWith(n, tail)) n = Trim(n.substr(0, n.size() - wcslen(tail)));
    return n;
}

static void InspectExe(Package& p, const FileFacts& facts) {
    PeInfo pe = ReadPe(facts.head);
    if (!pe.ok) { p.error = L"This is not a Windows program file."; return; }
    p.properties = ReadVersionInfo(p.path);
    auto prop = [&p](const wchar_t* name) -> wstring {
        for (auto& f : p.properties) if (f.name == name) return f.value;
        return L"";
    };

    p.name = Trim(prop(L"ProductName"));
    if (p.name.empty() || !_wcsicmp(p.name.c_str(), L"Setup") || !_wcsicmp(p.name.c_str(), L"Installer"))
        p.name = CleanProductName(prop(L"FileDescription"));
    // Prefer the first real version number. Text such as "v2 beta" cannot be compared.
    for (const wchar_t* n : { L"ProductVersion", L"FileVersion", L"FixedFileVersion" }) {
        wstring v = CleanExeVersion(prop(n));
        if (v == L"0.0.0" || v.empty()) continue;
        if (p.version.empty() || (!IsDotNetVersion(p.version) && IsDotNetVersion(v))) p.version = v;
    }

    const InstallerType* type = pe.bundleId.empty() ? nullptr : &kBurn;
    for (size_t i = 0; !type && i < sizeof kTypes / sizeof kTypes[0]; ++i)
        for (const char* m : kTypes[i].markers)
            if (m && HasMarker(facts.head, m)) { type = &kTypes[i]; break; }

    // Look for it among the installed programs, so an install on a test PC gives exact answers.
    InstalledApp match;
    bool found = false;
    const bool fromSnapshot = !p.opts.key.empty() && pe.bundleId.empty();
    for (const InstalledApp& a : ListInstalled()) {
        if (fromSnapshot) {
            found = !_wcsicmp(a.key.c_str(), p.opts.key.c_str()) && a.wow32 == p.opts.wow32 && a.perUser == p.opts.perUser;
            if (!found) continue;
            match = a;
            break;
        }
        bool hit = !pe.bundleId.empty() ? !_wcsicmp(a.key.c_str(), pe.bundleId.c_str())
                                        : p.name.size() >= 4 && StartsWithNoCase(a.name, p.name) &&
                                          (a.name.size() == p.name.size() || !iswalnum(a.name[p.name.size()]));
        if (!hit) continue;
        bool sameVersion = !p.version.empty() && SameVersion(a.version, p.version);
        if (!found || sameVersion) match = a;
        found = true;
        if (sameVersion) break;
    }

    // Use the registered version only when it belongs to this package. Otherwise an
    // older copy on this PC would give a rule that treats the old version as installed.
    const bool otherVersion = found && !fromSnapshot && !p.version.empty() && !SameVersion(match.version, p.version);
    const wstring ruleVersion = found && !otherVersion && !match.version.empty() ? match.version : p.version;

    AddSection(p.summary, L"Product");
    AddField(p.summary, L"Name", p.name);
    AddField(p.summary, L"Version", p.version);
    AddField(p.summary, L"Manufacturer", prop(L"CompanyName"));
    AddField(p.summary, L"Description", prop(L"FileDescription"));
    AddField(p.summary, L"Installer type", type ? type->name : L"Not recognised");
    if (!pe.bundleId.empty()) AddField(p.summary, L"Bundle ID", pe.bundleId);
    AddField(p.summary, L"Setup program is", pe.machine);
    AddSection(p.summary, L"On this PC");
    if (found) {
        AddField(p.summary, L"Installed as", NameAndVersion(match.name, match.version));
        AddField(p.summary, L"Uninstall key", (match.perUser ? L"HKCU\\" : match.wow32 ? L"HKLM (32-bit)\\" : L"HKLM\\") + match.key);
    } else {
        AddField(p.summary, L"Installed as", L"No matching program found");
    }

    if (type && type->note) p.notes.push_back(type->note);
    if (!type) p.notes.push_back(L"The installer type was not recognised. It may be a custom setup, or not an installer at all. Try /? or the vendor's deployment guide.");
    if (type && type != &kBurn && FindBytes(facts.head, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"))
        p.notes.push_back(L"There may be an MSI inside. Extracting and deploying the MSI directly is usually more reliable.");
    p.notes.push_back(L"Silent switches are based on the installer type, not on running the file. Test them on a clean VM first.");
    if (found && fromSnapshot)
        p.notes.push_back(L"The uninstall command and detection rule come from your snapshot of " + match.name + L".");
    if (found && !fromSnapshot && pe.bundleId.empty())
        p.notes.push_back(L"The installed program was matched by name. Confirm it is the right one before you use its uninstall command.");
    if (otherVersion)
        p.notes.push_back(L"This PC has version " + (match.version.empty() ? L"(none registered)" : match.version) + L", but the package says " + p.version +
                          L". The detection rule uses " + p.version + L". If you have just installed this exact package, use the registered version instead.");
    if (!found && !pe.bundleId.empty())
        p.notes.push_back(L"The detection rule assumes the bundle installs per machine. Per-user bundles register under HKEY_CURRENT_USER instead.");
    if (!found && pe.bundleId.empty())
        p.notes.push_back(L"An EXE does not reveal how it registers itself. Use the Snapshot page on a test PC to capture an install and pick up the real uninstall command and detection key.");

    AddFileSection(p, facts, CheckSignature(p.path));

    // Commands
    if (type && type->install) {
        p.commands.push_back({ L"Silent install", wstring(L"\"@FILE@\" ") + type->install, wstring(L"Standard switches for ") + type->name + L"." });
        if (type->installLog) {
            wstring log = L"\"C:\\Windows\\Temp\\" + SafeName(NameAndVersion(p.name, p.version)) + L"_install.log\"";
            wstring args = type->installLog;
            if (args == L"/LOG=") args = wstring(type->install) + L" /LOG=";
            p.commands.push_back({ L"Silent install with log", L"\"@FILE@\" " + args + log, L"Same install, with a log file." });
        }
    } else {
        p.commands.push_back({ L"Show help", L"\"@FILE@\" /?", L"Many setups list their switches this way. Some ignore it and start the install, so use a test PC." });
    }
    if (type == &kBurn) {
        p.commands.push_back({ L"Silent uninstall", L"\"@FILE@\" /uninstall /quiet /norestart", L"The same bundle EXE handles the uninstall." });
    } else if (found) {
        wstring cmd = match.quiet, hint = L"Quiet uninstall command registered on this PC.";
        if (cmd.empty() && ContainsNoCase(match.uninstall, L"msiexec") && IsGuid(match.key)) {
            cmd = L"msiexec.exe /x " + match.key + L" /qn /norestart";
            hint = L"The installed program is an MSI, so this uses its product code.";
        } else if (cmd.empty() && !match.uninstall.empty()) {
            cmd = match.uninstall;
            // Registered paths are often unquoted; quote them so the command runs as intended.
            size_t exe = Lower(cmd).find(L".exe");
            if (cmd[0] != L'"' && exe != wstring::npos) cmd = L"\"" + cmd.substr(0, exe + 4) + L"\"" + cmd.substr(exe + 4);
            if (type && type->uninstallArgs) {
                cmd += wstring(L" ") + type->uninstallArgs;
                hint = L"Registered uninstall command plus the silent switches for this installer type.";
            } else {
                hint = L"Registered uninstall command. No silent switch is known, so it may show a window.";
            }
        }
        if (!cmd.empty()) p.commands.push_back({ L"Uninstall", cmd, hint });
    }

    // Detection
    wstring title = NameAndVersion(p.name, p.version);
    if (!pe.bundleId.empty()) {
        AddSection(p.detection, L"Registry rule (from the bundle ID)");
        AddRegistryRule(p.detection, pe.bundleId, p.version, found ? match.wow32 : pe.is32, found && match.perUser);
        p.script = ScriptByKey(title, pe.bundleId, p.version, found && match.perUser);
    } else if (found) {
        AddSection(p.detection, fromSnapshot ? L"Registry rule (from your snapshot)" : L"Registry rule (from the program installed on this PC)");
        AddField(p.detection, L"Matched program", match.name);
        AddRegistryRule(p.detection, match.key, ruleVersion, match.wow32, match.perUser);
        p.script = ScriptByKey(title, match.key, ruleVersion, match.perUser);
    } else {
        AddSection(p.detection, L"No exact rule yet");
        AddField(p.detection, L"Why", L"An EXE does not say which registry key it will create.");
        AddField(p.detection, L"What to do", L"On a test PC, use the Snapshot page to capture an install.");
        AddField(p.detection, L"Until then", p.name.empty() ? L"No product name was found, so there is no script."
                                                            : L"The script below looks for the product name. Treat it as a starting point.");
        if (!p.name.empty()) p.script = ScriptByName(title, p.name, p.version);
    }
}

static wstring FullPath(const wstring& path) {
    wchar_t full[32768];
    DWORD n = GetFullPathNameW(path.c_str(), 32768, full, nullptr);
    return n && n < 32768 ? wstring(full) : path;
}

std::unique_ptr<Package> Inspect(const wstring& path, const CancelFlag& cancel, const InspectOptions& opts) {
    std::unique_ptr<Package> p(new Package);
    p->opts = opts;
    for (auto& t : p->opts.transforms) t = FullPath(t);
    p->path = FullPath(path);
    p->file = LastPart(p->path);

    if (EndsWith(p->path, L".msp")) { p->error = kPatch; return p; }
    FileFacts facts;
    if (!ReadFacts(p->path, cancel, facts, p->error)) {
        if (p->error.empty()) p->error = L"Cancelled.";
        return p;
    }
    static const BYTE ole[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    if (facts.head.size() >= 8 && !memcmp(facts.head.data(), ole, 8)) { p->kind = Kind::Msi; InspectMsi(*p, facts); }
    else if (facts.head.size() >= 2 && facts.head[0] == 'M' && facts.head[1] == 'Z') { p->kind = Kind::Exe; InspectExe(*p, facts); }
    else p->error = L"This is not an MSI or EXE file.";
    return p;
}

wstring CommandText(const Package& p, const Command& c, bool fullPath) {
    wstring mst;
    for (auto& t : p.opts.transforms) mst += (mst.empty() ? L"" : L";") + (fullPath ? t : LastPart(t));
    return ReplaceAll(ReplaceAll(c.text, L"@MST@", mst), L"@FILE@", fullPath ? p.path : p.file);
}

wstring BuildReport(const Package& p, bool fullPath) {
    wstring r = L"PACKAGE INSPECTOR REPORT\r\n" + p.path + L"\r\n";
    auto list = [&r](const vector<Field>& v) {
        for (auto& f : v) {
            if (f.section) { r += L"\r\n[" + f.name + L"]\r\n"; continue; }
            wstring n = f.name;
            if (n.size() < 30) n.resize(30, L' ');
            r += L"  " + n + L" " + OneLine(f.value) + L"\r\n";
        }
    };
    if (!p.error.empty()) return r + L"\r\nERROR: " + p.error + L"\r\n";
    r += L"\r\n=== SUMMARY ===\r\n";              list(p.summary);
    r += L"\r\n=== PACKAGING NOTES ===\r\n\r\n";
    for (auto& n : p.notes) r += L"  - " + n + L"\r\n";
    r += L"\r\n=== COMMANDS ===\r\n";
    for (auto& c : p.commands) r += L"\r\n  " + c.label + L"\r\n    " + CommandText(p, c, fullPath) + L"\r\n";
    r += L"\r\n=== DETECTION ===\r\n";            list(p.detection);
    if (!p.script.empty()) r += L"\r\n[PowerShell script]\r\n" + p.script;
    if (!p.transformChanges.Empty()) r += L"\r\n=== TRANSFORMS ===\r\n\r\n" + ChangeText(p.transformChanges);
    r += L"\r\n=== PROPERTIES ===\r\n\r\n";       list(p.properties);
    return r;
}

// ---------------------------------------------------------------------------
// Compare the open package (a) with another one (b)
// ---------------------------------------------------------------------------

ChangeSet ComparePackages(const Package& a, const Package& b) {
    ChangeSet set;
    set.title = L"From " + NameAndVersion(a.name.empty() ? a.file : a.name, a.version) + L" (" + a.file + L")  to  " +
                NameAndVersion(b.name.empty() ? b.file : b.name, b.version) + L" (" + b.file + L")";
    if (!a.error.empty() || !b.error.empty()) {
        set.error = a.error.empty() ? b.file + L": " + b.error : a.file + L": " + a.error;
        return set;
    }
    auto fields = [](const vector<Field>& v) {
        vector<Field> out;
        bool skip = false;
        for (auto& f : v) {
            if (f.section) skip = f.name == L"On this PC";
            else if (!skip && f.name != L"Path" && f.name != L"Modified") out.push_back(f);
        }
        return out;
    };
    auto diff = [](const vector<Field>& x, const vector<Field>& y) {
        vector<Change> rows;
        auto find = [](const vector<Field>& v, const wstring& n) -> const Field* {
            for (auto& f : v) if (f.name == n) return &f;
            return nullptr;
        };
        for (auto& f : x) {
            const Field* o = find(y, f.name);
            if (!o) AddChange(rows, '-', f.name, f.value, L"");
            else if (o->value != f.value) AddChange(rows, '~', f.name, f.value, o->value);
        }
        for (auto& f : y) if (!find(x, f.name)) AddChange(rows, '+', f.name, L"", f.value);
        return rows;
    };
    vector<Change> rows = diff(fields(a.summary), fields(b.summary));
    AddGroup(set, L"Package", rows);
    if (a.kind == Kind::Msi && b.kind == Kind::Msi) {
        MsiHandle da, db;
        bool bad = false;
        if (OpenMsi(a.path, a.opts.transforms, da, set.error, bad) && OpenMsi(b.path, b.opts.transforms, db, set.error, bad))
            DiffDatabases(da, db, set);
        if (a.commands.size() && !a.opts.transforms.empty()) set.note = L"The first package has its transforms applied. The second does not.";
    } else if (a.kind == Kind::Exe && b.kind == Kind::Exe) {
        rows = diff(a.properties, b.properties);
        AddGroup(set, L"Version information", rows);
        set.note = L"An EXE hides what it installs, so only its details can be compared. Use Snapshot to see what an installer does.";
    } else {
        set.note = L"One package is an MSI and the other an EXE, so only the basic details can be compared.";
    }
    return set;
}

// ---------------------------------------------------------------------------
// Snapshots of this PC: programs, services, tasks, files and registry.
// Entries are kept as UTF-8 because a full scan holds over a million of them.
// ---------------------------------------------------------------------------

enum : char { CatProgram = '0', CatService, CatTask, CatFile, CatFolder, CatValue, CatKey };

struct Entry {
    char        cat;
    std::string path, data;
    bool operator<(const Entry& o) const { return cat != o.cat ? cat < o.cat : path < o.path; }
};

// Places that change all the time or only hold Windows' own bookkeeping.
// Lower case; a trailing * matches any name that starts that way.
static const wchar_t* const kSkipFolders[] = {
    L"\\$recycle.bin", L"\\system volume information", L"\\recovery", L"\\windows\\winsxs", L"\\windows\\temp", L"\\windows\\logs",
    L"\\windows\\prefetch", L"\\windows\\softwaredistribution", L"\\windows\\servicing", L"\\windows\\assembly\\nativeimages*",
    L"\\windows\\serviceprofiles", L"\\windows\\ccm\\logs", L"\\windows\\ccmcache", L"\\windows\\system32\\config",
    L"\\windows\\system32\\winevt", L"\\windows\\system32\\logfiles", L"\\windows\\system32\\sru", L"\\windows\\system32\\wbem",
    L"\\windows\\system32\\catroot2", L"\\windows\\system32\\spp", L"\\windows\\system32\\tasks", L"\\windows\\system32\\sleepstudy",
    L"\\programdata\\microsoft\\windows defender*", L"\\programdata\\microsoft\\search", L"\\programdata\\microsoft\\diagnosis",
    L"\\programdata\\microsoft\\windows\\wer", L"\\programdata\\microsoft\\windows\\apprepository", L"\\programdata\\usoshared",
    L"\\programdata\\usoprivate",
};
static const wchar_t* const kSkipUserFolders[] = {              // below C:\Users\<name>
    L"\\pctoolkit", L"\\packageinspector", L"\\appdata\\local\\temp", L"\\appdata\\local\\packages", L"\\appdata\\local\\d3dscache", L"\\appdata\\local\\crashdumps",
    L"\\appdata\\local\\connecteddevicesplatform", L"\\appdata\\local\\google\\chrome\\user data", L"\\appdata\\local\\microsoft\\edge\\user data",
    L"\\appdata\\local\\mozilla\\firefox\\profiles", L"\\appdata\\roaming\\mozilla\\firefox\\profiles", L"\\appdata\\local\\microsoft\\windows\\inetcache",
    L"\\appdata\\local\\microsoft\\windows\\inetcookies", L"\\appdata\\local\\microsoft\\windows\\webcache", L"\\appdata\\local\\microsoft\\windows\\explorer",
    L"\\appdata\\local\\microsoft\\windows\\notifications", L"\\appdata\\local\\microsoft\\windows\\caches", L"\\appdata\\local\\microsoft\\windows\\history",
    L"\\appdata\\roaming\\microsoft\\windows\\recent", L"\\appdata\\locallow\\microsoft\\cryptneturlcache",
};
static const wchar_t* const kSkipKeys[] = {
    L"hklm\\software\\microsoft\\windows\\currentversion\\component based servicing", L"hklm\\software\\microsoft\\windows\\currentversion\\sidebyside",
    L"hklm\\software\\microsoft\\windows\\currentversion\\installer", L"hklm\\software\\microsoft\\windows\\currentversion\\appx",
    L"hklm\\software\\microsoft\\windows\\currentversion\\appmodel*", L"hklm\\software\\microsoft\\windows\\currentversion\\diagnostics",
    L"hklm\\software\\microsoft\\windows\\currentversion\\windowsupdate", L"hklm\\software\\microsoft\\windows\\windows error reporting",
    L"hklm\\software\\microsoft\\windows\\currentversion\\uninstall", L"hklm\\software\\wow6432node\\microsoft\\windows\\currentversion\\uninstall",
    L"hkcu\\software\\microsoft\\windows\\currentversion\\uninstall",       // reported as programs
    L"hklm\\software\\microsoft\\windows nt\\currentversion\\schedule", L"hklm\\software\\microsoft\\windows nt\\currentversion\\perflib",
    L"hklm\\software\\microsoft\\windows nt\\currentversion\\notifications", L"hklm\\software\\microsoft\\windows search",
    L"hklm\\software\\microsoft\\windows defender*", L"hklm\\software\\microsoft\\wbem", L"hklm\\software\\microsoft\\sqmclient",
    L"hklm\\software\\microsoft\\tracing", L"hklm\\software\\microsoft\\cryptography\\rng", L"hklm\\software\\classes\\installer",
    L"hkcu\\software\\classes\\local settings", L"hkcu\\software\\microsoft\\windows\\currentversion\\cloudstore",
    L"hkcu\\software\\microsoft\\windows\\currentversion\\contentdeliverymanager", L"hkcu\\software\\microsoft\\windows\\currentversion\\search*",
    L"hkcu\\software\\microsoft\\windows\\currentversion\\explorer\\userassist", L"hkcu\\software\\microsoft\\windows\\currentversion\\explorer\\recentdocs",
    L"hkcu\\software\\microsoft\\windows\\currentversion\\explorer\\comdlg32", L"hkcu\\software\\microsoft\\windows\\currentversion\\explorer\\sessioninfo",
    L"hkcu\\software\\microsoft\\windows\\currentversion\\explorer\\mountpoints2", L"hkcu\\software\\microsoft\\windows\\currentversion\\explorer\\featureusage",
    L"hkcu\\software\\microsoft\\windows\\currentversion\\explorer\\runmru", L"hkcu\\software\\microsoft\\windows\\shell\\bag*",
};

template <size_t N> static bool SkipListed(const wchar_t* const (&list)[N], const wchar_t* path) {
    for (const wchar_t* s : list) {
        size_t n = wcslen(s);
        if (s[n - 1] == L'*' ? !wcsncmp(path, s, n - 1) : !wcscmp(path, s)) return true;
    }
    return false;
}

class Scanner {
public:
    vector<Entry> entries;
    SnapInfo      info;

    Scanner(const CancelFlag& cancel, const Progress& progress) : cancel_(cancel), progress_(progress) {}

    // False when cancelled.
    bool Run() {
        SYSTEMTIME t;
        GetLocalTime(&t);
        info.when = TimeText(t);
        wchar_t pc[256] = L"";
        DWORD n = 256;
        if (GetComputerNameW(pc, &n)) info.computer = pc;
        info.admin = IsElevated();

        Programs();
        Services();
        Tasks();
        info.other = entries.size();
        if (!Files()) return false;
        info.files = files_;
        size_t before = entries.size();
        Root(HKEY_LOCAL_MACHINE, L"SOFTWARE", L"HKLM\\SOFTWARE");
        Root(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment");
        Root(HKEY_CURRENT_USER, L"Software", L"HKCU\\Software");
        Root(HKEY_CURRENT_USER, L"Environment", L"HKCU\\Environment");
        info.registry = entries.size() - before;
        if (Cancelled()) return false;
        progress_(2, 0);
        std::sort(entries.begin(), entries.end());
        info.valid = true;
        return !Cancelled();
    }

private:
    CancelFlag cancel_;
    Progress   progress_;
    U64  files_ = 0, keys_ = 0;

    bool Cancelled() const { return cancel_ && *cancel_; }

    void Add(char cat, const wstring& path, const wstring& data) {
        Entry e;
        e.cat = cat;
        e.path = ToUtf8(path);
        e.data = ToUtf8(data);
        entries.push_back(std::move(e));
    }

    void Programs() {
        for (const InstalledApp& a : ListInstalled())
            Add(CatProgram, (a.perUser ? L"HKCU\\" : a.wow32 ? L"HKLM32\\" : L"HKLM\\") + a.key, a.name + L"\x1f" + a.version);
    }

    void Services() {
        SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
        if (!scm) return;
        vector<BYTE> buf(256 * 1024);
        DWORD resume = 0;
        for (;;) {
            DWORD need = 0, count = 0;
            BOOL ok = EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32 | SERVICE_DRIVER, SERVICE_STATE_ALL,
                                            buf.data(), static_cast<DWORD>(buf.size()), &need, &count, &resume, nullptr);
            DWORD err = ok ? ERROR_SUCCESS : GetLastError();
            if (!ok && err != ERROR_MORE_DATA) break;
            const ENUM_SERVICE_STATUS_PROCESSW* s = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
            for (DWORD i = 0; i < count; ++i) {
                wstring text = s[i].lpDisplayName ? s[i].lpDisplayName : L"";
                if (SC_HANDLE h = OpenServiceW(scm, s[i].lpServiceName, SERVICE_QUERY_CONFIG)) {
                    DWORD size = 0;
                    QueryServiceConfigW(h, nullptr, 0, &size);
                    vector<BYTE> cfg(size + sizeof(QUERY_SERVICE_CONFIGW));
                    QUERY_SERVICE_CONFIGW* q = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(cfg.data());
                    if (QueryServiceConfigW(h, q, static_cast<DWORD>(cfg.size()), &size)) {
                        static const wchar_t* const start[] = { L"boot", L"system", L"automatic", L"manual", L"disabled" };
                        text += wstring(L"; start ") + (q->dwStartType < 5 ? start[q->dwStartType] : L"unknown") + L"; " + (q->lpBinaryPathName ? q->lpBinaryPathName : L"");
                        if (q->lpServiceStartName && *q->lpServiceStartName) text += wstring(L"; runs as ") + q->lpServiceStartName;
                    }
                    CloseServiceHandle(h);
                }
                Add(CatService, s[i].lpServiceName, text);
            }
            if (ok) break;
            if (!count) buf.resize(buf.size() + need);
        }
        CloseServiceHandle(scm);
    }

    void Tasks() {
        HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            CLSID id;
            Com<ITaskService> service;
            Com<ITaskFolder> root;
            VARIANT none;
            VariantInit(&none);
            Bstr slash(L"\\");
            if (SUCCEEDED(CLSIDFromProgID(L"Schedule.Service", &id)) &&
                SUCCEEDED(CoCreateInstance(id, nullptr, CLSCTX_INPROC_SERVER, __uuidof(ITaskService), reinterpret_cast<void**>(service.Put()))) &&
                SUCCEEDED(service->Connect(none, none, none, none)) && SUCCEEDED(service->GetFolder(slash, root.Put())))
                TaskFolder(root, 0);
        }
        if (SUCCEEDED(init)) CoUninitialize();
    }

    void TaskFolder(const Com<ITaskFolder>& folder, int depth) {
        VARIANT index;
        VariantInit(&index);
        index.vt = VT_I4;
        Com<IRegisteredTaskCollection> tasks;
        LONG n = 0;
        if (SUCCEEDED(folder->GetTasks(TASK_ENUM_HIDDEN, tasks.Put())) && tasks && SUCCEEDED(tasks->get_Count(&n)))
            for (LONG i = 1; i <= n; ++i) {
                Com<IRegisteredTask> task;
                index.lVal = i;
                if (FAILED(tasks->get_Item(index, task.Put())) || !task) continue;
                Bstr path;
                VARIANT_BOOL on = VARIANT_TRUE;
                if (FAILED(task->get_Path(path.Put()))) continue;
                task->get_Enabled(&on);
                Add(CatTask, path.Text(), (on ? L"enabled" : L"disabled") + TaskActions(task));
            }
        Com<ITaskFolderCollection> folders;
        if (depth < 32 && SUCCEEDED(folder->GetFolders(0, folders.Put())) && folders && SUCCEEDED(folders->get_Count(&n)))
            for (LONG i = 1; i <= n; ++i) {
                Com<ITaskFolder> sub;
                index.lVal = i;
                if (SUCCEEDED(folders->get_Item(index, sub.Put())) && sub) TaskFolder(sub, depth + 1);
            }
    }

    static wstring TaskActions(const Com<IRegisteredTask>& task) {
        wstring s;
        Com<ITaskDefinition> def;
        Com<IActionCollection> actions;
        LONG n = 0;
        if (FAILED(task->get_Definition(def.Put())) || !def || FAILED(def->get_Actions(actions.Put())) || !actions || FAILED(actions->get_Count(&n))) return s;
        for (LONG i = 1; i <= n; ++i) {
            Com<IAction> action;
            Com<IExecAction> exec;
            if (FAILED(actions->get_Item(i, action.Put())) || !action) continue;
            if (FAILED(action->QueryInterface(__uuidof(IExecAction), reinterpret_cast<void**>(exec.Put()))) || !exec) continue;
            Bstr path, args;
            exec->get_Path(path.Put());
            exec->get_Arguments(args.Put());
            s += L"; runs " + path.Text() + L" " + args.Text();
        }
        return s;
    }

    static bool SkipFolder(const wstring& path) {               // path is "C:\..."
        wstring p = Lower(path.substr(2));
        if (SkipListed(kSkipFolders, p.c_str())) return true;
        if (p.compare(0, 7, L"\\users\\") != 0) return false;
        size_t rest = p.find(L'\\', 7);
        return rest != wstring::npos && SkipListed(kSkipUserFolders, p.c_str() + rest);
    }

    static bool SkipFile(const wchar_t* name) {
        static const wchar_t* const names[] = { L"pagefile.sys", L"hiberfil.sys", L"swapfile.sys", L"dumpstack.log.tmp" };
        for (const wchar_t* n : names) if (!_wcsicmp(name, n)) return true;
        if (!_wcsnicmp(name, L"ntuser.dat", 10) || !_wcsnicmp(name, L"usrclass.dat", 12)) return true;
        const wchar_t* ext = wcsrchr(name, L'.');
        return ext && (!_wcsicmp(ext, L".etl") || !_wcsicmp(ext, L".pf"));
    }

    bool Files() {
        wchar_t win[MAX_PATH] = L"";
        GetSystemWindowsDirectoryW(win, MAX_PATH);
        vector<wstring> stack(1, wstring(win, 2));
        while (!stack.empty()) {
            if (Cancelled()) return false;
            wstring dir = std::move(stack.back());
            stack.pop_back();
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileExW((L"\\\\?\\" + dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                wstring path = dir + L"\\" + fd.cFileName;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    if (SkipFolder(path)) continue;
                    Add(CatFolder, path, L"");
                    // Junctions and symbolic links lead to places that are scanned anyway, or round in circles.
                    bool link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0);
                    if (!link) stack.push_back(std::move(path));
                } else if (!SkipFile(fd.cFileName)) {
                    U64 size = (static_cast<U64>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                    U64 time = (static_cast<U64>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
                    Add(CatFile, path, std::to_wstring(size) + L"|" + std::to_wstring(time));
                    if (++files_ % 5000 == 0) progress_(0, files_);
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        return true;
    }

    void Root(HKEY hive, const wchar_t* sub, const wstring& name) {
        HKEY key;
        if (RegOpenKeyExW(hive, sub, 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) return;
        Key(key, name, 0);
        RegCloseKey(key);
    }

    static wstring ValueText(DWORD type, const vector<BYTE>& d, DWORD size) {
        wstring s;
        const wchar_t* w = reinterpret_cast<const wchar_t*>(d.data());
        const size_t chars = size / sizeof(wchar_t);
        if (type == REG_SZ || type == REG_EXPAND_SZ || type == REG_MULTI_SZ) {
            s.assign(w, chars);
            while (!s.empty() && !s.back()) s.pop_back();
            for (auto& c : s) if (c < L' ') c = c ? L' ' : L'|';
        } else if (type == REG_DWORD && size >= 4) {
            DWORD v;
            memcpy(&v, d.data(), 4);
            wchar_t buf[48];
            swprintf_s(buf, L"%lu (0x%lX)", static_cast<unsigned long>(v), static_cast<unsigned long>(v));
            s = buf;
        } else if (type == REG_QWORD && size >= 8) {
            U64 v;
            memcpy(&v, d.data(), 8);
            s = std::to_wstring(v);
        } else {
            static const wchar_t hex[] = L"0123456789ABCDEF";
            s = L"binary, " + std::to_wstring(size) + L" bytes:";
            for (DWORD i = 0; i < size && i < 24; ++i) { s += L' '; s += hex[d[i] >> 4]; s += hex[d[i] & 15]; }
        }
        // Long values are shortened for display. The hash still reveals any change in the rest.
        const bool cut = s.size() > 200 || (type != REG_SZ && type != REG_EXPAND_SZ && type != REG_MULTI_SZ && size > 24);
        if (s.size() > 200) s.resize(200);
        if (cut) {
            wchar_t buf[32];
            swprintf_s(buf, L"... #%016llX", static_cast<unsigned long long>(HashBytes(d.data(), size)));
            s += buf;
        }
        return s;
    }

    void Key(HKEY key, const wstring& path, int depth) {
        if (Cancelled() || depth > 100 || SkipListed(kSkipKeys, Lower(path).c_str())) return;
        if (depth) Add(CatKey, path, L"");
        if (++keys_ % 5000 == 0) progress_(1, keys_);
        DWORD subs = 0, maxSub = 0, values = 0, maxName = 0, maxData = 0;
        if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subs, &maxSub, nullptr, &values, &maxName, &maxData, nullptr, nullptr) != ERROR_SUCCESS) return;
        {
            vector<wchar_t> name(static_cast<size_t>(maxName) + 2);
            vector<BYTE> data(static_cast<size_t>(maxData) + 2);
            for (DWORD i = 0;;) {
                DWORD n = static_cast<DWORD>(name.size()), size = static_cast<DWORD>(data.size()), type = 0;
                LONG rc = RegEnumValueW(key, i, name.data(), &n, nullptr, &type, data.data(), &size);
                if (rc == ERROR_MORE_DATA && data.size() < (64u << 20)) {           // it grew while we were reading
                    name.resize(16384);
                    data.resize(std::max<size_t>(data.size() * 2, static_cast<size_t>(size) + 2));
                    continue;
                }
                if (rc != ERROR_SUCCESS && rc != ERROR_MORE_DATA) break;
                if (rc == ERROR_SUCCESS) Add(CatValue, path + L"\x1f" + wstring(name.data(), n), ValueText(type, data, size));
                ++i;
            }
        }
        vector<wstring> names;
        for (DWORD i = 0;; ++i) {
            wchar_t name[256];
            DWORD n = 256;
            if (RegEnumKeyExW(key, i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            names.push_back(wstring(name, n));
        }
        for (const wstring& n : names) {
            HKEY sub;
            if (RegOpenKeyExW(key, n.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &sub) != ERROR_SUCCESS) continue;
            Key(sub, path + L"\\" + n, depth + 1);
            RegCloseKey(sub);
        }
    }
};

// --- snapshot files --------------------------------------------------------

static const char kSnapMagic[] = "PISNAP1\n", kSnapEnd[] = "PISNAPEND";

class SnapWriter {
public:
    explicit SnapWriter(const wstring& path) : h_(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    ~SnapWriter() { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }
    SnapWriter(const SnapWriter&) = delete;
    SnapWriter& operator=(const SnapWriter&) = delete;
    void Raw(const void* p, size_t n) {
        buf_.append(static_cast<const char*>(p), n);
        if (buf_.size() > (1u << 20)) Flush();
    }
    void Num(U64 v) { Raw(&v, sizeof v); }
    void Str(const std::string& s) { DWORD n = static_cast<DWORD>(s.size()); Raw(&n, sizeof n); Raw(s.data(), n); }
    bool Finish() { Flush(); return ok_ && h_ != INVALID_HANDLE_VALUE; }
private:
    void Flush() {
        DWORD done = 0;
        if (h_ == INVALID_HANDLE_VALUE || !WriteFile(h_, buf_.data(), static_cast<DWORD>(buf_.size()), &done, nullptr) || done != buf_.size()) ok_ = false;
        buf_.clear();
    }
    HANDLE h_;
    std::string buf_;
    bool ok_ = true;
};

class SnapReader {
public:
    SnapInfo info;
    explicit SnapReader(const wstring& path)
        : h_(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr)), buf_(1u << 20) {
        char magic[sizeof kSnapMagic - 1];
        std::string when, computer;
        U64 admin = 0;
        if (h_ == INVALID_HANDLE_VALUE || !Raw(magic, sizeof magic) || memcmp(magic, kSnapMagic, sizeof magic) != 0) return;
        if (!Str(when) || !Str(computer) || !Num(admin) || !Num(info.files) || !Num(info.registry) || !Num(info.other) || !Num(left_)) return;
        info.when = FromUtf8(when);
        info.computer = FromUtf8(computer);
        info.admin = admin != 0;
        info.valid = true;
    }
    ~SnapReader() { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }
    SnapReader(const SnapReader&) = delete;
    SnapReader& operator=(const SnapReader&) = delete;

    // False at the end or when the file is damaged; Complete() tells which.
    bool Next(Entry& e) {
        if (!left_) return false;
        if (!Raw(&e.cat, 1) || !Str(e.path) || !Str(e.data)) return false;
        --left_;
        return true;
    }
    bool Complete() {
        char end[sizeof kSnapEnd - 1];
        return info.valid && !left_ && Raw(end, sizeof end) && !memcmp(end, kSnapEnd, sizeof end);
    }
private:
    bool Raw(void* out, size_t n) {
        char* p = static_cast<char*>(out);
        while (n) {
            if (at_ == have_) {
                DWORD got = 0;
                if (!ReadFile(h_, buf_.data(), static_cast<DWORD>(buf_.size()), &got, nullptr) || !got) return false;
                at_ = 0;
                have_ = got;
            }
            size_t k = std::min(n, have_ - at_);
            memcpy(p, buf_.data() + at_, k);
            p += k; at_ += k; n -= k;
        }
        return true;
    }
    bool Num(U64& v) { return Raw(&v, sizeof v); }
    bool Str(std::string& s) {
        DWORD n = 0;
        if (!Raw(&n, sizeof n) || n > (1u << 20)) return false;
        s.resize(n);
        return !n || Raw(&s[0], n);
    }
    HANDLE h_;
    vector<char> buf_;
    size_t at_ = 0, have_ = 0;
    U64 left_ = 0;
};

static bool SaveSnapshot(const wstring& path, const Scanner& s) {
    wstring tmp = path + L".tmp";
    bool ok;
    {
        SnapWriter w(tmp);
        w.Raw(kSnapMagic, sizeof kSnapMagic - 1);
        w.Str(ToUtf8(s.info.when));
        w.Str(ToUtf8(s.info.computer));
        w.Num(s.info.admin);
        w.Num(s.info.files);
        w.Num(s.info.registry);
        w.Num(s.info.other);
        w.Num(s.entries.size());
        for (const Entry& e : s.entries) { w.Raw(&e.cat, 1); w.Str(e.path); w.Str(e.data); }
        w.Raw(kSnapEnd, sizeof kSnapEnd - 1);
        ok = w.Finish();
    }
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

// --- snapshot differences --------------------------------------------------

static wstring FileText(const std::string& data) {
    size_t bar = data.find('|');
    if (bar == std::string::npos) return FromUtf8(data);
    U64 t = strtoull(data.c_str() + bar + 1, nullptr, 10);
    return FormatCount(strtoull(data.c_str(), nullptr, 10)) + L" bytes, " + FileTimeText(t);
}

static std::string ParentOf(const Entry& e) {
    size_t p = e.path.rfind(e.cat == CatValue ? '\x1f' : '\\');
    return p == std::string::npos ? std::string() : e.path.substr(0, p);
}

// Next() yields the "before" entries in order; after must be sorted.
static ChangeSet DiffSnapshots(SnapReader& before, const vector<Entry>& after, const SnapInfo& now) {
    ChangeSet set;
    set.title = L"Changes from " + before.info.when + L" to " + now.when;
    if (before.info.computer != now.computer) set.note = L"Warning: these snapshots come from two different computers.";
    else if (before.info.admin != now.admin) set.note = L"Warning: only one snapshot was taken as administrator, so protected folders may look added or removed.";

    struct Delta { Entry a, b; char type; };
    vector<Delta> deltas;
    Entry old;
    bool more = before.Next(old);
    size_t i = 0;
    while (more || i < after.size()) {
        const bool takeOld = i == after.size() || (more && old < after[i]);
        const bool takeNew = !takeOld && (!more || after[i] < old);
        if (takeOld)      { deltas.push_back({ old, Entry(), '-' }); more = before.Next(old); }
        else if (takeNew) { deltas.push_back({ Entry(), after[i++], '+' }); }
        else {
            if (old.data != after[i].data) deltas.push_back({ old, after[i], '~' });
            ++i;
            more = before.Next(old);
        }
    }
    if (!before.Complete()) {
        set.error = L"The \"before\" snapshot is damaged. Take a new one.";
        return set;
    }

    // A new folder or key is only worth a line when nothing new inside it is listed.
    std::unordered_set<std::string> busy;
    for (const Delta& d : deltas) if (d.type != '~') busy.insert(d.type + ParentOf(d.type == '-' ? d.a : d.b));

    std::map<int, vector<Change>> groups;
    for (const Delta& d : deltas) {
        const Entry& e = d.type == '-' ? d.a : d.b;
        const int kind = d.type == '+' ? 0 : d.type == '~' ? 1 : 2;
        wstring path = FromUtf8(e.path);
        switch (e.cat) {
        case CatProgram: {
            auto split = [](const std::string& s) { wstring w = FromUtf8(s); size_t p = w.find(L'\x1f'); return p == wstring::npos ? std::make_pair(w, wstring()) : std::make_pair(w.substr(0, p), w.substr(p + 1)); };
            auto x = split(d.a.data), y = split(d.b.data);
            size_t slash = path.find(L'\\');
            wstring where = L"   " + path;
            AddChange(groups[0], d.type, d.type == '-' ? x.first : y.first, d.type == '+' ? L"" : x.second + where, d.type == '-' ? L"" : y.second + where);
            if (d.type != '-') {
                InstalledApp a;
                a.name = y.first;
                a.version = y.second;
                a.key = path.substr(slash + 1);
                a.wow32 = path.compare(0, slash, L"HKLM32") == 0;
                a.perUser = path.compare(0, slash, L"HKCU") == 0;
                set.programs.push_back(a);
            }
            break;
        }
        case CatService: AddChange(groups[10], d.type, path, FromUtf8(d.a.data), FromUtf8(d.b.data)); break;
        case CatTask:    AddChange(groups[20], d.type, path, FromUtf8(d.a.data), FromUtf8(d.b.data)); break;
        case CatFile:    AddChange(groups[30 + kind], d.type, path, d.type == '+' ? L"" : FileText(d.a.data), d.type == '-' ? L"" : FileText(d.b.data)); break;
        case CatFolder:  if (!busy.count(d.type + e.path)) AddChange(groups[40], d.type, path, L"", L""); break;
        case CatValue: {
            size_t p = path.find(L'\x1f');
            wstring name = p == wstring::npos ? L"" : path.substr(p + 1);
            AddChange(groups[50 + kind], d.type, path.substr(0, p) + L" : " + (name.empty() ? L"(Default)" : name), FromUtf8(d.a.data), FromUtf8(d.b.data));
            break;
        }
        case CatKey:     if (!busy.count(d.type + e.path)) AddChange(groups[60], d.type, path, L"", L""); break;
        default: break;
        }
    }
    static const struct { int id; const wchar_t* title; } titles[] = {
        { 0, L"Programs" }, { 10, L"Services and drivers" }, { 20, L"Scheduled tasks" }, { 30, L"Files added" }, { 31, L"Files changed" }, { 32, L"Files removed" },
        { 40, L"Empty folders" }, { 50, L"Registry values added" }, { 51, L"Registry values changed" }, { 52, L"Registry values removed" }, { 60, L"Empty registry keys" },
    };
    for (auto& t : titles) AddGroup(set, t.title, groups[t.id]);
    return set;
}

// ---------------------------------------------------------------------------
// What the page and the command line use
// ---------------------------------------------------------------------------

bool ReadTable(const wstring& path, const vector<wstring>& transforms, const wstring& name, TableData& out) {
    MsiHandle db;
    wstring error;
    bool bad = false;
    return OpenMsi(path, transforms, db, error, bad) && MsiSelect(db, L"SELECT * FROM `" + name + L"`", out);
}

SnapInfo ReadSnapInfo(const wstring& file) { return SnapReader(file).info; }

wstring TakeSnapshot(const wstring& file, const CancelFlag& cancel, const Progress& progress, SnapInfo& info) {
    Scanner scan(cancel, progress);
    if (!scan.Run()) return L"Snapshot cancelled.";
    info = scan.info;
    return SaveSnapshot(file, scan) ? wstring() : L"The snapshot could not be saved. Check the free space on your profile drive.";
}

wstring CompareWithNow(const wstring& file, const CancelFlag& cancel, const Progress& progress, SnapInfo& info, ChangeSet& set) {
    Scanner scan(cancel, progress);
    if (!scan.Run()) return L"Snapshot cancelled.";
    info = scan.info;
    SnapReader before(file);
    if (!before.info.valid) return L"The \"before\" snapshot could not be read. Take a new one.";
    set = DiffSnapshots(before, scan.entries, scan.info);
    return set.error;
}
}

// Without a window, for scripts. Returns 0 done, 1 a package or snapshot could not be read,
// 2 wrong arguments, 3 the output could not be written.
int InspectReport(const InspectJob& j) {
    using namespace pkg;
    try {
        if (!j.snapshot.empty()) {
            SnapInfo info;
            return TakeSnapshot(j.snapshot, nullptr, [](int, U64) {}, info).empty() ? 0 : 3;
        }
        if (j.report.empty() || (j.file.empty() && j.diffA.empty())) return 2;
        wstring text;
        bool ok = true;
        if (!j.diffA.empty()) {
            SnapReader a(j.diffA), b(j.diffB);
            vector<Entry> after;
            Entry e;
            if (b.info.valid) while (b.Next(e)) after.push_back(e);
            if (!a.info.valid || !b.Complete()) return 1;
            const ChangeSet set = DiffSnapshots(a, after, b.info);
            ok = set.error.empty();
            text = ChangeText(set);
        } else {
            InspectOptions opts;
            opts.transforms = j.transforms;
            const std::unique_ptr<Package> p = Inspect(j.file, nullptr, opts);
            ok = p->error.empty();
            if (j.compare.empty()) text = BuildReport(*p, false);
            else {
                const ChangeSet set = ComparePackages(*p, *Inspect(j.compare, nullptr, InspectOptions()));
                ok = set.error.empty();
                text = ChangeText(set);
            }
        }
        if (!WriteText(j.report, text, CREATE_ALWAYS, true)) return 3;
        return ok ? 0 : 1;
    } catch (const std::exception&) {
        return 1;
    }
}
