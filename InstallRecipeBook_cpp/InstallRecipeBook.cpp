// InstallRecipeBook.cpp - How to install each title, for each site and department.
//
// Keeps the media path, installer settings, prerequisites, known problems and
// verification steps for software that is installed by hand.
//
// Recipes live in one plain-text JSON file, which can be on a network share.
// Every save re-reads the file under a lock and changes only one recipe, so two
// copies of the program can use the same file. It never runs an installer.
//
// License keys are encrypted with AES-256-GCM. The key comes from a passphrase
// (PBKDF2-SHA256, 600,000 rounds), so the file works on any PC and any account.
//
//   InstallRecipeBook.exe [words to search for]
//
// Build: open InstallRecipeBook.vcxproj, or run build.bat from an
//        "x64 Native Tools Command Prompt for VS".

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <objbase.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "resource.h"

#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "dwmapi.lib")
#endif

using std::wstring;
using std::vector;

static const wchar_t kAppName[] = L"Install Recipe Book";
static const wchar_t kVersion[] = L"1.1.1";
static const wchar_t kAuthor[]  = L"Glenn Madine";

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static wstring Lower(wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}
static wstring Trim(const wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}
static vector<wstring> Lines(const wstring& s) {
    vector<wstring> v;
    wstring cur;
    for (wchar_t c : s) {
        if (c == L'\n') { v.push_back(cur); cur.clear(); }
        else if (c != L'\r') cur += c;
    }
    if (!cur.empty()) v.push_back(cur);
    return v;
}
// Line endings: \n in memory and in the file, \r\n in text boxes and on the clipboard.
static wstring ToCrLf(const wstring& s) {
    wstring r;
    for (wchar_t c : s) { if (c == L'\r') continue; if (c == L'\n') r += L'\r'; r += c; }
    return r;
}
static wstring ToLf(const wstring& s) {
    wstring r;
    for (wchar_t c : s) if (c != L'\r') r += c;
    return r;
}
static std::string ToUtf8(const wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string r(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &r[0], n, nullptr, nullptr);
    return r;
}
static wstring FromUtf8(const std::string& s) {
    if (s.empty()) return wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    wstring r(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &r[0], n);
    return r;
}
static wstring ErrorText(DWORD e) {
    wchar_t b[300] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, b, 300, nullptr);
    wstring t = Trim(b);
    return t.empty() ? L"Error " + std::to_wstring(e) : t;
}
// Returns 0, or a Windows error code.
static DWORD ReadWhole(const wstring& path, std::string& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    out.clear();
    vector<char> buf(65536);
    DWORD got = 0, e = 0;
    for (;;) {
        if (!ReadFile(f, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) { e = GetLastError(); break; }
        if (!got) break;
        out.append(buf.data(), got);
        if (out.size() > 64u * 1024 * 1024) { e = ERROR_FILE_TOO_LARGE; break; }
    }
    CloseHandle(f);
    return e;
}
static DWORD WriteWhole(const wstring& path, const std::string& data) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD put = 0, e = 0;
    if (!WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &put, nullptr) || !FlushFileBuffers(f)) e = GetLastError();
    else if (put != data.size()) e = ERROR_DISK_FULL;
    CloseHandle(f);
    return e;
}
static bool SameTime(const FILETIME& a, const FILETIME& b) { return CompareFileTime(&a, &b) == 0; }
static FILETIME FileTimeOf(const wstring& f) {
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    if (!GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &a)) return FILETIME{};
    return a.ftLastWriteTime;
}
static wstring DateText(const SYSTEMTIME& t) {
    wchar_t b[16];
    swprintf(b, 16, L"%04d-%02d-%02d", t.wYear, t.wMonth, t.wDay);
    return b;
}
static wstring Today() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    return DateText(t);
}

// ---------------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------------

class JsonReader {
public:
    explicit JsonReader(const wstring& s) : s_(s) {}
    bool Fail(const wchar_t* what) {
        if (error_.empty()) error_ = L"line " + std::to_wstring(1 + std::count(s_.begin(), s_.begin() + static_cast<std::ptrdiff_t>(std::min(i_, s_.size())), L'\n')) + L": " + what;
        return false;
    }
    const wstring& Error() const { return error_; }
    wchar_t Peek() { while (i_ < s_.size() && iswspace(s_[i_])) ++i_; return i_ < s_.size() ? s_[i_] : L'\0'; }
    bool Take(wchar_t c) { if (Peek() != c) return false; ++i_; return true; }
    bool AtEnd() { return Peek() == L'\0'; }
    bool String(wstring& out) {
        out.clear();
        if (!Take(L'"')) return Fail(L"expected text in quotes");
        for (; i_ < s_.size(); ++i_) {
            wchar_t c = s_[i_];
            if (c == L'"') { ++i_; return true; }
            if (c == L'\n') return Fail(L"missing closing quote");
            if (c != L'\\') { out += c; continue; }
            if (++i_ >= s_.size()) break;
            switch (s_[i_]) {
            case L'n': out += L'\n'; break;
            case L't': out += L'\t'; break;
            case L'r': out += L'\r'; break;
            case L'b': case L'f': break;
            case L'"': case L'\\': case L'/': out += s_[i_]; break;
            case L'u': {
                wstring h = s_.substr(i_ + 1, 4);
                if (h.size() != 4 || h.find_first_not_of(L"0123456789abcdefABCDEF") != wstring::npos) return Fail(L"bad \\u code");
                if (h != L"0000") out += static_cast<wchar_t>(wcstoul(h.c_str(), nullptr, 16));       // text boxes stop at a zero
                i_ += 4;
                break;
            }
            default: return Fail(L"a single \\ must be written as \\\\");
            }
        }
        return Fail(L"missing closing quote");
    }
    // Calls 'each' for every key. It must read the value.
    bool Object(const std::function<bool(const wstring&)>& each) {
        if (!Take(L'{')) return Fail(L"expected {");
        if (Take(L'}')) return true;
        do {
            wstring k;
            if (!String(k)) return false;
            if (!Take(L':')) return Fail(L"expected : after a name");
            if (!each(k)) return false;
        } while (Take(L','));
        return Take(L'}') || Fail(L"expected , or }");
    }
    bool Array(const std::function<bool()>& each) {
        if (!Take(L'[')) return Fail(L"expected [");
        if (Take(L']')) return true;
        do { if (!each()) return false; } while (Take(L','));
        return Take(L']') || Fail(L"expected , or ]");
    }
    // Reads any value and returns its exact source text.
    bool Raw(wstring& out) {
        const wchar_t c = Peek();
        const size_t from = i_;
        bool ok;
        wstring t;
        if (++depth_ > 50) return Fail(L"nested too deeply");
        if (c == L'"') ok = String(t);
        else if (c == L'{') ok = Object([&](const wstring&) { return Raw(t); });
        else if (c == L'[') ok = Array([&] { return Raw(t); });
        else {
            while (i_ < s_.size() && (iswalnum(s_[i_]) || s_[i_] == L'-' || s_[i_] == L'+' || s_[i_] == L'.')) ++i_;
            ok = i_ > from || Fail(L"expected a value");
        }
        --depth_;
        out = s_.substr(from, i_ - from);
        return ok;
    }
    // A string, or a bare number or word taken as text.
    bool Text(wstring& out) {
        const wchar_t c = Peek();
        if (c == L'"') return String(out);
        if (c == L'{' || c == L'[') return Fail(L"expected text");
        if (!Raw(out)) return false;
        if (out == L"null") out.clear();
        return true;
    }
private:
    const wstring& s_;
    size_t i_ = 0;
    int depth_ = 0;
    wstring error_;
};
static wstring Quote(const wstring& s) {
    wstring r = L"\"";
    for (wchar_t c : s) {
        if (c == L'"' || c == L'\\') { r += L'\\'; r += c; }
        else if (c == L'\n') r += L"\\n";
        else if (c == L'\t') r += L"\\t";
        else if (c < 32) { wchar_t b[8]; swprintf(b, 8, L"\\u%04x", static_cast<unsigned>(c)); r += b; }
        else r += c;
    }
    return r + L"\"";
}

// ---------------------------------------------------------------------------
// Encryption
// ---------------------------------------------------------------------------

typedef vector<unsigned char> Bytes;
static const wchar_t kEncMark[] = L"enc1:";             // enc1: + base64(12-byte nonce, data, 16-byte tag)
static const wchar_t kMethod[] = L"PBKDF2-SHA256, AES-256-GCM";
static const char kPurpose[] = "InstallRecipeBook license keys v1";
static const char kCheckText[] = "InstallRecipeBook passphrase check";
enum { kNonce = 12, kTag = 16, kKeySize = 32, kRounds = 600000, kMinRounds = 100000, kMaxRounds = 10000000, kMinPass = 12 };

static ULONG Len(size_t n) { return static_cast<ULONG>(n); }
static wstring Base64(const Bytes& b) {
    if (b.empty()) return wstring();
    DWORD n = 0;
    CryptBinaryToStringW(b.data(), Len(b.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &n);
    vector<wchar_t> t(static_cast<size_t>(n) + 1);
    if (!CryptBinaryToStringW(b.data(), Len(b.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, t.data(), &n)) return wstring();
    return t.data();
}
static bool FromBase64(const wstring& s, Bytes& out) {
    DWORD n = 0;
    out.clear();
    if (s.empty() || !CryptStringToBinaryW(s.c_str(), Len(s.size()), CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr)) return false;
    out.resize(n);
    if (!CryptStringToBinaryW(s.c_str(), Len(s.size()), CRYPT_STRING_BASE64, out.data(), &n, nullptr, nullptr)) return false;
    out.resize(n);
    return true;
}
static bool RandomBytes(Bytes& b) { return BCRYPT_SUCCESS(BCryptGenRandom(nullptr, b.data(), Len(b.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG)); }
static void Wipe(std::string& s) { if (!s.empty()) SecureZeroMemory(&s[0], s.size()); s.clear(); }
static void Wipe(wstring& s) { if (!s.empty()) SecureZeroMemory(&s[0], s.size() * sizeof(wchar_t)); s.clear(); }
static void Wipe(Bytes& b) { if (!b.empty()) SecureZeroMemory(b.data(), b.size()); b.clear(); }

static bool DeriveKey(const wstring& passphrase, const Bytes& salt, int rounds, Bytes& key) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG))) return false;
    std::string pw = ToUtf8(passphrase);
    Bytes saltCopy = salt;
    key.assign(kKeySize, 0);
    bool ok = BCRYPT_SUCCESS(BCryptDeriveKeyPBKDF2(alg, reinterpret_cast<PUCHAR>(&pw[0]), Len(pw.size()), saltCopy.data(), Len(saltCopy.size()),
                                                   static_cast<ULONGLONG>(rounds), key.data(), Len(key.size()), 0));
    BCryptCloseAlgorithmProvider(alg, 0);
    Wipe(pw);
    if (!ok) Wipe(key);
    return ok;
}
// Encrypts or decrypts in one go. When decrypting, false also means "wrong key" or "altered data".
static bool AesGcm(bool encrypt, const Bytes& key, Bytes nonce, Bytes& tag, Bytes in, Bytes& out) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE k = nullptr;
    bool ok = false;
    Bytes keyCopy = key, purpose(kPurpose, kPurpose + sizeof kPurpose - 1);
    if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0)) &&
        BCRYPT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)), sizeof BCRYPT_CHAIN_MODE_GCM, 0)) &&
        BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(alg, &k, nullptr, 0, keyCopy.data(), Len(keyCopy.size()), 0))) {
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = nonce.data();
        info.cbNonce = Len(nonce.size());
        info.pbTag = tag.data();
        info.cbTag = Len(tag.size());
        info.pbAuthData = purpose.data();
        info.cbAuthData = Len(purpose.size());
        out.assign(in.size(), 0);
        ULONG done = 0;
        ok = BCRYPT_SUCCESS(encrypt ? BCryptEncrypt(k, in.data(), Len(in.size()), &info, nullptr, 0, out.data(), Len(out.size()), &done, 0)
                                    : BCryptDecrypt(k, in.data(), Len(in.size()), &info, nullptr, 0, out.data(), Len(out.size()), &done, 0)) && done == in.size();
    }
    if (k) BCryptDestroyKey(k);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    Wipe(keyCopy);
    Wipe(in);
    if (!ok) Wipe(out);
    return ok;
}
static bool IsEncrypted(const wstring& s) { return s.compare(0, 5, kEncMark) == 0; }
static bool EncryptText(const Bytes& key, const wstring& plain, wstring& out) {
    std::string utf = ToUtf8(plain);
    Bytes nonce(kNonce), tag(kTag), body;
    if (utf.empty() || key.size() != kKeySize || !RandomBytes(nonce)) return false;
    const bool ok = AesGcm(true, key, nonce, tag, Bytes(utf.begin(), utf.end()), body);
    Wipe(utf);
    if (!ok) return false;
    Bytes all = nonce;
    all.insert(all.end(), body.begin(), body.end());
    all.insert(all.end(), tag.begin(), tag.end());
    out = kEncMark + Base64(all);
    return true;
}
static bool DecryptText(const Bytes& key, const wstring& stored, wstring& plain) {
    Bytes all, body;
    if (!IsEncrypted(stored) || key.size() != kKeySize || !FromBase64(stored.substr(5), all) || all.size() <= kNonce + kTag) return false;
    Bytes nonce(all.begin(), all.begin() + kNonce), tag(all.end() - kTag, all.end());
    if (!AesGcm(false, key, nonce, tag, Bytes(all.begin() + kNonce, all.end() - kTag), body)) return false;
    std::string utf(body.begin(), body.end());
    plain = FromUtf8(utf);
    Wipe(utf);
    Wipe(body);
    return true;
}

// Saved in the recipe file. Holds no secret: only what is needed to turn the passphrase into the key.
struct Crypt {
    wstring method, salt, check;            // salt blank = no passphrase set yet
    int rounds = 0;
    bool Usable() const { return method == kMethod && rounds >= kMinRounds && rounds <= kMaxRounds; }
};
static bool MakeCrypt(const wstring& passphrase, Crypt& c, Bytes& key) {
    Bytes salt(16);
    c = Crypt();
    c.method = kMethod;
    c.rounds = kRounds;
    if (!RandomBytes(salt) || !DeriveKey(passphrase, salt, c.rounds, key) || !EncryptText(key, FromUtf8(kCheckText), c.check)) return false;
    c.salt = Base64(salt);
    return true;
}
static bool KeyFits(const Crypt& c, const Bytes& key) {
    wstring t;
    return DecryptText(key, c.check, t) && t == FromUtf8(kCheckText);
}
static bool OpenCrypt(const Crypt& c, const wstring& passphrase, Bytes& key) {
    Bytes salt;
    if (c.Usable() && FromBase64(c.salt, salt) && DeriveKey(passphrase, salt, c.rounds, key) && KeyFits(c, key)) return true;
    Wipe(key);
    return false;
}

// ---------------------------------------------------------------------------
// Recipes
// ---------------------------------------------------------------------------

enum Field { fTitle, fVersion, fSite, fDept, fMedia, fInstaller, fSettings, fPrereq, fProblems, fVerify, fNotes, fKeys, fCount };
struct FieldInfo { const wchar_t* key; const wchar_t* label; bool multi; };
static const FieldInfo kField[fCount] = {
    { L"title",         L"Title",                         false },
    { L"version",       L"Version",                       false },
    { L"site",          L"Site",                          false },
    { L"department",    L"Department",                    false },
    { L"mediaPath",     L"Media path",                    false },
    { L"installer",     L"Installer to run",              false },
    { L"settings",      L"Settings to enter",             true },
    { L"prerequisites", L"Before you start",              true },
    { L"knownProblems", L"Known problems",                true },
    { L"verify",        L"How to verify",                 true },
    { L"notes",         L"Notes",                         true },
    { L"licenseKeys",   L"License keys (encrypted)",      true },     // held as stored in the file, not as readable text
};

struct Recipe {
    wstring id;
    wstring f[fCount];
    wstring updated, updatedBy, lastUsed;
    int timesUsed = 0;
    vector<std::pair<wstring, wstring>> extra;      // anything we don't know, kept as it was
};
struct Book {
    vector<Recipe> recipes;
    Crypt crypt;
    vector<std::pair<wstring, wstring>> extra;
};
static bool SameText(const Recipe& a, const Recipe& b) {
    for (int i = 0; i < fKeys; ++i) if (a.f[i] != b.f[i]) return false;
    return true;
}
static bool SameFields(const Recipe& a, const Recipe& b) { return SameText(a, b) && a.f[fKeys] == b.f[fKeys]; }
static wstring NameOf(const Recipe& r) {
    wstring s = r.f[fTitle];
    if (!r.f[fVersion].empty()) s += L" " + r.f[fVersion];
    wstring where = r.f[fSite];
    if (!r.f[fDept].empty()) where += (where.empty() ? L"" : L", ") + r.f[fDept];
    return where.empty() ? s : s + L" (" + where + L")";
}
static wstring NewId() {
    GUID g = {};
    wchar_t b[40];
    if (FAILED(CoCreateGuid(&g)) || !StringFromGUID2(g, b, 40)) return std::to_wstring(GetTickCount64());
    return wstring(b + 1, 36);
}

static bool ParseBook(const wstring& text, Book& book, wstring& error) {
    book = Book();
    if (Trim(text).empty()) return true;
    JsonReader j(text);
    auto recipe = [&]() -> bool {
        Recipe r;
        bool ok = j.Object([&](const wstring& k) -> bool {
            for (int i = 0; i < fCount; ++i)
                if (k == kField[i].key) {
                    if (!j.Text(r.f[i])) return false;
                    r.f[i] = ToLf(r.f[i]);
                    if (!kField[i].multi) { for (wchar_t& c : r.f[i]) if (c == L'\n' || c == L'\t') c = L' '; r.f[i] = Trim(r.f[i]); }
                    return true;
                }
            if (k == L"id") return j.Text(r.id);
            if (k == L"updated") return j.Text(r.updated);
            if (k == L"updatedBy") return j.Text(r.updatedBy);
            if (k == L"lastUsed") return j.Text(r.lastUsed);
            wstring v;
            if (k == L"timesUsed") { if (!j.Text(v)) return false; r.timesUsed = std::max(0, _wtoi(v.c_str())); return true; }
            if (!j.Raw(v)) return false;
            r.extra.push_back({ k, v });
            return true;
        });
        if (ok) book.recipes.push_back(r);
        return ok;
    };
    bool found = false;
    bool ok = j.Object([&](const wstring& k) -> bool {
        if (k == L"recipes") { found = true; return j.Array(recipe); }
        wstring v;
        if (k == L"encryption")
            return j.Object([&](const wstring& n) -> bool {
                if (!j.Text(v)) return false;
                if (n == L"method") book.crypt.method = v;
                else if (n == L"rounds") book.crypt.rounds = _wtoi(v.c_str());
                else if (n == L"salt") book.crypt.salt = v;
                else if (n == L"check") book.crypt.check = v;
                return true;
            });
        if (!j.Raw(v)) return false;
        book.extra.push_back({ k, v });
        return true;
    });
    if (ok && !j.AtEnd()) ok = j.Fail(L"unexpected text after the end");
    if (ok && !found) ok = j.Fail(L"this isn't a recipe file (no \"recipes\" list)");
    if (!ok) { error = j.Error(); return false; }
    // Recipes added by hand may lack an id, or be copies with the same id. The replacement has to
    // come out the same on every read, so that a later save finds the right recipe.
    std::map<wstring, int> used;
    for (const Recipe& r : book.recipes) if (!r.id.empty()) used[r.id] = 0;
    for (Recipe& r : book.recipes) {
        const wstring base = r.id.empty() ? L"hand-" + r.f[fTitle] + L"|" + r.f[fVersion] + L"|" + r.f[fSite] + L"|" + r.f[fDept] : r.id;
        if (!r.id.empty() && used[r.id]++ == 0) continue;       // the first with this id keeps it
        wstring id = base;
        for (int n = 2; used.count(id); ++n) id = base + L"#" + std::to_wstring(n);
        used[id] = 1;
        r.id = id;
    }
    return true;
}
static wstring BookText(const Book& b) {
    wstring t = L"{\n";
    bool format = false;
    for (const auto& e : b.extra) { t += L"  " + Quote(e.first) + L": " + e.second + L",\n"; format = format || e.first == L"format"; }
    if (!format) t += L"  \"format\": 1,\n";
    if (!b.crypt.salt.empty())
        t += L"  \"encryption\": { \"method\": " + Quote(b.crypt.method) + L", \"rounds\": " + std::to_wstring(b.crypt.rounds)
           + L", \"salt\": " + Quote(b.crypt.salt) + L", \"check\": " + Quote(b.crypt.check) + L" },\n";
    t += L"  \"recipes\": [";
    for (size_t i = 0; i < b.recipes.size(); ++i) {
        const Recipe& r = b.recipes[i];
        t += i ? L",\n    {\n" : L"\n    {\n";
        t += L"      \"id\": " + Quote(r.id);
        for (int k = 0; k < fCount; ++k) t += L",\n      " + Quote(kField[k].key) + L": " + Quote(r.f[k]);
        t += L",\n      \"updated\": " + Quote(r.updated) + L",\n      \"updatedBy\": " + Quote(r.updatedBy);
        t += L",\n      \"lastUsed\": " + Quote(r.lastUsed) + L",\n      \"timesUsed\": " + std::to_wstring(r.timesUsed);
        for (const auto& e : r.extra) t += L",\n      " + Quote(e.first) + L": " + e.second;
        t += L"\n    }";
    }
    return t + (b.recipes.empty() ? L"]\n}\n" : L"\n  ]\n}\n");
}

// Every word, or "phrase in quotes", has to appear somewhere in the recipe.
static bool Matches(const Recipe& r, const wstring& search) {
    wstring all;
    for (int i = 0; i < fKeys; ++i) all += Lower(r.f[i]) + L"\n";
    wstring cur;
    bool quoted = false;
    for (wchar_t c : Lower(search) + L"\n") {
        if (c == L'"') quoted = !quoted;
        else if (c != L'\n' && (quoted || !iswspace(c))) { cur += c; continue; }
        if (!cur.empty() && all.find(cur) == wstring::npos) return false;
        cur.clear();
    }
    return true;
}
// "License server: 27000@lic01" -> "27000@lic01". Also takes "name = value".
static wstring ValueOfLine(const wstring& line) {
    size_t eq = line.find(L'='), colon = line.find(L':');
    if (colon == 1 && iswalpha(line[0])) colon = wstring::npos;              // a path such as C:\Temp
    if (colon != wstring::npos && line.compare(colon, 3, L"://") == 0) colon = wstring::npos;
    if (colon != wstring::npos && colon + 1 < line.size() && !iswspace(line[colon + 1])) {
        // Without a space after it, a colon can be part of the value: 00:1A:2B:3C:4D:5E, 10:30, lic01.corp.com:27000
        const wstring before = Trim(line.substr(0, colon)), after = Trim(line.substr(colon + 1));
        const bool hex = before.size() == 2 && before.find_first_not_of(L"0123456789abcdefABCDEF") == wstring::npos;
        const bool number = before.find_first_not_of(L"0123456789") == wstring::npos;
        const bool port = after.find_first_not_of(L"0123456789") == wstring::npos && before.find_first_of(L"0123456789.@") != wstring::npos;
        if (hex || number || port) colon = wstring::npos;
    }
    size_t at = std::min(eq, colon);                                        // npos is the largest value
    if (at == wstring::npos || at == 0) return Trim(line);
    wstring v = Trim(line.substr(at + 1));
    return v.find_first_not_of(L'=') == wstring::npos ? Trim(line) : v;     // nothing after it, or a key ending in = or ==
}
// Finds "word: value" or "word = value" in the readable fields.
static bool HasLabeled(const Recipe& r, const vector<const wchar_t*>& word) {
    for (int i = 0; i < fKeys; ++i)
        for (const wstring& raw : Lines(r.f[i])) {
            wstring l = Lower(raw);
            for (const wchar_t* w : word) {
                const size_t n = wcslen(w);
                for (size_t at = l.find(w); at != wstring::npos; at = l.find(w, at + 1)) {
                    if (at && iswalnum(l[at - 1])) continue;
                    size_t p = at + n;
                    while (p < l.size() && l[p] == L' ') ++p;
                    if (p < l.size() && (l[p] == L':' || l[p] == L'=') && !Trim(l.substr(p + 1)).empty()) return true;
                }
            }
        }
    return false;
}
static bool LooksSecret(const Recipe& r) { return HasLabeled(r, { L"password", L"passwd", L"pwd", L"passphrase", L"pin" }); }
static bool LooksLikeKey(const Recipe& r) {
    return HasLabeled(r, { L"license key", L"licence key", L"license code", L"license number", L"product key", L"serial", L"serial number", L"serial no", L"serial key",
                           L"activation key", L"activation code", L"cd key" });
}
// License keys are left out, since this text usually goes into a ticket or a chat.
static wstring RecipeText(const Recipe& r) {
    wstring t = NameOf(r) + L"\n";
    for (int i = fMedia; i < fKeys; ++i) {
        if (r.f[i].empty()) continue;
        if (!kField[i].multi) { t += wstring(kField[i].label) + L": " + r.f[i] + L"\n"; continue; }
        t += L"\n" + wstring(kField[i].label) + L":\n";
        for (const wstring& l : Lines(r.f[i])) t += L"  " + l + L"\n";
    }
    if (!r.f[fKeys].empty()) t += L"\nLicense keys: in Install Recipe Book\n";
    return ToCrLf(t);
}
enum class KeyCompare { None, Same, Different, Locked };
static wstring CompareText(const Recipe& a, const Recipe& b, KeyCompare keys) {
    wstring t = L"A: " + NameOf(a) + L"\nB: " + NameOf(b) + L"\n", same;
    for (int i = 0; i < fKeys; ++i) {
        if (a.f[i] == b.f[i]) { if (!a.f[i].empty()) same += (same.empty() ? L"" : L", ") + wstring(kField[i].label); continue; }
        t += L"\n" + wstring(kField[i].label) + L"\n";
        if (!kField[i].multi) {
            t += L"  A: " + (a.f[i].empty() ? wstring(L"(blank)") : a.f[i]) + L"\n  B: " + (b.f[i].empty() ? wstring(L"(blank)") : b.f[i]) + L"\n";
            continue;
        }
        vector<wstring> la = Lines(a.f[i]), lb = Lines(b.f[i]);
        auto only = [&](const vector<wstring>& x, vector<wstring> y, const wchar_t* tag) {
            bool any = false;
            for (const wstring& l : x) {
                if (Trim(l).empty()) continue;
                auto it = std::find_if(y.begin(), y.end(), [&](const wstring& o) { return Trim(o) == Trim(l); });
                if (it != y.end()) { y.erase(it); continue; }
                t += wstring(L"  Only in ") + tag + L": " + Trim(l) + L"\n";
                any = true;
            }
            return any;
        };
        bool d1 = only(la, lb, L"A"), d2 = only(lb, la, L"B");
        if (!d1 && !d2) t += L"  Same lines, but in a different order or spacing\n";
    }
    if (keys != KeyCompare::None)
        t += L"\nLicense keys\n  " + wstring(a.f[fKeys].empty() ? L"Only B has any" : b.f[fKeys].empty() ? L"Only A has any" : keys == KeyCompare::Same ? L"The same in both"
             : keys == KeyCompare::Different ? L"Different" : L"Both have some. Show one of them first to compare.") + L"\n";
    if (SameText(a, b) && (keys == KeyCompare::None || keys == KeyCompare::Same)) t += L"\nThese two recipes are identical.\n";
    else if (!same.empty()) t += L"\nThe same in both: " + same + L"\n";
    return ToCrLf(t);
}

// ---------------------------------------------------------------------------
// Settings and the recipe file
// ---------------------------------------------------------------------------

struct Settings {
    bool dark = true;
    int width = 1240, height = 800;
    bool maximized = false;
    wstring recipeFile;                     // blank = Recipes.json next to the settings
    wstring savedKey, savedSalt;            // the remembered key, protected by Windows for this account, and the file it fits
};
static Settings g_set;
static bool g_setBroken = false;            // the file has a typo: leave it alone

static wstring SettingsFolder() {
    wchar_t b[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", b, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L".";
    wstring d = wstring(b) + L"\\InstallRecipeBook";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}
static wstring SettingsFile() { return SettingsFolder() + L"\\InstallRecipeBook.json"; }
static wstring RecipeFile() { return g_set.recipeFile.empty() ? SettingsFolder() + L"\\Recipes.json" : g_set.recipeFile; }

static Settings g_base;                     // as last read or written, to tell what this copy has changed

// Returns 0, a Windows error code, or ERROR_INVALID_DATA for a typo.
static DWORD ReadSettings(Settings& s) {
    std::string raw;
    DWORD e = ReadWhole(SettingsFile(), raw);
    if (e) return e;
    if (raw.compare(0, 3, "\xEF\xBB\xBF") == 0) raw.erase(0, 3);
    wstring text = FromUtf8(raw);
    JsonReader j(text);
    const bool ok = j.Object([&](const wstring& k) -> bool {
        wstring v;
        if (!j.Text(v)) return false;
        if (k == L"theme") s.dark = Lower(v) != L"light";
        else if (k == L"width") s.width = std::min(10000, std::max(760, _wtoi(v.c_str())));
        else if (k == L"height") s.height = std::min(10000, std::max(560, _wtoi(v.c_str())));
        else if (k == L"maximized") s.maximized = v == L"true";
        else if (k == L"recipeFile") s.recipeFile = Trim(v);
        else if (k == L"savedKey") s.savedKey = v;
        else if (k == L"savedSalt") s.savedSalt = v;
        return true;
    });
    return ok ? 0 : static_cast<DWORD>(ERROR_INVALID_DATA);
}
// Writes only what this copy changed, so that two open copies don't undo each other's settings.
static void SaveSettings() {
    if (g_setBroken) return;
    Settings s;
    const DWORD e = ReadSettings(s);
    if (e == ERROR_FILE_NOT_FOUND) s = g_set;
    else if (e) return;
    if (g_set.dark != g_base.dark) s.dark = g_set.dark;
    if (g_set.width != g_base.width) s.width = g_set.width;
    if (g_set.height != g_base.height) s.height = g_set.height;
    if (g_set.maximized != g_base.maximized) s.maximized = g_set.maximized;
    if (g_set.recipeFile != g_base.recipeFile) s.recipeFile = g_set.recipeFile;
    if (g_set.savedKey != g_base.savedKey || g_set.savedSalt != g_base.savedSalt) { s.savedKey = g_set.savedKey; s.savedSalt = g_set.savedSalt; }
    wstring j = wstring(L"{\r\n  \"theme\": \"") + (s.dark ? L"dark" : L"light") + L"\",\r\n  \"width\": " + std::to_wstring(s.width)
        + L",\r\n  \"height\": " + std::to_wstring(s.height) + L",\r\n  \"maximized\": " + (s.maximized ? L"true" : L"false")
        + L",\r\n  \"recipeFile\": " + Quote(s.recipeFile)
        + L",\r\n  \"savedKey\": " + Quote(s.savedKey) + L",\r\n  \"savedSalt\": " + Quote(s.savedSalt) + L"\r\n}\r\n";
    wstring f = SettingsFile(), tmp = f + L".tmp";
    if (WriteWhole(tmp, ToUtf8(j)) == 0 && MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING)) g_base = g_set;
}
static void LoadSettings() {
    Settings s;
    const DWORD e = ReadSettings(s);
    if (e == ERROR_FILE_NOT_FOUND) { SaveSettings(); return; }
    if (e) g_setBroken = true;
    else g_set = g_base = s;
}

static Book g_book;
static FILETIME g_bookTime = {};
static wstring g_bookError;                 // not blank = the file couldn't be read, so nothing may be written

// The key in use, and the salt of the recipe file it belongs to.
struct OpenKey { Bytes key; wstring salt; };
static OpenKey g_key;
static bool KeyIsFor(const Crypt& c) { return !g_key.key.empty() && !c.salt.empty() && g_key.salt == c.salt; }

static void RememberKey() {
    Bytes salt;
    if (!FromBase64(g_key.salt, salt)) return;
    DATA_BLOB in = { Len(g_key.key.size()), g_key.key.data() }, extra = { Len(salt.size()), salt.data() }, out = {};
    if (!CryptProtectData(&in, L"Install Recipe Book", &extra, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return;
    g_set.savedKey = Base64(Bytes(out.pbData, out.pbData + out.cbData));
    g_set.savedSalt = g_key.salt;
    LocalFree(out.pbData);
    SaveSettings();
}
static void ForgetKey() { g_set.savedKey.clear(); g_set.savedSalt.clear(); SaveSettings(); }
static bool RecallKey(const Crypt& c) {
    Settings now;                           // another open copy may have remembered it since
    if (!g_setBroken && ReadSettings(now) == 0) {
        g_set.savedKey = g_base.savedKey = now.savedKey;
        g_set.savedSalt = g_base.savedSalt = now.savedSalt;
    }
    Bytes salt, blob;
    if (g_set.savedSalt != c.salt || !FromBase64(c.salt, salt) || !FromBase64(g_set.savedKey, blob)) return false;
    DATA_BLOB in = { Len(blob.size()), blob.data() }, extra = { Len(salt.size()), salt.data() }, out = {};
    if (!CryptUnprotectData(&in, nullptr, &extra, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    Bytes key(out.pbData, out.pbData + out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    if (!c.Usable() || !KeyFits(c, key)) return false;
    g_key.key = key;
    g_key.salt = c.salt;
    return true;
}

static wstring ReadBook(const wstring& file, Book& b, FILETIME& when, std::string* rawOut = nullptr) {
    std::string raw;
    when = FileTimeOf(file);                // taken first: a change during the read is noticed later
    DWORD e = ReadWhole(file, raw);
    if (e == ERROR_FILE_NOT_FOUND) { b = Book(); if (rawOut) rawOut->clear(); return wstring(); }
    if (e) return L"Can't read " + file + L": " + ErrorText(e);
    if (rawOut) *rawOut = raw;
    if (raw.compare(0, 3, "\xEF\xBB\xBF") == 0) raw.erase(0, 3);
    if (!raw.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.c_str(), static_cast<int>(raw.size()), nullptr, 0))
        return file + L" isn't saved as UTF-8. Open it in Notepad, choose Save As, and pick UTF-8 as the encoding.";
    wstring err;
    if (!ParseBook(FromUtf8(raw), b, err)) return L"There's a mistake in " + file + L", " + err;
    return wstring();
}
static void LoadBook() {
    Book b;
    FILETIME t;
    g_bookError = ReadBook(RecipeFile(), b, t);
    if (g_bookError.empty()) g_book = b;
    else g_book = Book();
    g_bookTime = t;
}
// The only way recipes are written. Locks the file, re-reads it, lets 'change' edit the fresh
// copy, and swaps the new file in. 'change' can return a message to call the save off.
static bool g_freshBackup = false;          // the old backup holds readable keys, so replace it as well
static wstring ChangeBook(const std::function<wstring(Book&)>& change) {
    g_freshBackup = false;
    const wstring file = RecipeFile(), lockName = file + L".lock", tmp = file + L".tmp", bak = file + L".bak";
    HANDLE lock = INVALID_HANDLE_VALUE;
    DWORD e = 0;
    for (int i = 0; i < 30; ++i) {
        lock = CreateFileW(lockName.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (lock != INVALID_HANDLE_VALUE) break;
        e = GetLastError();
        if (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED && e != ERROR_DELETE_PENDING) break;
        Sleep(100);
    }
    if (lock == INVALID_HANDLE_VALUE)
        return e == ERROR_SHARING_VIOLATION ? L"Someone else is saving right now. Try again in a moment." : L"Can't write to " + file + L": " + ErrorText(e);
    Book b;
    FILETIME t;
    std::string raw;
    wstring msg = ReadBook(file, b, t, &raw);
    if (msg.empty() && raw.empty() && !g_book.recipes.empty())
        msg = file + L" has disappeared or is empty, so nothing was saved. Put it back, or press F5 to start a new one.";
    if (msg.empty()) msg = change(b);
    if (msg.empty() && KeyIsFor(b.crypt))   // encrypt any keys that were typed into the file by hand
        for (Recipe& r : b.recipes) {
            wstring sealed;
            if (r.f[fKeys].empty() || IsEncrypted(r.f[fKeys])) continue;
            if (!EncryptText(g_key.key, r.f[fKeys], sealed)) { msg = L"Couldn't encrypt the license keys for " + NameOf(r) + L". Nothing was saved."; break; }
            r.f[fKeys] = sealed;
            g_freshBackup = true;
        }
    if (msg.empty()) {
        // Keep one backup, made before the first change of each day.
        FILETIME bt = FileTimeOf(bak), lt = {};
        SYSTEMTIME st = {};
        FileTimeToLocalFileTime(&bt, &lt);
        FileTimeToSystemTime(&lt, &st);
        e = 0;
        if (!raw.empty() && DateText(st) != Today()) e = WriteWhole(bak, raw);
        if (!e) e = WriteWhole(tmp, ToUtf8(BookText(b)));
        for (int i = 0; !e; ++i) {          // a virus scanner or backup can hold the file for a moment
            if (MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) break;
            const DWORD err = GetLastError();
            if (i >= 20 || (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION)) e = err;
            else Sleep(100);
        }
        if (e) { DeleteFileW(tmp.c_str()); msg = L"Couldn't save " + file + L": " + ErrorText(e); }
        else {
            if (g_freshBackup) WriteWhole(bak, ToUtf8(BookText(b)));
            g_book = b;
            g_bookTime = FileTimeOf(file);
            g_bookError.clear();
        }
    }
    CloseHandle(lock);
    return msg;
}
static Recipe* FindIn(Book& b, const wstring& id) {
    for (Recipe& r : b.recipes) if (r.id == id) return &r;
    return nullptr;
}

// ---------------------------------------------------------------------------
// User interface
// ---------------------------------------------------------------------------

struct Theme { COLORREF bg, panel, input, text, muted, accent, onAccent, line, button, selected; };
static const Theme kDark  = { RGB(30, 32, 36), RGB(39, 42, 47), RGB(22, 24, 27), RGB(230, 232, 235), RGB(155, 161, 170), RGB(86, 168, 245), RGB(12, 24, 38), RGB(62, 66, 73), RGB(52, 56, 63), RGB(38, 79, 120) };
static const Theme kLight = { RGB(243, 244, 246), RGB(250, 250, 251), RGB(255, 255, 255), RGB(28, 31, 35), RGB(94, 100, 109), RGB(0, 95, 184), RGB(255, 255, 255), RGB(208, 212, 218), RGB(229, 232, 236), RGB(196, 222, 245) };
static const Theme& T() { return g_set.dark ? kDark : kLight; }

enum {
    idSearch = 100, idList, idNew, idDuplicate, idDelete, idTheme, idFile, idAbout, idExit,
    idEdit, idUsed, idCopyAll, idSave, idCancel, idOpenMedia, idCompare, idShowKeys,
    idFindKey, idReload,
    idField = 200, idCopyField = 300,
    idmOpenFile = 400, idmDefaultFile, idmShowFile, idmLock, idmForget, idmNewPass, idmEncryptPlain
};
enum { colTitle, colVersion, colSite, colDept, colUsed, colCount };
static const wchar_t* kHead[colCount] = { L"Title", L"Version", L"Site", L"Department", L"Last used" };
static const int kWide[colCount] = { 142, 66, 80, 94, 84 };

static HINSTANCE g_inst;
static HWND g_wnd, g_search, g_list, g_new, g_dup, g_del, g_theme, g_file, g_about, g_exit, g_edit, g_used, g_copyAll, g_save, g_cancel, g_openMedia, g_compare, g_showKeys;
static HWND g_box[fCount], g_copy[fCount];
static RECT g_labelAt[fCount], g_metaAt;
static HFONT g_font, g_bold;
static HBRUSH g_bgBrush, g_panelBrush, g_inputBrush;
static int g_dpi = 96;
static HWND g_lastFocus;
static vector<Recipe> g_view;               // what the list shows
static int g_sortCol = colTitle;
static bool g_sortDown = false;
static bool g_editing = false, g_isNew = false, g_quiet = false;
static Recipe g_cur;                        // the recipe in the form, as last loaded
static bool g_haveCur = false;
static wstring g_status;
static bool g_keysShown = false;            // the license keys are readable on screen
static bool g_keysEditing = false;          // and can be typed in
static wstring g_keysWas;                   // what they were before editing
static wstring g_editSalt;                  // which passphrase g_cur's keys were encrypted with

static int S(int v) { return MulDiv(v, g_dpi, 96); }
static wstring WindowText(HWND h) {
    int n = GetWindowTextLengthW(h);
    vector<wchar_t> b(static_cast<size_t>(n) + 1);
    GetWindowTextW(h, b.data(), n + 1);
    return b.data();
}
static bool HighContrast() {
    HIGHCONTRASTW hc = { sizeof hc, 0, nullptr };
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}
static void SetStatus(const wstring& s) {
    g_status = s;
    RECT r;
    GetClientRect(g_wnd, &r);
    r.top = r.bottom - S(30);
    InvalidateRect(g_wnd, &r, FALSE);
}
static wstring CountText() {
    if (!g_bookError.empty()) return g_bookError;
    const size_t all = g_book.recipes.size(), n = g_view.size();
    if (!all) return L"No recipes yet. Press New to add the first one.";
    wstring s = n == all ? std::to_wstring(all) : std::to_wstring(n) + L" of " + std::to_wstring(all);
    return s + (all == 1 ? L" recipe" : L" recipes") + L".  Select two to compare them.";
}
// Disabling or hiding the control that has the focus would leave the keyboard dead.
static void MoveFocusFrom(HWND c) {
    if (GetFocus() == c) SetFocus(g_list);
    if (g_lastFocus == c) g_lastFocus = g_list;
}
static void Enable(HWND c, bool on) {
    if (!on) MoveFocusFrom(c);
    EnableWindow(c, on);
    InvalidateRect(c, nullptr, FALSE);
}
static void Show(HWND c, bool on) {
    if (!on) MoveFocusFrom(c);
    ShowWindow(c, on ? SW_SHOWNA : SW_HIDE);
}
static vector<int> SelectedRows() {
    vector<int> v;
    for (int i = -1; (i = ListView_GetNextItem(g_list, i, LVNI_SELECTED)) >= 0;)
        if (i < static_cast<int>(g_view.size())) v.push_back(i);
    return v;
}
static Recipe FromForm() {
    Recipe r = g_cur;
    for (int i = 0; i < fKeys; ++i) {       // license keys are handled when saving
        wstring t = ToLf(WindowText(g_box[i]));
        if (!kField[i].multi) t = Trim(t);
        else while (!t.empty() && iswspace(t.back())) t.pop_back();
        r.f[i] = t;
    }
    return r;
}
static wstring KeysInForm() {
    wstring t = ToLf(WindowText(g_box[fKeys]));
    while (!t.empty() && iswspace(t.back())) t.pop_back();
    return t;
}
static bool Dirty() {
    if (!g_editing) return false;
    if (g_keysEditing && KeysInForm() != g_keysWas) return true;
    Recipe r = FromForm();
    for (int i = 0; i < fKeys; ++i) {
        wstring was = g_cur.f[i];
        while (!was.empty() && iswspace(was.back())) was.pop_back();
        if (r.f[i] != (kField[i].multi ? was : Trim(was))) return true;
    }
    return false;
}

static void UpdateButtons() {
    const bool comparing = !g_editing && SelectedRows().size() == 2, ok = g_bookError.empty(), one = g_haveCur && !comparing;
    Show(g_compare, comparing);
    for (int i = 0; i < fCount; ++i) {
        Show(g_box[i], !comparing);
        Show(g_copy[i], !comparing && !g_editing);
        SendMessageW(g_box[i], EM_SETREADONLY, !(g_editing && (i != fKeys || g_keysEditing)), 0);
        Enable(g_copy[i], one && !g_cur.f[i].empty());
    }
    Show(g_openMedia, !comparing && !g_editing);
    Enable(g_openMedia, one && !g_cur.f[fMedia].empty());
    const bool hasKeys = !g_cur.f[fKeys].empty();
    Show(g_showKeys, !comparing && !g_keysEditing);
    SetWindowTextW(g_showKeys, g_editing ? (hasKeys ? L"Change" : L"Add") : g_keysShown ? L"Hide" : L"Show");
    Enable(g_showKeys, g_editing || (one && hasKeys));
    for (HWND c : { g_edit, g_used, g_copyAll }) Show(c, !g_editing);
    for (HWND c : { g_save, g_cancel }) Show(c, g_editing);
    Enable(g_edit, one && ok);
    Enable(g_used, one && ok);
    Enable(g_copyAll, one || comparing);
    SetWindowTextW(g_copyAll, comparing ? L"Copy comparison" : L"Copy recipe");
    Enable(g_new, !g_editing && ok);
    Enable(g_dup, !g_editing && ok && one);
    Enable(g_del, !g_editing && ok && one);
    Enable(g_file, !g_editing);
    SendMessageW(g_search, EM_SETREADONLY, g_editing, 0);
    InvalidateRect(g_wnd, nullptr, TRUE);
}
static void FillForm() {
    for (int i = 0; i < fCount; ++i) {
        wstring t = g_haveCur ? ToCrLf(g_cur.f[i]) : wstring();
        if (i == fKeys && !t.empty()) t = wstring(16, L'\x2022');     // hidden until asked for
        if (WindowText(g_box[i]) != t) SetWindowTextW(g_box[i], t.c_str());
    }
}
static KeyCompare CompareKeys(const Recipe& a, const Recipe& b) {
    const wstring &x = a.f[fKeys], &y = b.f[fKeys];
    if (x.empty() && y.empty()) return KeyCompare::None;
    if (x.empty() || y.empty()) return KeyCompare::Different;
    wstring p = x, q = y;
    if (IsEncrypted(x) || IsEncrypted(y)) {
        if (!KeyIsFor(g_book.crypt)) return KeyCompare::Locked;
        if ((IsEncrypted(x) && !DecryptText(g_key.key, x, p)) || (IsEncrypted(y) && !DecryptText(g_key.key, y, q))) return KeyCompare::Locked;
    }
    const bool same = p == q;
    Wipe(p);
    Wipe(q);
    return same ? KeyCompare::Same : KeyCompare::Different;
}
static void ShowSelection() {
    g_keysShown = g_keysEditing = false;
    vector<int> sel = SelectedRows();
    g_haveCur = sel.size() == 1;
    if (g_haveCur) g_cur = g_view[static_cast<size_t>(sel[0])];
    else g_cur = Recipe();
    if (sel.size() == 2) {
        const Recipe &a = g_view[static_cast<size_t>(sel[0])], &b = g_view[static_cast<size_t>(sel[1])];
        SetWindowTextW(g_compare, CompareText(a, b, CompareKeys(a, b)).c_str());
    }
    FillForm();
    UpdateButtons();
}
static wstring ColumnText(const Recipe& r, int c) {
    switch (c) {
    case colTitle: return r.f[fTitle];
    case colVersion: return r.f[fVersion];
    case colSite: return r.f[fSite];
    case colDept: return r.f[fDept];
    default: return r.lastUsed;
    }
}
// Puts text in natural order, so that version 9 comes before version 10.
static int CompareNatural(const wstring& a, const wstring& b) {
    int r = CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS, a.c_str(), -1, b.c_str(), -1, nullptr, nullptr, 0);
    return r ? r - CSTR_EQUAL : _wcsicmp(a.c_str(), b.c_str());
}
static void SelectId(const wstring& id) {
    g_quiet = true;
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    for (size_t i = 0; i < g_view.size(); ++i)
        if (g_view[i].id == id) {
            ListView_SetItemState(g_list, static_cast<int>(i), LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(g_list, static_cast<int>(i), FALSE);
        }
    g_quiet = false;
}
static void RefreshList(const wstring& keepId) {
    const wstring search = WindowText(g_search);
    g_view.clear();
    for (const Recipe& r : g_book.recipes) if (Matches(r, search)) g_view.push_back(r);
    std::stable_sort(g_view.begin(), g_view.end(), [](const Recipe& a, const Recipe& b) {
        int c = CompareNatural(ColumnText(a, g_sortCol), ColumnText(b, g_sortCol));
        if (c) return g_sortDown ? c > 0 : c < 0;
        for (int k = 0; k < colDept + 1; ++k) if ((c = CompareNatural(ColumnText(a, k), ColumnText(b, k))) != 0) return c < 0;
        return false;
    });
    g_quiet = true;
    ListView_SetItemCountEx(g_list, static_cast<int>(g_view.size()), 0);
    g_quiet = false;
    SelectId(keepId);
    InvalidateRect(g_list, nullptr, TRUE);
    InvalidateRect(ListView_GetHeader(g_list), nullptr, TRUE);       // the sort arrow
    ShowSelection();
    SetStatus(CountText());
}
static void Reload() {
    wstring id = g_haveCur ? g_cur.id : wstring();
    LoadBook();
    RefreshList(id);
}
static void ReloadIfChanged() {
    if (g_editing) return;                  // a save will check for changes itself
    if (!SameTime(FileTimeOf(RecipeFile()), g_bookTime)) Reload();
}

static int Ask(const wstring& text, UINT flags) { return MessageBoxW(g_wnd, text.c_str(), kAppName, flags); }

// ---- Passphrase ----

struct PassAsk { bool create; const Crypt* crypt; wstring intro; Crypt made; OpenKey result; bool remember; };

static INT_PTR CALLBACK PassProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    PassAsk* a = reinterpret_cast<PassAsk*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG:
        a = reinterpret_cast<PassAsk*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, l);
        SetDlgItemTextW(d, IDC_INTRO, a->intro.c_str());
        for (int id : { IDC_PASS1, IDC_PASS2 }) SendDlgItemMessageW(d, id, EM_SETLIMITTEXT, 256, 0);
        if (!a->create) for (int id : { IDC_PASS2, IDC_LABEL2 }) ShowWindow(GetDlgItem(d, id), SW_HIDE);
        CheckDlgButton(d, IDC_REMEMBER, a->remember ? BST_CHECKED : BST_UNCHECKED);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, 0); return TRUE; }
        if (LOWORD(w) == IDOK && a) {
            wstring p1 = WindowText(GetDlgItem(d, IDC_PASS1)), p2 = WindowText(GetDlgItem(d, IDC_PASS2));
            const wchar_t* problem = nullptr;
            HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            if (a->create) {
                if (p1.size() < kMinPass) problem = L"Use at least 12 characters. A few random words work well.";
                else if (p1 != p2) problem = L"The two don't match.";
                else if (!MakeCrypt(p1, a->made, a->result.key)) problem = L"Windows couldn't set up the encryption.";
                else a->result.salt = a->made.salt;
            } else {
                if (!OpenCrypt(*a->crypt, p1, a->result.key)) problem = L"That isn't the right passphrase.";
                else a->result.salt = a->crypt->salt;
            }
            SetCursor(old);
            Wipe(p1);
            Wipe(p2);
            if (problem) {
                SetDlgItemTextW(d, IDC_PROBLEM, problem);
                SetFocus(GetDlgItem(d, IDC_PASS1));
                SendDlgItemMessageW(d, IDC_PASS1, EM_SETSEL, 0, -1);
                return TRUE;
            }
            a->remember = IsDlgButtonChecked(d, IDC_REMEMBER) == BST_CHECKED;
            EndDialog(d, 1);
            return TRUE;
        }
        return FALSE;
    default: return FALSE;
    }
}
static bool AskPass(PassAsk& a) {
    const HWND focus = GetFocus();
    const bool ok = DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_PASS), g_wnd, PassProc, reinterpret_cast<LPARAM>(&a)) == 1;
    if (focus && IsWindowVisible(focus) && IsWindowEnabled(focus)) SetFocus(focus);
    return ok;
}
static void UseKey(const PassAsk& a) {
    g_key = a.result;
    if (a.remember) RememberKey();
    else if (g_set.savedSalt == a.result.salt) ForgetKey();
}
static const wchar_t kNewPassIntro[] = L"Choose a passphrase for the license keys in this recipe file. Anyone who needs the keys has to know it. "
                                       L"There is no way to recover the keys without it, so keep it somewhere safe.";
// Makes sure g_key fits the recipe file, asking for the passphrase if needed.
static bool Unlock() {
    if (KeyIsFor(g_book.crypt)) return true;
    if (g_book.crypt.salt.empty() && std::any_of(g_book.recipes.begin(), g_book.recipes.end(), [](const Recipe& r) { return IsEncrypted(r.f[fKeys]); })) {
        Ask(L"The \"encryption\" line is missing from the recipe file, so its license keys can't be opened. Put that line back from Recipes.json.bak or another copy of the file.", MB_OK | MB_ICONERROR);
        return false;
    }
    if (g_book.crypt.salt.empty()) {        // first use: choose a passphrase
        PassAsk a = { true, nullptr, kNewPassIntro, Crypt(), OpenKey(), false };
        if (!AskPass(a)) return false;
        const OpenKey before = g_key;
        g_key = a.result;
        wstring msg = ChangeBook([&](Book& b) -> wstring {
            if (!b.crypt.salt.empty()) return L"Someone else has just set a passphrase for this file. Press F5, then use theirs.";
            b.crypt = a.made;
            return wstring();
        });
        if (!msg.empty()) { g_key = before; SetStatus(msg); Ask(msg, MB_OK | MB_ICONERROR); return false; }
        UseKey(a);
        return true;
    }
    if (!g_book.crypt.Usable()) { Ask(L"These license keys were encrypted in a way this version doesn't understand.", MB_OK | MB_ICONERROR); return false; }
    if (RecallKey(g_book.crypt)) return true;
    const Crypt c = g_book.crypt;
    PassAsk a = { false, &c, L"Enter the passphrase for the license keys in this recipe file.", Crypt(), OpenKey(), false };
    if (!AskPass(a)) return false;
    UseKey(a);
    return KeyIsFor(g_book.crypt);
}
// Gets the readable keys of the current recipe.
static bool ReadKeys(wstring& out) {
    const wstring stored = g_cur.f[fKeys];
    out.clear();
    if (stored.empty()) return true;
    if (!IsEncrypted(stored)) { out = stored; return true; }       // typed into the file by hand
    if (!Unlock()) return false;
    if (DecryptText(g_key.key, g_cur.f[fKeys], out)) return true;  // g_cur may have been reloaded while asking
    SetStatus(L"These license keys can't be decrypted. The file may have been altered.");
    return false;
}
static void ShowKeys() {
    if (g_editing) {                        // the button says Change or Add
        if (!Unlock()) return;
        if (g_isNew && g_editSalt.empty()) g_editSalt = g_key.salt;
        wstring t;
        if (!ReadKeys(t)) return;
        g_keysWas = t;
        while (!g_keysWas.empty() && iswspace(g_keysWas.back())) g_keysWas.pop_back();
        SetWindowTextW(g_box[fKeys], ToCrLf(t).c_str());
        Wipe(t);
        g_keysEditing = true;
        UpdateButtons();
        SetFocus(g_box[fKeys]);
        return;
    }
    if (!g_haveCur) return;
    if (g_keysShown) { g_keysShown = false; FillForm(); }
    else {
        const wstring id = g_cur.id;
        wstring t;
        if (!ReadKeys(t) || !g_haveCur || g_cur.id != id) return;
        g_keysShown = true;
        SetWindowTextW(g_box[fKeys], ToCrLf(t).c_str());
        Wipe(t);
    }
    UpdateButtons();
}
static void LockKeys() {
    Wipe(g_key.key);
    g_key.salt.clear();
}
static void ChangePassphrase() {
    const Crypt c = g_book.crypt;
    PassAsk was = { false, &c, L"First enter the current passphrase.", Crypt(), OpenKey(), false };
    if (!AskPass(was)) return;
    PassAsk now = { true, nullptr, kNewPassIntro, Crypt(), OpenKey(), g_set.savedSalt == c.salt };
    if (!AskPass(now)) return;
    const OpenKey before = g_key;
    g_key = now.result;
    wstring msg = ChangeBook([&](Book& b) -> wstring {
        if (b.crypt.salt != c.salt) return L"Someone else has just changed the passphrase. Yours wasn't changed.";
        for (Recipe& r : b.recipes) {
            if (!IsEncrypted(r.f[fKeys])) continue;
            wstring t, sealed;
            if (!DecryptText(was.result.key, r.f[fKeys], t) || !EncryptText(now.result.key, t, sealed))
                return L"The keys for " + NameOf(r) + L" can't be decrypted, so the passphrase wasn't changed.";
            Wipe(t);
            r.f[fKeys] = sealed;
        }
        b.crypt = now.made;
        g_freshBackup = true;               // the old backup still opens with the old passphrase
        return wstring();
    });
    if (!msg.empty()) { g_key = before; LoadBook(); }
    else {
        if (g_set.savedSalt == c.salt) ForgetKey();
        UseKey(now);
    }
    RefreshList(g_haveCur ? g_cur.id : wstring());
    SetStatus(msg.empty() ? L"The passphrase has been changed. Everyone who uses this file needs the new one." : msg);
}
static size_t PlainKeyCount() {
    return static_cast<size_t>(std::count_if(g_book.recipes.begin(), g_book.recipes.end(), [](const Recipe& r) { return !r.f[fKeys].empty() && !IsEncrypted(r.f[fKeys]); }));
}

static void StartEdit(bool isNew, int focus) {
    g_editing = true;
    g_isNew = isNew;
    g_keysShown = g_keysEditing = false;
    g_keysWas.clear();
    g_editSalt = g_book.crypt.salt;
    FillForm();
    UpdateButtons();
    SetFocus(g_box[focus]);
    SendMessageW(g_box[focus], EM_SETSEL, 0, kField[focus].multi ? 0 : -1);
    SetStatus(isNew ? L"New recipe. Press Save (Ctrl+S) when you're done." : L"Editing. Press Save (Ctrl+S) when you're done.");
}
static void NewRecipe() {
    SelectId(L"");
    g_cur = Recipe();
    g_haveCur = true;
    FillForm();
    StartEdit(true, fTitle);
}
static void DuplicateRecipe() {
    if (!g_haveCur) return;
    Recipe r;                               // same instructions, no history
    for (int i = 0; i < fCount; ++i) r.f[i] = g_cur.f[i];
    SelectId(L"");
    g_cur = r;
    FillForm();
    StartEdit(true, fSite);
    SetStatus(L"Copy of " + NameOf(r) + L". Change what's different, then press Save (Ctrl+S).");
}
static wstring g_backTo;                    // what to select if an edit is cancelled
static void EndEdit(const wstring& select) {
    g_editing = g_isNew = g_keysEditing = false;
    Wipe(g_keysWas);
    SetFocus(g_list);
    RefreshList(select);
}
static bool SaveEdit() {
    Recipe r = FromForm();
    if (r.f[fTitle].empty()) { SetStatus(L"Give the recipe a title first."); SetFocus(g_box[fTitle]); return false; }
    wstring keys = g_keysEditing ? KeysInForm() : wstring();
    const bool keysChanged = g_keysEditing && keys != g_keysWas;
    if (LooksLikeKey(r) && Ask(L"This looks like it has a license key outside the License keys box, where it would be saved as plain text.\n\nSave it anyway? Choose No to move it.", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return false;
    if (LooksSecret(r) && Ask(L"This looks like it contains a password. Recipes are saved as plain text that anyone with access to the file can read.\n\nSave it anyway?", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return false;
    if (keysChanged) {
        r.f[fKeys].clear();
        if (!keys.empty() && (!Unlock() || !EncryptText(g_key.key, keys, r.f[fKeys]))) { SetStatus(L"Not saved: the license keys couldn't be encrypted."); return false; }
        Wipe(keys);
    }
    wchar_t user[256] = L"";
    DWORD n = 256;
    GetUserNameW(user, &n);
    r.updated = Today();
    r.updatedBy = user;
    if (g_isNew) r.id = NewId();
    const Recipe was = g_cur;
    bool overwrite = false;
    for (;;) {
        wstring conflict;
        wstring msg = ChangeBook([&](Book& b) -> wstring {
            Recipe* p = FindIn(b, r.id);
            // A new passphrase re-encrypts every key, which isn't a conflict in itself.
            if (!g_isNew && !overwrite && (!p || !SameText(*p, was) || (keysChanged && p->f[fKeys] != was.f[fKeys] && b.crypt.salt == g_editSalt))) {
                conflict = p ? L"This recipe was changed" + (p->updatedBy.empty() ? wstring() : L" by " + p->updatedBy) + L" while you were editing it.\n\nReplace that version with yours?"
                             : wstring(L"This recipe was deleted while you were editing it.\n\nSave yours anyway?");
                return L"conflict";
            }
            if (!keysChanged && p) r.f[fKeys] = p->f[fKeys];
            else if (IsEncrypted(r.f[fKeys]) && b.crypt.salt != (keysChanged ? g_key.salt : g_editSalt)) {
                g_book.crypt = b.crypt;
                return keysChanged ? L"The passphrase was changed while you were editing. Press Save again and enter the new one."
                                   : L"The passphrase was changed while you were editing, so the copied license keys no longer fit. Press Change to enter them again.";
            }
            if ((LooksLikeKey(was) && !LooksLikeKey(r)) || (LooksSecret(was) && !LooksSecret(r))) g_freshBackup = true;
            if (p) { r.lastUsed = p->lastUsed; r.timesUsed = p->timesUsed; r.extra = p->extra; *p = r; }
            else b.recipes.push_back(r);
            return wstring();
        });
        if (!conflict.empty()) {
            // The lock is released while we ask.
            if (Ask(conflict, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) { SetStatus(L"Not saved. Your changes are still here."); return false; }
            overwrite = true;
            continue;
        }
        if (!msg.empty()) { SetStatus(msg); Ask(msg + L"\n\nYour changes are still here.", MB_OK | MB_ICONERROR); return false; }
        break;
    }
    if (!Matches(r, WindowText(g_search))) { g_quiet = true; SetWindowTextW(g_search, L""); g_quiet = false; }
    EndEdit(r.id);
    SetStatus(L"Saved " + NameOf(r) + L".");
    return true;
}
static void CancelEdit() {
    if (Dirty() && Ask(L"Throw away your changes?", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
    LoadBook();
    EndEdit(g_backTo);
}
static void DeleteRecipe() {
    if (!g_haveCur || g_editing || !g_bookError.empty()) return;
    const Recipe r = g_cur;
    if (Ask(L"Delete the recipe for " + NameOf(r) + L"?", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    bool changed = false;
    wstring msg = ChangeBook([&](Book& b) -> wstring {
        for (size_t i = 0; i < b.recipes.size(); ++i)
            if (b.recipes[i].id == r.id) {
                if (!SameFields(b.recipes[i], r)) { changed = true; return L"Not deleted: this recipe was changed by someone else. Here is the new version."; }
                b.recipes.erase(b.recipes.begin() + static_cast<std::ptrdiff_t>(i));
                break;
            }
        return wstring();
    });
    if (changed) LoadBook();
    RefreshList(msg.empty() ? L"" : r.id);
    SetStatus(msg.empty() ? L"Deleted " + NameOf(r) + L"." : msg);
}
static void MarkUsed() {
    if (!g_haveCur || g_editing) return;
    const wstring id = g_cur.id;
    wstring msg = ChangeBook([&](Book& b) -> wstring {
        Recipe* p = FindIn(b, id);
        if (!p) return L"This recipe has been deleted by someone else.";
        p->lastUsed = Today();
        ++p->timesUsed;
        return wstring();
    });
    if (!msg.empty()) LoadBook();
    RefreshList(id);
    SetStatus(msg.empty() ? L"Marked as used today." : msg);
}

// 'secret' keeps the text out of the Windows clipboard history (Win+V) and cloud clipboard.
static bool CopyText(const wstring& t, bool secret = false) {
    bool ok = false;
    for (int i = 0; i < 5 && !ok; ++i) {
        ok = OpenClipboard(g_wnd) != FALSE;
        if (!ok) Sleep(30);                 // remote sessions often hold it briefly
    }
    if (!ok) return false;
    ok = false;
    EmptyClipboard();
    const size_t cb = (t.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, cb)) {
        if (void* p = GlobalLock(h)) {
            memcpy(p, t.c_str(), cb);
            GlobalUnlock(h);
            ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
        }
        if (!ok) GlobalFree(h);
    }
    if (ok && secret)
        for (const wchar_t* name : { L"ExcludeClipboardContentFromMonitorProcessing", L"CanIncludeInClipboardHistory", L"CanUploadToCloudClipboard" })
            if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD)))
                if (!SetClipboardData(RegisterClipboardFormatW(name), h)) GlobalFree(h);
    CloseClipboard();
    return ok;
}
static void CopyWithStatus(const wstring& t, const wstring& what, bool secret = false) {
    SetStatus(CopyText(t, secret) ? L"Copied " + what : L"The clipboard is busy, so nothing was copied. Try again.");
}
// Double-clicking a line in "Settings to enter" or in the shown license keys copies only its value.
static void CopyLineValue(HWND h, LPARAM at) {
    int line = HIWORD(SendMessageW(h, EM_CHARFROMPOS, 0, at));
    int start = static_cast<int>(SendMessageW(h, EM_LINEINDEX, static_cast<WPARAM>(line), 0));
    // Work from the text itself, since long lines are wrapped on screen.
    wstring all = WindowText(h);
    if (start < 0 || all.empty()) return;
    size_t a = std::min(static_cast<size_t>(start), all.size());
    while (a > 0 && all[a - 1] != L'\n') --a;
    size_t b = all.find(L'\r', a);
    wstring v = ValueOfLine(all.substr(a, b == wstring::npos ? wstring::npos : b - a));
    if (v.empty()) return;
    SendMessageW(h, EM_SETSEL, a, b == wstring::npos ? all.size() : b);
    const bool secret = h == g_box[fKeys];
    CopyWithStatus(v, secret ? wstring(L"the license key.") : L"\"" + v + L"\"", secret);
}
// Opens the folder that holds the media. Never runs anything from it.
static void OpenMedia() {
    wstring p = g_cur.f[fMedia];
    if (p.size() > 1 && p.front() == L'"' && p.back() == L'"') p = p.substr(1, p.size() - 2);
    const bool unc = p.compare(0, 2, L"\\\\") == 0, drive = p.size() > 2 && iswalpha(p[0]) && p[1] == L':' && p[2] == L'\\';
    if ((!unc && !drive) || p.find(L'"') != wstring::npos) { SetStatus(L"The media path has to start with \\\\server\\share or a drive letter."); return; }
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    DWORD a = GetFileAttributesW(p.c_str()), e = GetLastError();
    SetCursor(old);
    if (a == INVALID_FILE_ATTRIBUTES) { SetStatus(L"Can't open " + p + L": " + ErrorText(e)); return; }
    wstring args = (a & FILE_ATTRIBUTE_DIRECTORY ? L"\"" : L"/select,\"") + p + L"\"";
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(g_wnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32) SetStatus(L"Couldn't open File Explorer.");
}
static void UseFile(const wstring& f) {
    g_set.recipeFile = f;
    SaveSettings();
    g_haveCur = false;
    LoadBook();
    RefreshList(L"");
    if (g_bookError.empty()) SetStatus(L"Using " + RecipeFile() + L".  " + CountText());
}
static void FileMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, RecipeFile().c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, idmOpenFile, L"Use a different recipe file, or create one...");
    AppendMenuW(m, g_set.recipeFile.empty() ? MF_STRING | MF_GRAYED : MF_STRING, idmDefaultFile, L"Go back to my own recipe file");
    AppendMenuW(m, MF_STRING, idmShowFile, L"Show the file in File Explorer");
    const Crypt& c = g_book.crypt;
    const size_t plain = PlainKeyCount();
    const bool ok = g_bookError.empty();
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, KeyIsFor(c) ? MF_STRING : MF_STRING | MF_GRAYED, idmLock, L"Lock the license keys");
    AppendMenuW(m, g_set.savedKey.empty() ? MF_STRING | MF_GRAYED : MF_STRING, idmForget, L"Lock, and forget the passphrase on this PC");
    AppendMenuW(m, ok && !c.salt.empty() ? MF_STRING : MF_STRING | MF_GRAYED, idmNewPass, L"Change the passphrase...");
    if (plain && ok) AppendMenuW(m, MF_STRING, idmEncryptPlain, (L"Encrypt plain-text license keys (" + std::to_wstring(plain) + L")").c_str());
    RECT r;
    GetWindowRect(g_file, &r);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_BOTTOMALIGN, r.left, r.top, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (cmd == idmDefaultFile) UseFile(L"");
    else if (cmd == idmLock || cmd == idmForget) {
        LockKeys();
        if (cmd == idmForget) ForgetKey();
        ShowSelection();
        SetStatus(cmd == idmLock && g_set.savedSalt == c.salt && !c.salt.empty() ? L"Locked, but the passphrase is still remembered on this PC." : L"Locked. The passphrase is needed to see the license keys.");
    }
    else if (cmd == idmNewPass) ChangePassphrase();
    else if (cmd == idmEncryptPlain) {
        const wstring id = g_haveCur ? g_cur.id : wstring();
        if (!Unlock()) return;
        wstring msg = PlainKeyCount() ? ChangeBook([](Book&) { return wstring(); }) : wstring();      // every save encrypts them
        RefreshList(id);
        SetStatus(msg.empty() ? L"All license keys are encrypted." : msg);
    }
    else if (cmd == idmShowFile) ShellExecuteW(g_wnd, L"open", L"explorer.exe", (L"/select,\"" + RecipeFile() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    else if (cmd == idmOpenFile) {
        wchar_t file[1024] = L"Recipes.json";
        OPENFILENAMEW o = {};
        o.lStructSize = sizeof o;
        o.hwndOwner = g_wnd;
        o.lpstrFilter = L"Recipe files (*.json)\0*.json\0";
        o.lpstrFile = file;
        o.nMaxFile = 1024;
        o.lpstrDefExt = L"json";
        o.lpstrTitle = L"Choose a recipe file, or type a new name";
        o.Flags = OFN_PATHMUSTEXIST | OFN_CREATEPROMPT | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
        if (GetOpenFileNameW(&o)) UseFile(file);
    }
}

static void Layout() {
    RECT rc;
    GetClientRect(g_wnd, &rc);
    const int w = rc.right, h = rc.bottom, pad = S(12), gap = S(6), btn = S(30), edit = S(26), lab = S(22);
    const int bottom = h - S(30), left = std::min(S(540), std::max(S(300), w * 40 / 100));
    HDWP d = BeginDeferWindowPos(60);
    auto put = [&](HWND c, int x, int y, int cw, int ch) { if (d) d = DeferWindowPos(d, c, nullptr, x, y, std::max(1, cw), std::max(1, ch), SWP_NOZORDER | SWP_NOACTIVATE); };
    const int third = (left - 2 * gap) / 3;
    int y = bottom - gap - btn;
    const int quarter = (left - 3 * gap) / 4;
    put(g_theme, pad, y, quarter, btn);
    put(g_file, pad + quarter + gap, y, quarter, btn);
    put(g_about, pad + 2 * (quarter + gap), y, quarter, btn);
    put(g_exit, pad + 3 * (quarter + gap), y, left - 3 * (quarter + gap), btn);
    y -= S(10) + btn;
    put(g_new, pad, y, third, btn);
    put(g_dup, pad + third + gap, y, third, btn);
    put(g_del, pad + 2 * (third + gap), y, left - 2 * (third + gap), btn);
    const int listTop = pad + lab + edit + S(10);
    put(g_search, pad, pad + lab, left, edit);
    put(g_list, pad, listTop, left, y - S(10) - listTop);

    const int x = pad + left + S(16), right = w - pad, rw = right - x;
    const int b1 = S(84), b2 = S(100), b3 = S(130);
    put(g_edit, x, pad, b1, btn);
    put(g_used, x + b1 + gap, pad, b2, btn);
    put(g_copyAll, x + b1 + b2 + 2 * gap, pad, b3, btn);
    put(g_save, x, pad, S(120), btn);
    put(g_cancel, x + S(120) + gap, pad, b1, btn);
    g_metaAt = { x, pad + btn, right, pad + btn + S(24) };
    const int top = g_metaAt.bottom + S(2);
    put(g_compare, x, top, rw, bottom - gap - top);

    const int half = (rw - S(12)) / 2, cb = S(46), ch = S(19);
    auto field = [&](int i, int fx, int fy, int fw, int fh) {
        g_labelAt[i] = { fx, fy, fx + fw - cb, fy + lab };
        put(g_copy[i], fx + fw - cb, fy + S(1), cb, ch);
        put(g_box[i], fx, fy + lab, fw, fh);
    };
    y = top;
    const int row = lab + edit + S(6);
    field(fTitle, x, y, half, edit);
    field(fVersion, x + half + S(12), y, rw - half - S(12), edit);
    y += row;
    field(fSite, x, y, half, edit);
    field(fDept, x + half + S(12), y, rw - half - S(12), edit);
    y += row;
    field(fMedia, x, y, rw, edit);
    put(g_openMedia, right - cb - gap - S(92), y + S(1), S(92), ch);
    y += row;
    field(fInstaller, x, y, rw, edit);
    y += row;
    const int each = (bottom - gap - y - 2 * S(6)) / 3 - lab;
    field(fSettings, x, y, half, each);
    field(fPrereq, x + half + S(12), y, rw - half - S(12), each);
    y += each + lab + S(6);
    field(fProblems, x, y, half, each);
    field(fVerify, x + half + S(12), y, rw - half - S(12), each);
    y += each + lab + S(6);
    field(fNotes, x, y, half, bottom - gap - y - lab);
    field(fKeys, x + half + S(12), y, rw - half - S(12), bottom - gap - y - lab);
    put(g_showKeys, right - cb - gap - S(56), y + S(1), S(56), ch);
    if (d) EndDeferWindowPos(d);
    InvalidateRect(g_wnd, nullptr, TRUE);
}
static void MakeFonts() {
    for (HFONT f : { g_font, g_bold }) if (f) DeleteObject(f);
    auto make = [](int weight) { return CreateFontW(-S(13), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"); };
    g_font = make(FW_NORMAL);
    g_bold = make(FW_SEMIBOLD);
    for (HWND c = GetWindow(g_wnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), FALSE);
    auto margins = [](HWND c) { SendMessageW(c, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(6), S(6))); };
    margins(g_search);
    margins(g_compare);
    for (HWND c : g_box) margins(c);
}
static void ApplyTheme() {
    for (HBRUSH b : { g_bgBrush, g_panelBrush, g_inputBrush }) if (b) DeleteObject(b);
    g_bgBrush = CreateSolidBrush(T().bg);
    g_panelBrush = CreateSolidBrush(T().panel);
    g_inputBrush = CreateSolidBrush(T().input);
    BOOL dark = g_set.dark;
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    const wchar_t* th = g_set.dark ? L"DarkMode_Explorer" : L"Explorer";
    SetWindowTheme(g_list, th, nullptr);
    SetWindowTheme(g_compare, th, nullptr);
    for (int i = 0; i < fCount; ++i) if (kField[i].multi) SetWindowTheme(g_box[i], th, nullptr);
    ListView_SetBkColor(g_list, T().panel);
    ListView_SetTextBkColor(g_list, CLR_NONE);
    ListView_SetTextColor(g_list, T().text);
    SetWindowTextW(g_theme, g_set.dark ? L"Light" : L"Dark");
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

static void DrawButton(const DRAWITEMSTRUCT* d) {
    RECT r = d->rcItem;
    const bool off = (d->itemState & ODS_DISABLED) != 0, down = (d->itemState & ODS_SELECTED) != 0;
    const bool primary = d->CtlID == idSave, link = d->CtlID == idOpenMedia || d->CtlID == idShowKeys || (d->CtlID >= idCopyField && d->CtlID < idCopyField + fCount);
    wstring t = WindowText(d->hwndItem);
    FillRect(d->hDC, &r, g_bgBrush);
    SetBkMode(d->hDC, TRANSPARENT);
    HGDIOBJ old = SelectObject(d->hDC, primary ? g_bold : g_font);
    if (link) SetTextColor(d->hDC, off ? T().line : down ? T().text : T().accent);
    else {
        COLORREF fill = primary ? T().accent : T().button;
        if (down) fill = RGB(GetRValue(fill) * 85 / 100, GetGValue(fill) * 85 / 100, GetBValue(fill) * 85 / 100);
        HBRUSH b = CreateSolidBrush(fill);
        HPEN p = CreatePen(PS_SOLID, 1, primary ? fill : T().line);
        HGDIOBJ ob = SelectObject(d->hDC, b), op = SelectObject(d->hDC, p);
        RoundRect(d->hDC, r.left, r.top, r.right, r.bottom, S(6), S(6));
        SelectObject(d->hDC, ob);
        SelectObject(d->hDC, op);
        DeleteObject(b);
        DeleteObject(p);
        SetTextColor(d->hDC, off ? T().muted : primary ? T().onAccent : T().text);
    }
    DrawTextW(d->hDC, t.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | (link ? DT_RIGHT : DT_CENTER) | DT_NOPREFIX);
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) {
        if (!link) InflateRect(&r, -S(3), -S(3));
        SetTextColor(d->hDC, T().text);
        SetBkColor(d->hDC, T().bg);
        DrawFocusRect(d->hDC, &r);
    }
    SelectObject(d->hDC, old);
}
// Paints the column headings in the current theme.
static LRESULT CALLBACK ListProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_NOTIFY && !HighContrast()) {
        const NMHDR* n = reinterpret_cast<NMHDR*>(l);
        if (n->code == NM_CUSTOMDRAW && n->hwndFrom == ListView_GetHeader(h)) {
            const NMCUSTOMDRAW* c = reinterpret_cast<NMCUSTOMDRAW*>(l);
            if (c->dwDrawStage == CDDS_POSTPAINT) {         // the empty part after the last heading
                RECT r, last = {};
                GetClientRect(n->hwndFrom, &r);
                Header_GetItemRect(n->hwndFrom, colCount - 1, &last);
                r.left = last.right;
                HBRUSH b = CreateSolidBrush(T().button);
                if (r.left < r.right) FillRect(c->hdc, &r, b);
                DeleteObject(b);
                return 0;
            }
            if (c->dwDrawStage == CDDS_PREPAINT || c->dwDrawStage == CDDS_ITEMPREPAINT) {
                RECT r = c->rc;
                if (c->dwDrawStage == CDDS_PREPAINT) GetClientRect(n->hwndFrom, &r);
                HBRUSH b = CreateSolidBrush(T().button);
                FillRect(c->hdc, &r, b);
                DeleteObject(b);
                if (c->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
                RECT edge = { r.right - 1, r.top + S(4), r.right, r.bottom - S(4) };
                b = CreateSolidBrush(T().line);
                FillRect(c->hdc, &edge, b);
                DeleteObject(b);
                const int i = static_cast<int>(c->dwItemSpec);
                wstring t = i >= 0 && i < colCount ? kHead[i] : L"";
                if (i == g_sortCol) t += g_sortDown ? L" \x25BC" : L" \x25B2";
                r.left += S(7);
                r.right -= S(4);
                SetBkMode(c->hdc, TRANSPARENT);
                SetTextColor(c->hdc, T().muted);
                HGDIOBJ old = SelectObject(c->hdc, g_font);
                DrawTextW(c->hdc, t.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                SelectObject(c->hdc, old);
                return CDRF_SKIPDEFAULT;
            }
        }
    }
    return DefSubclassProc(h, m, w, l);
}
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_KEYDOWN && w == 'A' && GetKeyState(VK_CONTROL) < 0) { SendMessageW(h, EM_SETSEL, 0, -1); return 0; }
    if (m == WM_CHAR && w == 1) return 0;
    if ((m == WM_KEYDOWN || m == WM_CHAR) && w == VK_ESCAPE) {              // a multi-line box would close the whole window
        if (m == WM_KEYDOWN && h == g_search && !g_editing) SetWindowTextW(h, L"");
        return 0;
    }
    if (h == g_search && m == WM_KEYDOWN && w == VK_DOWN && !g_view.empty()) {
        SetFocus(g_list);
        if (SelectedRows().empty()) ListView_SetItemState(g_list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        return 0;
    }
    if (m == WM_LBUTTONDBLCLK && !g_editing && (h == g_box[fSettings] || (h == g_box[fKeys] && g_keysShown))) { CopyLineValue(h, l); return 0; }
    return DefSubclassProc(h, m, w, l);
}

static void AboutBox() {
    Ask(wstring(kAppName) + L" " + kVersion + L"\n\nAuthor: " + kAuthor + L"\nBuilt: " + FromUtf8(__DATE__ " " __TIME__)
        + L"\n\nHow to install each title, for each site and department.\nIt never runs an installer.\n\nRecipes: " + RecipeFile() + L"\nSettings: " + SettingsFile(), MB_OK | MB_ICONINFORMATION);
}
static void CreateControls() {
    auto make = [](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, 0, 0, 10, 10, g_wnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_inst, nullptr);
    };
    const DWORD one = WS_BORDER | ES_AUTOHSCROLL, many = WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL;
    g_search  = make(L"EDIT", L"", one, idSearch);
    g_list    = make(WC_LISTVIEWW, L"Recipes", WS_BORDER | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS, idList);
    g_new     = make(L"BUTTON", L"New", BS_OWNERDRAW, idNew);
    g_dup     = make(L"BUTTON", L"Duplicate", BS_OWNERDRAW, idDuplicate);
    g_del     = make(L"BUTTON", L"Delete", BS_OWNERDRAW, idDelete);
    g_theme   = make(L"BUTTON", L"Light", BS_OWNERDRAW, idTheme);
    g_file    = make(L"BUTTON", L"Recipe file", BS_OWNERDRAW, idFile);
    g_about   = make(L"BUTTON", L"About", BS_OWNERDRAW, idAbout);
    g_exit    = make(L"BUTTON", L"Exit", BS_OWNERDRAW, idExit);
    g_edit    = make(L"BUTTON", L"Edit", BS_OWNERDRAW, idEdit);
    g_used    = make(L"BUTTON", L"Used today", BS_OWNERDRAW, idUsed);
    g_copyAll = make(L"BUTTON", L"Copy recipe", BS_OWNERDRAW, idCopyAll);
    g_save    = make(L"BUTTON", L"Save", BS_OWNERDRAW, idSave);
    g_cancel  = make(L"BUTTON", L"Cancel", BS_OWNERDRAW, idCancel);
    g_compare = make(L"EDIT", L"", many | ES_READONLY, idCompare);
    for (int i = 0; i < fCount; ++i) {
        g_box[i] = make(L"EDIT", L"", kField[i].multi ? many : one, idField + i);
        SendMessageW(g_box[i], EM_SETLIMITTEXT, kField[i].multi ? 200000 : 2000, 0);
        if (i == fMedia) g_openMedia = make(L"BUTTON", L"Open folder", BS_OWNERDRAW, idOpenMedia);
        if (i == fKeys) g_showKeys = make(L"BUTTON", L"Show", BS_OWNERDRAW, idShowKeys);
        g_copy[i] = make(L"BUTTON", L"Copy", BS_OWNERDRAW, idCopyField + i);
        SetWindowSubclass(g_box[i], EditProc, 1, 0);
    }
    SetWindowSubclass(g_search, EditProc, 1, 0);
    SetWindowSubclass(g_compare, EditProc, 1, 0);
    SetWindowSubclass(g_list, ListProc, 1, 0);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    for (int i = 0; i < colCount; ++i) {
        LVCOLUMNW c = {};
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        c.cx = S(kWide[i]);
        c.pszText = const_cast<wchar_t*>(kHead[i]);
        c.iSubItem = i;
        ListView_InsertColumn(g_list, i, &c);
    }
}
static void Command(int id) {
    if (id >= idCopyField && id < idCopyField + fCount) {
        const int i = id - idCopyField;
        if (i == fKeys) {
            wstring t;
            if (ReadKeys(t) && !t.empty()) CopyWithStatus(ToCrLf(t), L"the license keys.", true);
            Wipe(t);
            return;
        }
        CopyWithStatus(ToCrLf(g_cur.f[i]), wstring(kField[i].label) + L".");
        return;
    }
    if (!g_editing && g_haveCur) g_backTo = g_cur.id;
    switch (id) {
    case idNew: if (!g_editing && g_bookError.empty()) NewRecipe(); break;
    case idDuplicate: if (!g_editing) DuplicateRecipe(); break;
    case idDelete: DeleteRecipe(); break;
    case idEdit: if (!g_editing && g_haveCur && g_bookError.empty()) StartEdit(false, fTitle); break;
    case idSave: if (g_editing) SaveEdit(); break;
    case idCancel: if (g_editing) CancelEdit(); break;
    case idUsed: MarkUsed(); break;
    case idCopyAll:
        if (g_haveCur) CopyWithStatus(RecipeText(g_cur), L"the recipe.");
        else CopyWithStatus(WindowText(g_compare), L"the comparison.");
        break;
    case idOpenMedia: OpenMedia(); break;
    case idShowKeys: ShowKeys(); break;
    case idTheme: g_set.dark = !g_set.dark; ApplyTheme(); SaveSettings(); break;
    case idFile: FileMenu(); break;
    case idAbout: AboutBox(); break;
    case idExit: PostMessageW(g_wnd, WM_CLOSE, 0, 0); break;           // asks first if there are unsaved changes
    case idFindKey: SetFocus(g_search); SendMessageW(g_search, EM_SETSEL, 0, -1); break;
    case idReload: if (!g_editing) Reload(); break;
    default: break;
    }
}

static LRESULT OnNotify(NMHDR* n, LPARAM l, bool& handled) {
    handled = true;
    switch (n->code) {
    case LVN_GETDISPINFOW: {
        LVITEMW& it = reinterpret_cast<NMLVDISPINFOW*>(l)->item;
        if ((it.mask & LVIF_TEXT) && it.iItem >= 0 && it.iItem < static_cast<int>(g_view.size()))
            lstrcpynW(it.pszText, ColumnText(g_view[static_cast<size_t>(it.iItem)], it.iSubItem).c_str(), it.cchTextMax);
        return 0;
    }
    case LVN_ITEMCHANGED:
    case LVN_ODSTATECHANGED:
        if (g_quiet) return 0;
        if (g_editing) {                    // stay on the recipe being edited
            SelectId(g_isNew ? wstring() : g_cur.id);
            SetStatus(L"Save or cancel your changes first.");
            return 0;
        }
        if (n->code == LVN_ITEMCHANGED) {
            const NMLISTVIEW* v = reinterpret_cast<NMLISTVIEW*>(l);
            if (!((v->uNewState ^ v->uOldState) & LVIS_SELECTED)) return 0;
        }
        ShowSelection();
        SetStatus(CountText());
        return 0;
    case LVN_COLUMNCLICK: {
        if (g_editing) return 0;
        const int c = reinterpret_cast<NMLISTVIEW*>(l)->iSubItem;
        g_sortDown = c == g_sortCol ? !g_sortDown : c == colUsed;       // most recent first
        g_sortCol = c;
        RefreshList(g_haveCur ? g_cur.id : wstring());
        return 0;
    }
    case LVN_KEYDOWN:
        if (reinterpret_cast<NMLVKEYDOWN*>(l)->wVKey == VK_DELETE) DeleteRecipe();
        return 0;
    case NM_CUSTOMDRAW: {                   // keep the selected row clear even when another box has the focus
        NMLVCUSTOMDRAW* c = reinterpret_cast<NMLVCUSTOMDRAW*>(l);
        if (HighContrast()) return CDRF_DODEFAULT;
        if (c->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (c->nmcd.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
        if (ListView_GetItemState(g_list, static_cast<int>(c->nmcd.dwItemSpec), LVIS_SELECTED)) {
            c->nmcd.uItemState &= ~static_cast<UINT>(CDIS_SELECTED);
            c->clrText = T().text;
            c->clrTextBk = T().selected;
            HBRUSH b = CreateSolidBrush(T().selected);
            FillRect(c->nmcd.hdc, &c->nmcd.rc, b);
            DeleteObject(b);
        }
        return CDRF_NEWFONT;
    }
    case NM_DBLCLK:
        Command(idEdit);
        return 0;
    default:
        handled = false;
        return 0;
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        g_wnd = h;
        g_dpi = static_cast<int>(GetDpiForWindow(h));
        CreateControls();
        MakeFonts();
        ApplyTheme();
        LoadBook();
        RefreshList(L"");
        return 0;
    case WM_SIZE:
        if (w != SIZE_MINIMIZED) Layout();
        return 0;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = { S(780), S(580) };
        return 0;
    case WM_DPICHANGED: {
        const int old = g_dpi;
        g_dpi = HIWORD(w);
        MakeFonts();
        for (int i = 0; i < colCount; ++i) ListView_SetColumnWidth(g_list, i, MulDiv(ListView_GetColumnWidth(g_list, i), g_dpi, old));
        const RECT* r = reinterpret_cast<RECT*>(l);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Layout();
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) g_lastFocus = GetFocus();
        else { ReloadIfChanged(); SetFocus(g_lastFocus ? g_lastFocus : g_search); }
        return 0;
    case WM_SETFOCUS:
        SetFocus(g_lastFocus ? g_lastFocus : g_search);
        return 0;
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(h, &r);
        FillRect(reinterpret_cast<HDC>(w), &r, g_bgBrush);
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        RECT foot = { 0, rc.bottom - S(30), rc.right, rc.bottom };
        FillRect(dc, &foot, g_bgBrush);
        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ old = SelectObject(dc, g_font);
        const UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX;
        SetTextColor(dc, T().muted);
        RECT r = { S(12), foot.top, rc.right - S(12), foot.bottom };
        DrawTextW(dc, g_status.c_str(), -1, &r, fmt);
        if (g_haveCur && !g_editing) {
            wstring t;
            if (!g_cur.updated.empty()) t = L"Updated " + g_cur.updated + (g_cur.updatedBy.empty() ? L"" : L" by " + g_cur.updatedBy) + L".  ";
            if (g_cur.timesUsed) t += L"Last used " + g_cur.lastUsed + L", " + std::to_wstring(g_cur.timesUsed) + (g_cur.timesUsed == 1 ? L" time in all." : L" times in all.");
            DrawTextW(dc, t.c_str(), -1, &g_metaAt, fmt);
        }
        SetTextColor(dc, T().text);
        r = { S(12), S(12), S(400), S(12) + S(20) };
        DrawTextW(dc, L"Search  (Ctrl+F)", -1, &r, fmt);
        if (!IsWindowVisible(g_compare))
            for (int i = 0; i < fCount; ++i) {
                wstring t = kField[i].label;
                if (i == fSettings && !g_editing && g_haveCur && !g_cur.f[i].empty()) t += L"  (double-click copies a value)";
                RECT at = g_labelAt[i];
                if (i == fMedia && !g_editing) at.right -= S(100);
                if (i == fKeys) at.right -= S(62);
                DrawTextW(dc, t.c_str(), -1, &at, fmt);
            }
        SelectObject(dc, old);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {               // read-only boxes ask for the "static" color
        const bool input = m == WM_CTLCOLOREDIT;
        SetTextColor(reinterpret_cast<HDC>(w), T().text);
        SetBkColor(reinterpret_cast<HDC>(w), input ? T().input : T().panel);
        return reinterpret_cast<LRESULT>(input ? g_inputBrush : g_panelBrush);
    }
    case WM_CTLCOLORBTN:
        return reinterpret_cast<LRESULT>(g_bgBrush);
    case WM_DRAWITEM:
        DrawButton(reinterpret_cast<DRAWITEMSTRUCT*>(l));
        return TRUE;
    case WM_NOTIFY: {
        NMHDR* n = reinterpret_cast<NMHDR*>(l);
        bool handled = false;
        LRESULT r = n->idFrom == idList ? OnNotify(n, l, handled) : 0;
        if (handled) return r;
        break;
    }
    case WM_COMMAND:
        if (LOWORD(w) == idSearch && HIWORD(w) == EN_CHANGE) {
            if (!g_quiet && !g_editing && g_list) RefreshList(g_haveCur ? g_cur.id : wstring());
            return 0;
        }
        if (HIWORD(w) <= 1) Command(LOWORD(w));             // button clicks and accelerators only
        else if (HIWORD(w) == BN_DOUBLECLICKED && (LOWORD(w) == idShowKeys || LOWORD(w) == idTheme)) Command(LOWORD(w));   // two quick clicks
        return 0;
    case WM_QUERYENDSESSION:
        return !Dirty();                                    // don't lose an edit when signing out
    case WM_CLOSE: {
        if (Dirty()) {
            int a = Ask(L"Save your changes before closing?", MB_YESNOCANCEL | MB_ICONQUESTION);
            if (a == IDCANCEL || (a == IDYES && !SaveEdit())) return 0;
        }
        WINDOWPLACEMENT p = {};
        p.length = sizeof p;
        if (GetWindowPlacement(h, &p)) {
            g_set.maximized = p.showCmd == SW_SHOWMAXIMIZED || (p.showCmd == SW_SHOWMINIMIZED && (p.flags & WPF_RESTORETOMAXIMIZED));
            g_set.width = MulDiv(p.rcNormalPosition.right - p.rcNormalPosition.left, 96, g_dpi);
            g_set.height = MulDiv(p.rcNormalPosition.bottom - p.rcNormalPosition.top, 96, g_dpi);
        }
        SaveSettings();
        DestroyWindow(h);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------------------
// Start-up
// ---------------------------------------------------------------------------

static HWND OpenWindow(HINSTANCE inst, int show) {
    g_inst = inst;
    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);
    HDC dc = GetDC(nullptr);
    g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    WNDCLASSEXW c = {};
    c.cbSize = sizeof c;
    c.lpfnWndProc = WndProc;
    c.hInstance = inst;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    c.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    c.lpszClassName = L"InstallRecipeBookWindow";
    RegisterClassExW(&c);
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int w = std::min(S(g_set.width), static_cast<int>(wa.right - wa.left)), h = std::min(S(g_set.height), static_cast<int>(wa.bottom - wa.top));
    HWND wnd = CreateWindowExW(0, c.lpszClassName, kAppName, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, w, h, nullptr, nullptr, inst, nullptr);
    if (wnd) { ShowWindow(wnd, g_set.maximized ? SW_SHOWMAXIMIZED : show); UpdateWindow(wnd); }
    return wnd;
}

#ifndef IRB_NO_MAIN
int WINAPI wWinMain(_In_ HINSTANCE inst, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int show) {
    LoadSettings();
    HWND wnd = OpenWindow(inst, show);
    if (!wnd) return 2;
    if (g_setBroken) SetStatus(L"InstallRecipeBook.json has a typo, so default settings are in use. Fix or delete " + SettingsFile());
    int n = 0;
    LPWSTR* a = CommandLineToArgvW(GetCommandLineW(), &n);
    wstring words;
    for (int i = 1; a && i < n; ++i) {
        const wstring one = a[i];
        words += (words.empty() ? L"" : L" ") + (one.find(L' ') == wstring::npos ? one : L"\"" + one + L"\"");
    }
    if (a) LocalFree(a);
    if (!words.empty()) {
        SetWindowTextW(g_search, words.c_str());
        if (g_view.size() == 1) { SelectId(g_view[0].id); ShowSelection(); }
    }
    ACCEL keys[] = {
        { FVIRTKEY | FCONTROL, 'F', idFindKey }, { FVIRTKEY | FCONTROL, 'N', idNew }, { FVIRTKEY | FCONTROL, 'E', idEdit },
        { FVIRTKEY | FCONTROL, 'S', idSave }, { FVIRTKEY, VK_F5, idReload },
    };
    HACCEL acc = CreateAcceleratorTableW(keys, ARRAYSIZE(keys));
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (TranslateAcceleratorW(wnd, acc, &msg) || IsDialogMessageW(wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
#endif
