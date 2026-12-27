// InstallRecipeBook.cpp - How to install each title, for each site and department.
//
// Keeps the media path, installer settings, prerequisites, known problems and
// verification steps for software that is installed by hand.
//
// Recipes live in one plain-text JSON file, which can be on a network share.
// Every save re-reads the file under a lock and changes only one recipe, so two
// copies of the program can use the same file. It never runs an installer.
//
// Notes and the four boxes above it can hold formatted text and links. The file keeps them as plain text, which is
// what search and Compare use, with the formatting beside it as RTF.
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
#include <richedit.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <objbase.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
static const wchar_t kVersion[] = L"1.3.1";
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
// Links
// ---------------------------------------------------------------------------

enum class LinkKind { None, Web, Path };
static bool Starts(const wstring& s, const wchar_t* with) { return Lower(s.substr(0, wcslen(with))) == with; }
// Only these can be opened. Anything else, such as javascript: or ms-settings:, is just text.
static LinkKind KindOfLink(const wstring& u) {
    if (u.size() > 2000 || std::any_of(u.begin(), u.end(), [](wchar_t c) { return c <= 32 || c == 127 || c == L'"' || c == L'<' || c == L'>'; })) return LinkKind::None;
    for (const wchar_t* p : { L"http://", L"https://", L"mailto:", L"www." }) if (Starts(u, p) && u.size() > wcslen(p)) return LinkKind::Web;
    if (Starts(u, L"file:") || (u.compare(0, 2, L"\\\\") == 0 && u.size() > 3 && iswalnum(u[2]))) return LinkKind::Path;
    return LinkKind::None;
}
// Takes the link out of a word of text: "(https://a.com/x)." -> "https://a.com/x". Blank if there is none.
static wstring CleanLink(const wstring& word) {
    size_t a = word.find_first_not_of(L" \t\r\n<([{\"'"), b;
    if (a == wstring::npos) return wstring();
    b = a;
    while (b < word.size() && word[b] > 32 && word[b] != L'<' && word[b] != L'>' && word[b] != L'"') ++b;
    wstring u = word.substr(a, b - a);
    while (!u.empty()) {
        const wchar_t c = u.back(), open = c == L')' ? L'(' : c == L']' ? L'[' : c == L'}' ? L'{' : L'\0';
        if (wcschr(L".,;:!?'", c) || (open && std::count(u.begin(), u.end(), open) < std::count(u.begin(), u.end(), c))) u.pop_back();
        else break;
    }
    return KindOfLink(u) == LinkKind::None ? wstring() : u;
}
static wstring LinkAt(const wstring& text, size_t pos) {
    auto edge = [&](size_t i) { return text[i] <= 32 || text[i] == L'<' || text[i] == L'>' || text[i] == L'"'; };
    size_t a = std::min(pos, text.size()), b = a;
    while (a > 0 && !edge(a - 1)) --a;
    while (b < text.size() && !edge(b)) ++b;
    return CleanLink(text.substr(a, b - a));
}
// file:///C:/x%20y -> C:\x y, file://server/share -> \\server\share
static wstring PathOfLink(const wstring& u) {
    if (!Starts(u, L"file:")) {             // a share: a space may be written as %20
        wstring p = u;
        for (size_t at = 0; (at = p.find(L"%20", at)) != wstring::npos; ++at) p.replace(at, 3, L" ");
        return p;
    }
    std::string s = ToUtf8(u.substr(5)), d;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit(static_cast<unsigned char>(s[i + 1])) && isxdigit(static_cast<unsigned char>(s[i + 2]))) { d += static_cast<char>(strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)); i += 2; }
        else d += s[i] == '/' ? '\\' : s[i];
    }
    wstring p = FromUtf8(d);
    const size_t n = std::min(p.find_first_not_of(L'\\'), p.size());
    p.erase(0, n);
    return p.size() > 1 && p[1] == L':' ? p : L"\\\\" + p;
}
// The visible text for a link. The address is always shown, so a link can't pretend to go somewhere else.
static wstring ShownLink(const wstring& textIn, const wstring& urlIn) {
    const wstring text = Trim(textIn);
    wstring url;
    for (wchar_t c : Trim(urlIn)) url += c == L' ' ? wstring(L"%20") : wstring(1, c);
    if (KindOfLink(url) == LinkKind::None) return textIn;
    auto bare = [](wstring s) {
        s = Lower(s);
        for (const wchar_t* p : { L"https://", L"http://", L"mailto:", L"www." }) if (s.compare(0, wcslen(p), p) == 0) s.erase(0, wcslen(p));
        while (!s.empty() && s.back() == L'/') s.pop_back();
        return s;
    };
    if (text.empty()) return url;
    if (bare(text) == bare(url)) return KindOfLink(text) != LinkKind::None && !(Starts(text, L"http://") && Starts(url, L"https://")) ? text : url;
    return text + L" <" + url + L">";
}

// ---------------------------------------------------------------------------
// RTF and HTML, for the boxes with formatted text
// ---------------------------------------------------------------------------

static const size_t kMaxRtf = 400000;       // about what a very long formatted page needs

static std::string RtfText(const wstring& s) {
    std::string r;
    for (wchar_t c : s) {
        if (c == L'\\' || c == L'{' || c == L'}') { r += '\\'; r += static_cast<char>(c); }
        else if (c == L'\n') r += "\\par\n";
        else if (c == L'\t') r += "\\tab ";
        else if (c < 32) continue;
        else if (c < 127) r += static_cast<char>(c);
        else r += "\\u" + std::to_string(static_cast<short>(c)) + "?";
    }
    return r;
}
// Position after the } that closes the group at i, or npos. Binary data isn't supported, on purpose.
static size_t GroupEnd(const std::string& s, size_t i) {
    int depth = 0;
    for (; i < s.size(); ++i) {
        if (s[i] == '\\') { if (s.compare(i, 4, "\\bin") == 0 && i + 4 < s.size() && isdigit(static_cast<unsigned char>(s[i + 4]))) return std::string::npos; ++i; }
        else if (s[i] == '{') { if (++depth > 200) return std::string::npos; }
        else if (s[i] == '}' && --depth == 0) return i + 1;
    }
    return std::string::npos;
}
// The first control word of the group at i: "{\*\fldinst ..." -> "fldinst". 'after' is where its content starts.
static std::string GroupWord(const std::string& s, size_t i, size_t* after = nullptr, bool* starred = nullptr) {
    auto blank = [&] { while (i < s.size() && (s[i] == '\r' || s[i] == '\n' || s[i] == ' ')) ++i; };
    ++i;
    blank();
    const bool star = s.compare(i, 2, "\\*") == 0;
    if (starred) *starred = star;
    if (star) { i += 2; blank(); }
    std::string w;
    if (i < s.size() && s[i] == '\\') for (++i; i < s.size() && isalpha(static_cast<unsigned char>(s[i])); ++i) w += s[i];
    if (after) *after = i;
    return w;
}
static wstring RtfPlain(const std::string& s) {
    wstring r;
    vector<int> uc(1, 1);
    int skip = 0;
    for (size_t i = 0; i < s.size();) {
        const char c = s[i];
        if (c == '{') {
            bool star = false;
            GroupWord(s, i, nullptr, &star);
            const size_t e = star ? GroupEnd(s, i) : std::string::npos;
            if (star && e != std::string::npos) { i = e; continue; }
            uc.push_back(uc.back());
            ++i;
        } else if (c == '}') { if (uc.size() > 1) uc.pop_back(); ++i; }
        else if (c == '\r' || c == '\n') ++i;
        else if (c != '\\') { if (skip) --skip; else r += static_cast<wchar_t>(static_cast<unsigned char>(c)); ++i; }
        else if (i + 1 >= s.size()) break;
        else if (s[i + 1] == '\'') {
            if (skip) --skip;
            else { const char b = static_cast<char>(strtol(s.substr(i + 2, 2).c_str(), nullptr, 16)); wchar_t w = 0; if (b && MultiByteToWideChar(1252, 0, &b, 1, &w, 1)) r += w; }
            i += 4;
        } else if (!isalpha(static_cast<unsigned char>(s[i + 1]))) { if (s[i + 1] == '~') r += L' '; else if (strchr("\\{}", s[i + 1])) r += static_cast<wchar_t>(s[i + 1]); i += 2; }
        else {
            std::string w;
            for (++i; i < s.size() && isalpha(static_cast<unsigned char>(s[i])); ++i) w += s[i];
            size_t from = i;
            if (i < s.size() && s[i] == '-') ++i;
            while (i < s.size() && isdigit(static_cast<unsigned char>(s[i]))) ++i;
            const int n = atoi(s.substr(from, std::min<size_t>(i - from, 9)).c_str());
            if (i < s.size() && s[i] == ' ') ++i;
            if (w == "u") { r += static_cast<wchar_t>(n); skip = uc.back(); }
            else if (w == "uc") uc.back() = std::max(0, std::min(n, 10));
            else if (w == "tab") r += L'\t';
            else if (w == "par" || w == "line") r += L'\n';
            else if (w == "endash") r += L'\x2013';
            else if (w == "emdash") r += L'\x2014';
            else if (w == "lquote") r += L'\x2018';
            else if (w == "rquote") r += L'\x2019';
            else if (w == "ldblquote") r += L'\x201C';
            else if (w == "rdblquote") r += L'\x201D';
            else if (w == "bullet") r += L'\x2022';
        }
    }
    return r;
}
// HYPERLINK "https://a.com" \l "part" \o "tip" -> https://a.com#part
static wstring FieldLink(const wstring& inst) {
    size_t i = Lower(inst).find(L"hyperlink");
    if (i == wstring::npos) return wstring();
    wstring url, part;
    wchar_t sw = 0;
    for (i += 9; i < inst.size();) {
        if (iswspace(inst[i])) { ++i; continue; }
        if (inst[i] == L'\\' && i + 1 < inst.size() && iswalpha(inst[i + 1]) && (i + 2 >= inst.size() || iswspace(inst[i + 2]))) { sw = static_cast<wchar_t>(towlower(inst[i + 1])); i += 2; continue; }
        const bool q = inst[i] == L'"';
        size_t e = q ? inst.find(L'"', i + 1) : i;
        if (!q) while (e < inst.size() && !iswspace(inst[e])) ++e;
        e = std::min(e, inst.size());
        const wstring v = inst.substr(q ? i + 1 : i, e - (q ? i + 1 : i));
        i = e + (q ? 1 : 0);
        if (sw == L'l') part = v;
        else if (!sw && url.empty()) url = v;
        sw = 0;
    }
    if (url.find(L"\\\\\\\\") != wstring::npos) {         // Word doubles backslashes in links to shares
        wstring u;
        for (size_t k = 0; k < url.size(); ++k) { u += url[k]; if (url[k] == L'\\' && k + 1 < url.size() && url[k + 1] == L'\\') ++k; }
        url = u;
    }
    return url.empty() || part.empty() ? url : url + L"#" + part;
}
// Makes RTF safe and simple: no pictures, embedded files or drawings, and links turned into visible text.
// Returns false if it can't be read. 'dropped' counts what was left out.
static bool CleanRtf(const std::string& in, std::string& out, int& dropped, int depth = 0) {
    if (depth > 100) return false;
    for (size_t i = 0; i < in.size();) {
        if (in[i] == '}') return false;
        if (in[i] == '\\') { if (in.compare(i, 4, "\\bin") == 0 && i + 4 < in.size() && isdigit(static_cast<unsigned char>(in[i + 4]))) return false; out.append(in, i, 2); i += 2; continue; }
        if (in[i] != '{') { out += in[i++]; continue; }
        const size_t e = GroupEnd(in, i);
        if (e == std::string::npos) return false;
        const std::string w = GroupWord(in, i), inside = in.substr(i + 1, e - i - 2);
        i = e;
        if (w == "pict" || w == "shppict" || w == "object" || w == "shp" || w == "do") { ++dropped; continue; }
        if (w == "nonshppict" || w == "objdata" || w == "themedata" || w == "colorschememapping" || w == "datastore" || w == "latentstyles" || w == "info" || w == "header" || w == "footer" ||
            w == "headerl" || w == "headerr" || w == "headerf" || w == "footerl" || w == "footerr" || w == "footerf" || w == "footnote" || w == "comment" || w == "annotation") continue;
        if (w == "field") {
            wstring url, text;
            std::string shown;
            for (size_t k = 0; k < inside.size();) {
                if (inside[k] == '\\') { k += 2; continue; }
                if (inside[k] != '{') { ++k; continue; }
                const size_t end = GroupEnd(inside, k);
                if (end == std::string::npos) return false;
                size_t from = 0;
                const std::string kind = GroupWord(inside, k, &from);
                if (kind == "fldinst") url = FieldLink(RtfPlain(inside.substr(from, end - 1 - from)));
                else if (kind == "fldrslt") {
                    if (!CleanRtf(inside.substr(from, end - 1 - from), shown, dropped, depth + 1)) return false;
                    text = RtfPlain(shown);
                }
                k = end;
            }
            const bool link = !url.empty() && ShownLink(text, url) != text;
            if (link || KindOfLink(Trim(text)) != LinkKind::None) out += "{" + RtfText(link ? ShownLink(text, url) : text) + "}";
            else out += "{" + shown + "}";
            continue;
        }
        out += '{';
        if (!CleanRtf(inside, out, dropped, depth + 1)) return false;
        out += '}';
    }
    return true;
}
static bool CleanWholeRtf(const std::string& raw, std::string& out, int& dropped) {
    out.clear();
    std::string s = raw.substr(0, raw.find('\0'));
    while (!s.empty() && isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (s.compare(0, 5, "{\\rtf") != 0 || GroupEnd(s, 0) != s.size()) return false;
    std::string body;
    if (!CleanRtf(s.substr(1, s.size() - 2), body, dropped)) return false;
    out = "{" + body + "}";
    return true;
}

// ---- HTML, as browsers and mail programs put it on the clipboard ----

static wstring Unescape(const wstring& s) {
    static const struct { const wchar_t* name; wchar_t c; } known[] = {
        { L"amp", L'&' }, { L"lt", L'<' }, { L"gt", L'>' }, { L"quot", L'"' }, { L"apos", L'\'' }, { L"nbsp", L'\xA0' }, { L"ndash", L'\x2013' }, { L"mdash", L'\x2014' },
        { L"lsquo", L'\x2018' }, { L"rsquo", L'\x2019' }, { L"ldquo", L'\x201C' }, { L"rdquo", L'\x201D' }, { L"bull", L'\x2022' }, { L"hellip", L'\x2026' }, { L"middot", L'\xB7' },
        { L"copy", L'\xA9' }, { L"reg", L'\xAE' }, { L"trade", L'\x2122' }, { L"rarr", L'\x2192' }, { L"larr", L'\x2190' }, { L"times", L'\xD7' }, { L"deg", L'\xB0' } };
    wstring r;
    for (size_t i = 0; i < s.size(); ++i) {
        const size_t e = s[i] == L'&' ? s.find(L';', i) : wstring::npos;
        if (e == wstring::npos || e - i > 10) { r += s[i]; continue; }
        const wstring n = s.substr(i + 1, e - i - 1);
        unsigned long c = 0;
        if (n.size() > 1 && n[0] == L'#') c = n[1] == L'x' || n[1] == L'X' ? wcstoul(n.c_str() + 2, nullptr, 16) : wcstoul(n.c_str() + 1, nullptr, 10);
        else for (const auto& k : known) if (n == k.name) c = k.c;
        if (c < 32 && c != 9 && c != 10) { r += s[i]; continue; }
        if (c > 0x10FFFF) c = 0xFFFD;
        if (c > 0xFFFF) { r += static_cast<wchar_t>(0xD800 + ((c - 0x10000) >> 10)); r += static_cast<wchar_t>(0xDC00 + ((c - 0x10000) & 0x3FF)); }
        else r += static_cast<wchar_t>(c);
        i = e;
    }
    return r;
}
static bool HtmlColor(const wstring& sIn, COLORREF& c) {
    const wstring s = Lower(Trim(sIn));
    if (s.size() >= 4 && s[0] == L'#') {
        const unsigned long v = wcstoul(s.c_str() + 1, nullptr, 16);
        if (s.size() >= 7) c = RGB(v >> 16 & 255, v >> 8 & 255, v & 255);
        else c = RGB((v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17);
        return true;
    }
    if (s.compare(0, 3, L"rgb") == 0) {
        int n[3] = {}, k = 0;
        for (size_t i = 3; i < s.size() && k < 3; ++i) if (iswdigit(s[i])) { n[k++] = std::min(255, _wtoi(s.c_str() + i)); while (i < s.size() && (iswdigit(s[i]) || s[i] == L'.')) ++i; }
        c = RGB(n[0], n[1], n[2]);
        return k == 3;
    }
    static const struct { const wchar_t* n; COLORREF c; } known[] = { { L"red", RGB(255, 0, 0) }, { L"green", RGB(0, 128, 0) }, { L"blue", RGB(0, 0, 255) }, { L"orange", RGB(255, 165, 0) }, { L"purple", RGB(128, 0, 128) }, { L"gray", RGB(128, 128, 128) }, { L"black", 0 } };
    for (const auto& k : known) if (s == k.n) { c = k.c; return true; }
    return false;
}
static std::string HtmlToRtf(const wstring& h, int& dropped) {
    struct Style { bool b = false, i = false, u = false, s = false, hidden = false, pre = false; int size = 20, color = 0; };
    struct Open { wstring tag; Style before; };
    struct List { bool numbered; int n; };
    vector<Open> open;
    vector<List> lists;
    vector<COLORREF> colors;
    Style st;
    std::string body;
    bool lineEmpty = true, space = false, inLink = false;
    wstring href, linkText;
    auto run = [&](const wstring& t) {
        if (t.empty()) return;
        if (lineEmpty) { body += "\\pard"; if (!lists.empty()) body += "\\li" + std::to_string(360 * lists.size()) + "\\fi-240"; body += ' '; lineEmpty = false; }
        body += "{\\fs" + std::to_string(st.size) + (st.b ? "\\b" : "") + (st.i ? "\\i" : "") + (st.u ? "\\ul" : "") + (st.s ? "\\strike" : "") + (st.color ? "\\cf" + std::to_string(st.color) : "") + " " + RtfText(t) + "}";
    };
    auto newline = [&](bool always) { space = false; if (inLink) { linkText += L' '; return; } if (lineEmpty && !always) return; if (lineEmpty) body += "\\pard"; body += "\\par\n"; lineEmpty = true; };
    auto words = [&](const wstring& raw) {
        if (st.hidden) return;
        const wstring t = Unescape(raw);
        wstring o;
        for (wchar_t c : t) {
            if (st.pre && c == L'\n') { if (inLink) linkText += L' '; else { run(o); o.clear(); newline(true); } continue; }
            if (!st.pre && (c == L' ' || c == L'\t' || c == L'\n' || c == L'\r')) { space = true; continue; }
            if (c == L'\r') continue;
            if (space && (!o.empty() || (inLink ? !linkText.empty() : !lineEmpty))) o += L' ';
            space = false;
            o += c == L'\xA0' ? L' ' : c;
        }
        if (inLink) linkText += o; else run(o);
    };
    auto endLink = [&] {
        if (!inLink) return;
        inLink = false;
        const wstring t = ShownLink(linkText, href);
        run(t);
        linkText.clear();
    };
    for (size_t i = 0; i < h.size();) {
        if (h[i] != L'<') { const size_t e = std::min(h.find(L'<', i), h.size()); words(h.substr(i, e - i)); i = e; continue; }
        if (h.compare(i, 4, L"<!--") == 0) { const size_t e = h.find(L"-->", i + 4); i = e == wstring::npos ? h.size() : e + 3; continue; }
        size_t e = i + 1;
        for (wchar_t q = 0; e < h.size() && (q || h[e] != L'>'); ++e) { if (q) { if (h[e] == q) q = 0; } else if ((h[e] == L'"' || h[e] == L'\'') && h[e - 1] == L'=') q = h[e]; }
        const wstring tagText = h.substr(i + 1, e - i - 1);
        i = std::min(e + 1, h.size());
        const bool close = !tagText.empty() && tagText[0] == L'/';
        size_t p = close ? 1 : 0;
        wstring tag;
        while (p < tagText.size() && iswalnum(tagText[p])) tag += static_cast<wchar_t>(towlower(tagText[p++]));
        if (tag.empty()) continue;
        std::map<wstring, wstring> attr;
        while (!close && p < tagText.size()) {
            while (p < tagText.size() && (iswspace(tagText[p]) || tagText[p] == L'/')) ++p;
            wstring k, v;
            while (p < tagText.size() && !iswspace(tagText[p]) && tagText[p] != L'=' && tagText[p] != L'/') k += static_cast<wchar_t>(towlower(tagText[p++]));
            if (k.empty()) { ++p; continue; }
            if (p < tagText.size() && tagText[p] == L'=') {
                ++p;
                const wchar_t q = p < tagText.size() && (tagText[p] == L'"' || tagText[p] == L'\'') ? tagText[p] : L'\0';
                if (q) { const size_t z = std::min(tagText.find(q, p + 1), tagText.size()); v = tagText.substr(p + 1, z - p - 1); p = z + 1; }
                else while (p < tagText.size() && !iswspace(tagText[p])) v += tagText[p++];
            }
            attr[k] = Unescape(v);
        }
        const bool block = tag == L"p" || tag == L"div" || tag == L"tr" || tag == L"table" || tag == L"blockquote" || tag == L"pre" || tag == L"section" || tag == L"article" || tag == L"ul" || tag == L"ol" || tag == L"li"
            || (tag.size() == 2 && tag[0] == L'h' && tag[1] >= L'1' && tag[1] <= L'6');
        if (tag == L"br") { if (!st.hidden) newline(true); continue; }
        if (tag == L"hr") { if (!st.hidden) newline(false); continue; }
        if (tag == L"img") { if (!st.hidden) ++dropped; continue; }
        if (tag == L"meta" || tag == L"link" || tag == L"input" || tag == L"wbr" || tag == L"col") continue;
        if (block && !st.hidden) newline(false);
        if (close) {
            if (tag == L"a") endLink();
            if (tag == L"td" || tag == L"th") { if (!lineEmpty && !inLink) body += "\\tab "; space = false; }
            if ((tag == L"ul" || tag == L"ol") && !lists.empty()) lists.pop_back();
            for (size_t k = open.size(); k-- > 0;) if (open[k].tag == tag) { st = open[k].before; open.resize(k); break; }
            continue;
        }
        if (tag == L"script" || tag == L"style") {          // not markup: skip straight to its end
            const size_t z = Lower(h).find(L"</" + tag, i);
            const size_t gt = z == wstring::npos ? z : h.find(L'>', z);
            i = gt == wstring::npos ? h.size() : gt + 1;
            continue;
        }
        open.push_back({ tag, st });
        if (open.size() > 500) break;
        if (tag == L"b" || tag == L"strong" || tag == L"th") st.b = true;
        else if (tag == L"i" || tag == L"em") st.i = true;
        else if (tag == L"u" || tag == L"ins") st.u = true;
        else if (tag == L"s" || tag == L"strike" || tag == L"del") st.s = true;
        else if (tag == L"pre") st.pre = true;
        else if (tag == L"head" || tag == L"title" || tag == L"template" || tag == L"svg") st.hidden = true;
        else if (tag.size() == 2 && tag[0] == L'h' && block) { st.b = true; st.size = tag[1] == L'1' ? 30 : tag[1] == L'2' ? 26 : tag[1] == L'3' ? 23 : 20; }
        const wstring css = Lower(attr[L"style"]);
        auto prop = [&](const wchar_t* name) {
            for (size_t at = 0; at < css.size();) {
                const size_t z = std::min(css.find(L';', at), css.size()), c = css.find(L':', at);
                if (c < z && Trim(css.substr(at, c - at)) == name) return Trim(css.substr(c + 1, z - c - 1));
                at = z + 1;
            }
            return wstring();
        };
        const wstring weight = prop(L"font-weight"), deco = prop(L"text-decoration") + prop(L"text-decoration-line");
        if (!weight.empty()) st.b = weight.compare(0, 4, L"bold") == 0 || _wtoi(weight.c_str()) >= 600;
        if (prop(L"font-style") == L"italic") st.i = true;
        if (tag != L"a" && deco.find(L"underline") != wstring::npos) st.u = true;
        if (deco.find(L"line-through") != wstring::npos) st.s = true;
        if (prop(L"display") == L"none" || prop(L"mso-hide") == L"all") st.hidden = true;
        if (prop(L"white-space").compare(0, 3, L"pre") == 0) st.pre = true;
        COLORREF c = 0;
        if (HtmlColor(prop(L"color").empty() ? attr[L"color"] : prop(L"color"), c) && tag != L"a") {
            auto at = std::find(colors.begin(), colors.end(), c);
            if (at == colors.end()) { colors.push_back(c); at = colors.end() - 1; }
            st.color = static_cast<int>(at - colors.begin()) + 1;
        }
        if (tag == L"a" && attr.count(L"href") && !st.hidden) {
            endLink();
            if (space && !lineEmpty) { run(L" "); space = false; }
            inLink = true;
            href = attr[L"href"];
            linkText.clear();
        } else if (tag == L"ul" || tag == L"ol") lists.push_back({ tag == L"ol", 0 });
        else if (tag == L"li" && !st.hidden) {
            const bool n = !lists.empty() && lists.back().numbered;
            run((n ? std::to_wstring(++lists.back().n) + L"." : wstring(L"\x2022")) + L" ");
        }
    }
    endLink();
    while (body.size() > 5 && body.compare(body.size() - 5, 5, "\\par\n") == 0) body.resize(body.size() - 5);
    std::string r = "{\\rtf1\\ansi\\ansicpg1252\\deff0{\\fonttbl{\\f0 Segoe UI;}}{\\colortbl;";
    for (COLORREF c : colors) r += "\\red" + std::to_string(GetRValue(c)) + "\\green" + std::to_string(GetGValue(c)) + "\\blue" + std::to_string(GetBValue(c)) + ";";
    return r + "}\\f0\\fs20 " + body + "}";
}
// The clipboard's "HTML Format" starts with a header that says where the copied part is.
static wstring HtmlFragment(const std::string& s) {
    auto offset = [&](const char* k) { const size_t a = s.find(k); return a == std::string::npos ? std::string::npos : static_cast<size_t>(strtoul(s.c_str() + a + strlen(k), nullptr, 10)); };
    size_t a = offset("StartFragment:"), b = offset("EndFragment:");
    if (a == std::string::npos || b == std::string::npos || a > b || b > s.size()) { a = s.find('<'); b = s.size(); if (a == std::string::npos) return wstring(); }
    return FromUtf8(s.substr(a, b - a));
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

// These boxes take formatted text. Their formatting is saved beside the text, as "notesRtf" and so on.
static bool Formatted(int i) { return kField[i].multi && i != fKeys; }

struct Recipe {
    wstring id;
    wstring f[fCount];
    wstring rtf[fCount];                    // the formatting of the boxes that can have it, blank if there is none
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
    for (int i = 0; i < fKeys; ++i) if (a.f[i] != b.f[i] || a.rtf[i] != b.rtf[i]) return false;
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
            for (int i = 0; i < fCount; ++i)
                if (Formatted(i) && k == wstring(kField[i].key) + L"Rtf") { if (!j.Text(r.rtf[i])) return false; r.rtf[i] = ToLf(r.rtf[i]); return true; }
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
        for (int k = 0; k < fCount; ++k) if (!r.rtf[k].empty()) t += L",\n      " + Quote(wstring(kField[k].key) + L"Rtf") + L": " + Quote(r.rtf[k]);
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
        if (a.f[i] == b.f[i] && a.rtf[i] != b.rtf[i]) { t += L"\n" + wstring(kField[i].label) + L"\n  The same text, with different formatting\n"; continue; }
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

static const int kNoPlace = -1000000;       // no position saved yet: let Windows choose
struct Settings {
    bool dark = true;
    int width = 1240, height = 800;
    bool maximized = false;
    int left = kNoPlace, top = kNoPlace;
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
        else if (k == L"left") s.left = _wtoi(v.c_str());
        else if (k == L"top") s.top = _wtoi(v.c_str());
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
    if (g_set.left != g_base.left || g_set.top != g_base.top) { s.left = g_set.left; s.top = g_set.top; }
    if (g_set.recipeFile != g_base.recipeFile) s.recipeFile = g_set.recipeFile;
    if (g_set.savedKey != g_base.savedKey || g_set.savedSalt != g_base.savedSalt) { s.savedKey = g_set.savedKey; s.savedSalt = g_set.savedSalt; }
    wstring j = wstring(L"{\r\n  \"theme\": \"") + (s.dark ? L"dark" : L"light") + L"\",\r\n  \"width\": " + std::to_wstring(s.width)
        + L",\r\n  \"height\": " + std::to_wstring(s.height) + L",\r\n  \"maximized\": " + (s.maximized ? L"true" : L"false")
        + (s.left == kNoPlace || s.top == kNoPlace ? wstring() : L",\r\n  \"left\": " + std::to_wstring(s.left) + L",\r\n  \"top\": " + std::to_wstring(s.top))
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
// ---------------------------------------------------------------------------
// The boxes with formatted text: RichEdit controls
// ---------------------------------------------------------------------------

static bool g_rich[fCount];                 // which boxes are RichEdits. None are if it isn't available: they are ordinary text boxes then
static HWND g_scratch;                      // a hidden RichEdit, used to tidy text before it goes anywhere
static wstring g_shown[fCount];             // what was loaded last
static wstring g_textWas[fCount], g_rtfWas[fCount];     // the text and formatting when editing began
static const int kNoteTwips = 200;          // 10 points

// Colors are kept as one of a few kinds, so that red stays red and readable in both themes.
// Links have a color of their own, which is how their styling is told apart from the user's formatting.
enum { nText, nRed, nOrange, nGreen, nBlue, nPurple, nGray, nLink, nCount };
static const COLORREF kNoteDark[nCount]  = { RGB(230, 232, 235), RGB(250, 125, 120), RGB(240, 175, 90), RGB(110, 206, 130), RGB(110, 180, 250), RGB(205, 150, 240), RGB(155, 161, 170), RGB(121, 187, 255) };
static const COLORREF kNoteLight[nCount] = { RGB(28, 31, 35), RGB(185, 30, 30), RGB(165, 85, 0), RGB(20, 115, 50), RGB(0, 95, 184), RGB(120, 50, 160), RGB(94, 100, 109), RGB(0, 90, 190) };
static int NoteColorKind(COLORREF c) {
    for (int i = 0; i < nCount; ++i) if (c == kNoteDark[i] || c == kNoteLight[i]) return i;
    const int r = GetRValue(c), g = GetGValue(c), b = GetBValue(c), hi = std::max(r, std::max(g, b)), lo = std::min(r, std::min(g, b)), d = hi - lo;
    if (d < 50) return hi > 80 && hi < 180 ? nGray : nText;
    const int hue = (hi == r ? 60 * (g - b) / d + 360 : hi == g ? 60 * (b - r) / d + 120 : 60 * (r - g) / d + 240) % 360;
    return hue < 15 || hue >= 335 ? nRed : hue < 70 ? nOrange : hue < 170 ? nGreen : hue < 255 ? nBlue : nPurple;
}

struct Stream { std::string* s; size_t at; };
static DWORD CALLBACK StreamOutProc(DWORD_PTR cookie, LPBYTE p, LONG n, LONG* done) {
    reinterpret_cast<Stream*>(cookie)->s->append(reinterpret_cast<char*>(p), static_cast<size_t>(n));
    *done = n;
    return 0;
}
static DWORD CALLBACK StreamInProc(DWORD_PTR cookie, LPBYTE p, LONG n, LONG* done) {
    Stream* x = reinterpret_cast<Stream*>(cookie);
    const size_t k = std::min(static_cast<size_t>(n), x->s->size() - x->at);
    memcpy(p, x->s->data() + x->at, k);
    x->at += k;
    *done = static_cast<LONG>(k);
    return 0;
}
static std::string RichOut(HWND h, bool selection) {
    std::string s;
    Stream x = { &s, 0 };
    EDITSTREAM e = { reinterpret_cast<DWORD_PTR>(&x), 0, StreamOutProc };
    SendMessageW(h, EM_STREAMOUT, SF_RTFNOOBJS | (selection ? SFF_SELECTION : 0), reinterpret_cast<LPARAM>(&e));
    return s;
}
static bool RichIn(HWND h, std::string s, int format) {
    Stream x = { &s, 0 };
    EDITSTREAM e = { reinterpret_cast<DWORD_PTR>(&x), 0, StreamInProc };
    SendMessageW(h, EM_STREAMIN, static_cast<WPARAM>(format), reinterpret_cast<LPARAM>(&e));
    return e.dwError == 0;
}
static LONG RichLength(HWND h) {
    GETTEXTLENGTHEX q = { GTL_NUMCHARS | GTL_PRECISE, 1200 };
    return std::max<LONG>(0, static_cast<LONG>(SendMessageW(h, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&q), 0)));
}
static CHARRANGE RichSel(HWND h) { CHARRANGE r = {}; SendMessageW(h, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&r)); return r; }
static void RichSelect(HWND h, LONG a, LONG b) { CHARRANGE r = { a, b }; SendMessageW(h, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&r)); }
// One character per position, so that positions match the control's own.
static wstring RichRaw(HWND h) {
    vector<wchar_t> b(static_cast<size_t>(RichLength(h)) + 2);
    GETTEXTEX g = { static_cast<DWORD>(b.size() * sizeof(wchar_t)), GT_DEFAULT, 1200, nullptr, nullptr };
    SendMessageW(h, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&g), reinterpret_cast<LPARAM>(b.data()));
    return b.data();
}
static wstring PlainOf(const wstring& raw) {
    wstring r;
    for (size_t i = 0; i < raw.size(); ++i) {
        const wchar_t c = raw[i];
        if (c == L'\r') { r += L'\n'; if (i + 1 < raw.size() && raw[i + 1] == L'\n') ++i; }
        else if (c == L'\n' || c == L'\v' || c == L'\f') r += L'\n';
        else if (c == L'\t' || c == 7) r += L'\t';
        else if (c >= 32 && c != 0xFFFC && !(c >= 0xFFF9 && c <= 0xFFFB)) r += c;
    }
    return r;
}
static wstring RichPlain(HWND h) {
    wstring r = PlainOf(RichRaw(h));
    while (!r.empty() && iswspace(r.back())) r.pop_back();
    return r;
}
static CHARFORMAT2W NoteFormat(COLORREF c) {
    CHARFORMAT2W f = {};
    f.cbSize = sizeof f;
    f.dwMask = CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_STRIKEOUT | CFM_FACE | CFM_SIZE | CFM_COLOR | CFM_BACKCOLOR | CFM_OFFSET | CFM_HIDDEN | CFM_CHARSET;
    f.dwEffects = CFE_AUTOBACKCOLOR;
    f.yHeight = kNoteTwips;
    f.crTextColor = c;
    f.bCharSet = DEFAULT_CHARSET;
    lstrcpynW(f.szFaceName, L"Segoe UI", LF_FACESIZE);
    return f;
}
// Runs 'work' without flicker, and puts the selection, scroll position and read-only state back.
template <class F> static void Quietly(HWND h, F work) {
    const CHARRANGE sel = RichSel(h);
    POINT scroll = {};
    const bool visible = (GetWindowLongW(h, GWL_STYLE) & WS_VISIBLE) != 0, readOnly = (GetWindowLongW(h, GWL_STYLE) & ES_READONLY) != 0;
    const LRESULT events = SendMessageW(h, EM_SETEVENTMASK, 0, 0), modified = SendMessageW(h, EM_GETMODIFY, 0, 0);
    SendMessageW(h, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    if (visible) SendMessageW(h, WM_SETREDRAW, FALSE, 0);                 // turning this back on would show a hidden box
    if (readOnly) SendMessageW(h, EM_SETREADONLY, FALSE, 0);
    work();
    if (readOnly) SendMessageW(h, EM_SETREADONLY, TRUE, 0);
    RichSelect(h, sel.cpMin, sel.cpMax);
    SendMessageW(h, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    SendMessageW(h, EM_SETMODIFY, static_cast<WPARAM>(modified), 0);
    SendMessageW(h, EM_SETEVENTMASK, 0, events);
    if (visible) { SendMessageW(h, WM_SETREDRAW, TRUE, 0); InvalidateRect(h, nullptr, TRUE); }
}
static void RecolorPart(HWND h, const COLORREF* to, LONG a, LONG b) {
    if (a >= b) return;
    RichSelect(h, a, b);
    CHARFORMAT2W f = {};
    f.cbSize = sizeof f;
    SendMessageW(h, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&f));
    if (!(f.dwMask & CFM_COLOR) && b - a > 1) {             // more than one color in here
        const LONG mid = a + (b - a) / 2;
        RecolorPart(h, to, a, mid);
        RecolorPart(h, to, mid, b);
        return;
    }
    const int kind = f.dwEffects & CFE_AUTOCOLOR ? nText : NoteColorKind(f.crTextColor);
    CHARFORMAT2W n = {};
    n.cbSize = sizeof n;
    n.dwMask = CFM_COLOR | CFM_BACKCOLOR | CFM_HIDDEN | (kind == nLink ? CFM_UNDERLINE : 0u);     // link styling comes off here
    n.dwEffects = CFE_AUTOBACKCOLOR;
    n.crTextColor = to[kind == nLink ? nText : kind];
    SendMessageW(h, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&n));
}
// Puts every color into the given theme, and styles whatever is a link now.
static void Paint(HWND h, const COLORREF* to, bool links) {
    RecolorPart(h, to, 0, RichLength(h) + 1);
    const wstring t = links ? RichRaw(h) : wstring();
    for (size_t i = 0; i < t.size();) {
        size_t e = i;
        while (e < t.size() && t[e] > 32 && t[e] != L'<' && t[e] != L'>' && t[e] != L'"') ++e;
        const wstring word = t.substr(i, e - i), link = CleanLink(word);
        if (!link.empty()) {
            const LONG a = static_cast<LONG>(i + word.find(link));
            RichSelect(h, a, a + static_cast<LONG>(link.size()));
            CHARFORMAT2W n = {};
            n.cbSize = sizeof n;
            n.dwMask = CFM_COLOR | CFM_UNDERLINE;
            n.dwEffects = CFE_UNDERLINE;
            n.crTextColor = to[nLink];
            SendMessageW(h, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&n));
        }
        i = e + 1;
    }
}
static void Recolor(HWND h, const COLORREF* to, bool links = true) { Quietly(h, [&] { Paint(h, to, links); }); }
static const COLORREF* NoteColors() { return g_set.dark ? kNoteDark : kNoteLight; }

static void RichSetPlain(HWND h, const wstring& t) {
    // Streamed as Unicode text, because setting text that starts with {\rtf would be read as RTF.
    const wstring s = ToCrLf(t);
    RichIn(h, std::string(reinterpret_cast<const char*>(s.data()), s.size() * sizeof(wchar_t)), SF_TEXT | SF_UNICODE);
    const CHARFORMAT2W f = NoteFormat(NoteColors()[nText]);
    SendMessageW(h, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&f));
    PARAFORMAT2 p = {};
    p.cbSize = sizeof p;
    p.dwMask = PFM_ALIGNMENT | PFM_NUMBERING | PFM_STARTINDENT | PFM_OFFSET;
    p.wAlignment = PFA_LEFT;
    RichSelect(h, 0, -1);
    SendMessageW(h, EM_SETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&p));
    RichSelect(h, 0, 0);
}
static void RichDefaults(HWND h, const COLORREF* colors = NoteColors()) {
    const CHARFORMAT2W f = NoteFormat(colors[nText]);
    SendMessageW(h, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&f));
}
// Fills a RichEdit. The formatting is only used if its text is the same as 'plain', which is the
// one that counts: an older version, or someone editing the file, may have changed just that.
static void RichLoad(HWND h, const wstring& rtf, const wstring& plain) {
    Quietly(h, [&] {
        RichDefaults(h);
        wstring want = plain;
        while (!want.empty() && iswspace(want.back())) want.pop_back();
        std::string clean;
        int dropped = 0;
        bool ok = !rtf.empty() && CleanWholeRtf(ToUtf8(rtf), clean, dropped) && RichIn(h, clean, SF_RTF);
        ok = ok && RichPlain(h) == want;
        if (!ok) RichSetPlain(h, plain);
        Paint(h, NoteColors(), true);
    });
    RichSelect(h, 0, 0);
    SendMessageW(h, EM_SCROLLCARET, 0, 0);
    SendMessageW(h, EM_EMPTYUNDOBUFFER, 0, 0);
    SendMessageW(h, EM_SETMODIFY, FALSE, 0);
}
// Blank if there is no formatting worth keeping. Works on a copy, so the box and its undo list aren't touched.
static wstring RichFormatting(HWND box) {
    std::string clean;
    int dropped = 0;
    HWND h = g_scratch;
    RichDefaults(h, kNoteDark);             // always saved in the same colors, so the theme doesn't count as a difference
    if (RichLength(box) == 0 || !CleanWholeRtf(RichOut(box, false), clean, dropped) || !RichIn(h, clean, SF_RTF)) return wstring();
    Recolor(h, kNoteDark, false);
    RichSelect(h, 0, RichLength(h));
    CHARFORMAT2W f = {};
    f.cbSize = sizeof f;
    SendMessageW(h, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&f));
    PARAFORMAT2 p = {};
    p.cbSize = sizeof p;
    SendMessageW(h, EM_GETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&p));
    const DWORD c = CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_STRIKEOUT, all = c | CFM_FACE | CFM_SIZE | CFM_COLOR, q = PFM_ALIGNMENT | PFM_NUMBERING | PFM_STARTINDENT | PFM_OFFSET;
    if ((f.dwMask & all) == all && !(f.dwEffects & c) && f.yHeight == kNoteTwips && lstrcmpiW(f.szFaceName, L"Segoe UI") == 0 && NoteColorKind(f.crTextColor) == nText
        && (p.dwMask & q) == q && (p.wAlignment == PFA_LEFT || p.wAlignment == 0) && p.wNumbering == 0 && p.dxStartIndent == 0 && p.dxOffset == 0 && !(p.wEffects & PFE_TABLE)) return wstring();
    const std::string raw = RichOut(h, false);
    if (!CleanWholeRtf(raw, clean, dropped) || clean.size() > kMaxRtf) return wstring();
    wstring r;
    for (char ch : clean) if (static_cast<unsigned char>(ch) < 127 && ch != '\r' && ch != '\0') r += static_cast<wchar_t>(ch);
    return r;
}
static wstring BoxText(int i) {
    if (g_rich[i]) return RichPlain(g_box[i]);
    wstring t = ToLf(WindowText(g_box[i]));
    while (!t.empty() && iswspace(t.back())) t.pop_back();
    return t;
}
static wstring BoxFormatting(int i) { return g_rich[i] ? RichFormatting(g_box[i]) : wstring(); }
static void ShowBox(int i) {
    HWND h = g_box[i];
    const wstring plain = g_haveCur ? g_cur.f[i] : wstring(), rtf = g_haveCur ? g_cur.rtf[i] : wstring(), key = rtf + L'\x1' + plain;
    if (!g_rich[i]) { if (WindowText(h) != ToCrLf(plain)) SetWindowTextW(h, ToCrLf(plain).c_str()); return; }
    wstring want = plain;
    while (!want.empty() && iswspace(want.back())) want.pop_back();
    if (key == g_shown[i] && !SendMessageW(h, EM_GETMODIFY, 0, 0) && RichPlain(h) == want) return;
    RichLoad(h, rtf, plain);
    g_shown[i] = key;
}
// Compared with what the box itself held when editing began, in case it can't show every character in the file.
static bool BoxChanged(int i) {
    if (BoxText(i) != g_textWas[i]) return true;
    return g_rich[i] && SendMessageW(g_box[i], EM_GETMODIFY, 0, 0) && RichFormatting(g_box[i]) != g_rtfWas[i];
}
// Puts a box into a recipe, with text and formatting that agree with each other.
static void TakeBox(int i, Recipe& r) {
    if (!BoxChanged(i)) { r.f[i] = g_cur.f[i]; r.rtf[i] = g_cur.rtf[i]; return; }
    r.f[i] = BoxText(i);
    r.rtf[i] = BoxFormatting(i);
    if (r.rtf[i].empty()) return;
    std::string clean;
    int dropped = 0;
    RichDefaults(g_scratch);
    if (CleanWholeRtf(ToUtf8(r.rtf[i]), clean, dropped) && RichIn(g_scratch, clean, SF_RTF) && !RichPlain(g_scratch).empty()) r.f[i] = RichPlain(g_scratch);
    else r.rtf[i].clear();
}

static Recipe FromForm() {
    Recipe r = g_cur;
    for (int i = 0; i < fKeys; ++i) {       // license keys are handled when saving
        r.f[i] = kField[i].multi ? BoxText(i) : Trim(ToLf(WindowText(g_box[i])));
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
    for (int i = 0; i < fKeys; ++i)
        if (kField[i].multi ? BoxChanged(i) : Trim(ToLf(WindowText(g_box[i]))) != Trim(g_cur.f[i])) return true;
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
    for (int i = 0; i < fCount; ++i) if (g_rich[i]) SendMessageW(g_box[i], EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(g_editing ? T().input : T().panel));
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
        if (Formatted(i)) { ShowBox(i); continue; }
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
    if (!g_bookError.empty() || !SameTime(FileTimeOf(RecipeFile()), g_bookTime)) Reload();     // a file that was in use may be fine now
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
    for (int i = 0; i < fCount; ++i) if (Formatted(i)) { g_textWas[i] = BoxText(i); g_rtfWas[i] = BoxFormatting(i); }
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
    for (int i = 0; i < fCount; ++i) { r.f[i] = g_cur.f[i]; r.rtf[i] = g_cur.rtf[i]; }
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
    for (int i = 0; i < fCount; ++i) if (Formatted(i)) TakeBox(i, r);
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
    if (g_rich[fSettings] && h == g_box[fSettings]) {
        POINTL p = { GET_X_LPARAM(at), GET_Y_LPARAM(at) };
        const wstring t = RichRaw(h);
        size_t a = static_cast<size_t>(std::max<LRESULT>(0, SendMessageW(h, EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&p))));
        a = std::min(a, t.size());
        while (a > 0 && !wcschr(L"\r\n\v\f", t[a - 1])) --a;
        const size_t b = std::min(t.find_first_of(L"\r\n\v\f", a), t.size());
        const wstring v = ValueOfLine(t.substr(a, b - a));
        if (v.empty()) return;
        RichSelect(h, static_cast<LONG>(a), static_cast<LONG>(b));
        CopyWithStatus(v, L"\"" + v + L"\"");
        return;
    }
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
// Shows a file or folder in File Explorer. Never runs anything.
static void ShowInExplorer(wstring p, const wchar_t* ifBad) {
    if (p.size() > 1 && p.front() == L'"' && p.back() == L'"') p = p.substr(1, p.size() - 2);
    const bool unc = p.compare(0, 2, L"\\\\") == 0, drive = p.size() > 2 && iswalpha(p[0]) && p[1] == L':' && p[2] == L'\\';
    if ((!unc && !drive) || p.find(L'"') != wstring::npos) { SetStatus(ifBad); return; }
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    DWORD a = GetFileAttributesW(p.c_str()), e = GetLastError();
    SetCursor(old);
    if (a == INVALID_FILE_ATTRIBUTES) { SetStatus(L"Can't open " + p + L": " + ErrorText(e)); return; }
    wstring args = (a & FILE_ATTRIBUTE_DIRECTORY ? L"\"" : L"/select,\"") + p + L"\"";
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(g_wnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32) SetStatus(L"Couldn't open File Explorer.");
}
static void OpenMedia() { ShowInExplorer(g_cur.f[fMedia], L"The media path has to start with \\\\server\\share or a drive letter."); }

// ---- Formatted boxes: links, copy and paste ----

// A link ends at a space, but a path may not: \\srv\media\Auto CAD.zip. This takes the longest part of the line that exists.
static wstring LongestPath(const wstring& link, const wstring& line) {
    wstring t = line.substr(0, line.find_first_of(L"\"<>|\t"));
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    for (int i = 0; i < 20 && t.size() > link.size(); ++i) {
        while (t.size() > link.size() && wcschr(L" .,;:!?'", t.back())) t.pop_back();
        if (t.size() <= link.size()) break;
        if (GetFileAttributesW(t.c_str()) != INVALID_FILE_ATTRIBUTES) { SetCursor(old); return t; }
        const DWORD e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND && e != ERROR_INVALID_NAME && e != ERROR_BAD_PATHNAME && e != ERROR_BAD_NET_NAME) break;      // the server can't be reached: don't keep asking
        t = t.substr(0, t.find_last_of(L' '));
    }
    SetCursor(old);
    return link;
}
// The text from the start of the link at 'pos' to the end of its line.
static wstring RestOfLine(HWND h, LONG pos) {
    const wstring t = RichRaw(h), link = LinkAt(t, static_cast<size_t>(std::max<LONG>(0, pos)));
    size_t a = std::min(static_cast<size_t>(std::max<LONG>(0, pos)), t.size());
    while (a > 0 && t[a - 1] > 32 && !wcschr(L"<>\"", t[a - 1])) --a;
    a = link.empty() ? wstring::npos : t.find(link, a);
    return a == wstring::npos ? wstring() : t.substr(a, std::min(t.find_first_of(L"\r\n\v\f\a", a), t.size()) - a);
}
static void OpenLink(const wstring& found, const wstring& line = wstring()) {
    const LinkKind k = KindOfLink(found);
    if (k == LinkKind::Path) { ShowInExplorer(Starts(found, L"file:") || found.find(L"%20") != wstring::npos ? PathOfLink(found) : LongestPath(found, line), L"That link can't be opened."); return; }
    if (k != LinkKind::Web) { SetStatus(L"There's no link here that can be opened."); return; }
    const wstring url = Starts(found, L"www.") ? L"https://" + found : found;
    SetStatus(reinterpret_cast<INT_PTR>(ShellExecuteW(g_wnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32 ? L"Opened " + url : L"Couldn't open " + url);
}
static wstring LinkAtCaret(HWND h) { return LinkAt(RichRaw(h), static_cast<size_t>(std::max<LONG>(0, RichSel(h).cpMin))); }

static UINT RtfFormat() { static const UINT f = RegisterClipboardFormatW(L"Rich Text Format"); return f; }
static UINT HtmlFormat() { static const UINT f = RegisterClipboardFormatW(L"HTML Format"); return f; }
static bool OpenClip() {
    for (int i = 0; i < 5; ++i) { if (OpenClipboard(g_wnd)) return true; Sleep(30); }       // remote sessions often hold it briefly
    return false;
}
static std::string ClipBytes(UINT format) {
    std::string s;
    if (HANDLE h = GetClipboardData(format))
        if (const char* p = static_cast<const char*>(GlobalLock(h))) { s.assign(p, std::min<size_t>(GlobalSize(h), 32u * 1024 * 1024)); GlobalUnlock(h); }
    return s;
}
static bool PutClip(UINT format, const void* data, size_t n) {
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, n);
    if (!h) return false;
    if (void* p = GlobalLock(h)) { memcpy(p, data, n); GlobalUnlock(h); }
    if (SetClipboardData(format, h)) return true;
    GlobalFree(h);
    return false;
}
// Copies as text and as RTF. Colors go out as they look on white paper, whatever the theme.
static bool CopyRich(const std::string& rtf, wstring text = wstring()) {
    std::string clean, out;
    int dropped = 0;
    RichDefaults(g_scratch, kNoteLight);
    if (!CleanWholeRtf(rtf, clean, dropped) || !RichIn(g_scratch, clean, SF_RTF)) return false;
    Recolor(g_scratch, kNoteLight);
    if (text.empty()) text = RichPlain(g_scratch);
    text = ToCrLf(text);
    out = RichOut(g_scratch, false);
    if (text.empty() || !OpenClip()) return false;
    EmptyClipboard();
    const bool ok = PutClip(CF_UNICODETEXT, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
    PutClip(RtfFormat(), out.c_str(), out.size() + 1);
    CloseClipboard();
    return ok;
}
static void CopySelection(HWND h, bool cut) {
    const CHARRANGE r = RichSel(h);
    if (r.cpMin == r.cpMax) return;
    const wstring raw = RichRaw(h);
    const size_t from = std::min(static_cast<size_t>(std::max<LONG>(0, r.cpMin)), raw.size()), to = std::min(static_cast<size_t>(std::max<LONG>(0, r.cpMax)), raw.size());
    const wstring text = PlainOf(raw.substr(from, to - from));          // spaces at the end count too
    if (text.empty()) return;
    if (!CopyRich(RichOut(h, true), text)) { SetStatus(L"The clipboard is busy, so nothing was copied. Try again."); return; }
    if (cut && !(GetWindowLongW(h, GWL_STYLE) & ES_READONLY)) SendMessageW(h, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
}
// Moves the tidied text from the scratch control into the box, as one step to undo.
static bool InsertScratch(HWND h, bool checkSize, bool& tooLong) {
    LONG end = RichLength(g_scratch);
    const wstring raw = RichRaw(g_scratch);
    while (end > 0 && static_cast<size_t>(end) <= raw.size() && (raw[static_cast<size_t>(end) - 1] == L'\r' || raw[static_cast<size_t>(end) - 1] == L'\n')) --end;
    if (end == 0) return false;
    RichSelect(g_scratch, 0, end);
    std::string out;
    int dropped = 0;
    if (!CleanWholeRtf(RichOut(g_scratch, true), out, dropped)) return false;
    tooLong = checkSize && out.size() + RichOut(h, false).size() > kMaxRtf;
    if (tooLong) return false;
    const size_t first = out.find("\\pard");      // don't take on the style of the text being replaced
    if (first != std::string::npos) out.insert(first + 5, "\\b0\\i0\\ulnone\\strike0");
    const CHARRANGE sel = RichSel(h);
    const bool all = sel.cpMin == 0 && sel.cpMax >= RichLength(h), lines = raw.substr(0, static_cast<size_t>(end)).find(L'\r') != wstring::npos;
    if (!RichIn(h, out, SF_RTF | SFF_SELECTION)) return false;
    if (all || lines) {                     // the last line keeps its own indent, not that of what was there before
        PARAFORMAT2 p = {}, now = {};
        p.cbSize = now.cbSize = sizeof p;
        RichSelect(g_scratch, end, end);
        SendMessageW(g_scratch, EM_GETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&p));
        SendMessageW(h, EM_GETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&now));
        p.dwMask = PFM_STARTINDENT | PFM_OFFSET | PFM_NUMBERING | PFM_ALIGNMENT;
        if (now.dxStartIndent != p.dxStartIndent || now.dxOffset != p.dxOffset || now.wNumbering != p.wNumbering || now.wAlignment != p.wAlignment) SendMessageW(h, EM_SETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&p));
    }
    SendMessageW(h, EM_SETMODIFY, TRUE, 0);
    SendMessageW(h, EM_SCROLLCARET, 0, 0);
    return true;
}
static void PasteInto(HWND h, bool textOnly) {
    if (GetWindowLongW(h, GWL_STYLE) & ES_READONLY) { SetStatus(L"Press Edit first (Ctrl+E)."); return; }
    if (!OpenClip()) { SetStatus(L"The clipboard is busy. Try again."); return; }
    std::string rtf, html, uni;
    if (!textOnly) { rtf = ClipBytes(RtfFormat()); if (rtf.empty()) html = ClipBytes(HtmlFormat()); }
    uni = ClipBytes(CF_UNICODETEXT);
    CloseClipboard();
    wstring text(reinterpret_cast<const wchar_t*>(uni.data()), uni.size() / sizeof(wchar_t));
    text = text.substr(0, text.find(L'\0'));
    const wstring one = Trim(text);
    const bool bareLink = !one.empty() && CleanLink(one) == one;        // goes in as it is
    int dropped = 0;
    std::string in, clean;
    if (!bareLink && !rtf.empty()) in = rtf;
    else if (!bareLink && !html.empty()) in = HtmlToRtf(HtmlFragment(html), dropped);
    bool tooLong = false;
    if (!in.empty() && CleanWholeRtf(in, clean, dropped)) {
        clean.insert(clean.size() - 1, "\\par");         // closes the last paragraph, or its indent is ignored
        RichDefaults(g_scratch);
        if (RichIn(g_scratch, clean, SF_RTF) && !RichPlain(g_scratch).empty()) {
            Recolor(g_scratch, NoteColors());
            if (InsertScratch(h, true, tooLong)) {
                SetStatus(dropped ? L"Pasted without " + std::to_wstring(dropped) + (dropped == 1 ? L" picture or embedded item." : L" pictures or embedded items.") + L" These boxes hold text only." : wstring(L"Pasted."));
                return;
            }
        }
    }
    if (one.empty()) { SetStatus(L"There's no text on the clipboard."); return; }
    const wstring say = tooLong ? L"Pasted as plain text, because there's too much formatting." : L"Pasted.";
    RichSetPlain(g_scratch, ToLf(bareLink ? one : text));
    Recolor(g_scratch, NoteColors());
    if (!InsertScratch(h, false, tooLong)) { SendMessageW(h, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text.c_str())); SendMessageW(h, EM_SETMODIFY, TRUE, 0); }
    SetStatus(say);
}
// Text typed at the end of a link, or over one, shouldn't look like part of it.
static void LeaveLink(HWND h) {
    CHARFORMAT2W f = {};
    f.cbSize = sizeof f;
    SendMessageW(h, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&f));
    CHARRANGE sel = RichSel(h);
    const bool mixed = !(f.dwMask & CFM_COLOR);
    if (!mixed && ((f.dwEffects & CFE_AUTOCOLOR) || NoteColorKind(f.crTextColor) != nLink)) return;
    if (sel.cpMin != sel.cpMax) {
        SendMessageW(h, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
        sel = RichSel(h);
        SendMessageW(h, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&f));
        if ((f.dwEffects & CFE_AUTOCOLOR) || NoteColorKind(f.crTextColor) != nLink) return;
    }
    const wstring t = RichRaw(h);
    const size_t at = static_cast<size_t>(std::max<LONG>(0, sel.cpMin));
    if (at > 0 && at < t.size() && t[at] > 32 && !wcschr(L"<>\"", t[at]) && !LinkAt(t, at).empty()) return;     // in the middle of a link: it stays a link
    CHARFORMAT2W n = {};
    n.cbSize = sizeof n;
    n.dwMask = CFM_COLOR | CFM_UNDERLINE;
    n.crTextColor = NoteColors()[nText];
    SendMessageW(h, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&n));
}
static void ToggleStyle(HWND h, DWORD mask, DWORD effect) {
    if (RichSel(h).cpMin == RichSel(h).cpMax) LeaveLink(h);
    CHARFORMAT2W f = {};
    f.cbSize = sizeof f;
    SendMessageW(h, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&f));
    const bool on = (f.dwMask & mask) && (f.dwEffects & effect);
    CHARFORMAT2W n = {};
    n.cbSize = sizeof n;
    n.dwMask = mask;
    n.dwEffects = on ? 0 : effect;
    SendMessageW(h, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&n));
}
static void RichMenu(HWND h, POINT pt) {
    const bool edit = !(GetWindowLongW(h, GWL_STYLE) & ES_READONLY);
    CHARRANGE r = RichSel(h);
    if (pt.x == -1 && pt.y == -1) {                         // opened from the keyboard
        POINTL at = {};
        SendMessageW(h, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&at), r.cpMin);
        pt = { at.x, at.y + S(18) };
        ClientToScreen(h, &pt);
    } else if (r.cpMin == r.cpMax) {
        POINT c = pt;
        ScreenToClient(h, &c);
        POINTL at = { c.x, c.y };
        const LONG pos = static_cast<LONG>(SendMessageW(h, EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&at)));
        RichSelect(h, pos, pos);
        r = RichSel(h);
    }
    const wstring link = LinkAtCaret(h);
    auto on = [](bool b) { return static_cast<UINT>(b ? MF_STRING : MF_STRING | MF_GRAYED); };
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, on(!link.empty()), 1, L"Open link");
    AppendMenuW(m, on(!link.empty()), 2, L"Copy link");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, on(edit && r.cpMin != r.cpMax), 3, L"Cut\tCtrl+X");
    AppendMenuW(m, on(r.cpMin != r.cpMax), 4, L"Copy\tCtrl+C");
    AppendMenuW(m, on(edit), 5, L"Paste\tCtrl+V");
    AppendMenuW(m, on(edit), 6, L"Paste as plain text\tCtrl+Shift+V");
    AppendMenuW(m, MF_STRING, 7, L"Select all\tCtrl+A");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, on(edit), 8, L"Bold\tCtrl+B");
    AppendMenuW(m, on(edit), 9, L"Italic\tCtrl+I");
    AppendMenuW(m, on(edit), 10, L"Underline\tCtrl+U");
    AppendMenuW(m, on(edit && SendMessageW(h, EM_CANUNDO, 0, 0)), 11, L"Undo\tCtrl+Z");
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    switch (cmd) {
    case 1: OpenLink(link, RestOfLine(h, RichSel(h).cpMin)); break;
    case 2: CopyWithStatus(link, link); break;
    case 3: CopySelection(h, true); break;
    case 4: CopySelection(h, false); break;
    case 5: PasteInto(h, false); break;
    case 6: PasteInto(h, true); break;
    case 7: RichSelect(h, 0, -1); break;
    case 8: ToggleStyle(h, CFM_BOLD, CFE_BOLD); break;
    case 9: ToggleStyle(h, CFM_ITALIC, CFE_ITALIC); break;
    case 10: ToggleStyle(h, CFM_UNDERLINE, CFE_UNDERLINE); break;
    case 11: SendMessageW(h, EM_UNDO, 0, 0); break;
    default: break;
    }
}
// The link under the mouse. The control reports the nearest character, so check that it's really there.
static wstring LinkAtPoint(HWND h, POINT p, LONG* where = nullptr) {
    POINTL at = { p.x, p.y }, a = {}, b = {};
    const LONG pos = static_cast<LONG>(SendMessageW(h, EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&at)));
    if (pos < 0) return wstring();
    if (where) *where = pos;
    SendMessageW(h, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&a), pos);
    SendMessageW(h, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&b), pos + 1);
    if (p.y < a.y - S(2) || p.y > a.y + S(24) || p.x < a.x - S(12) || p.x > std::max(a.x, b.y == a.y ? b.x : a.x) + S(12)) return wstring();
    return LinkAt(RichRaw(h), static_cast<size_t>(pos));
}
static wstring g_pressed;                   // the link the mouse button went down on
static wstring g_openLine;                  // the rest of its line
static wstring g_openSoon;                  // a link clicked in "Settings to enter", where a double-click copies instead
static const UINT_PTR kOpenTimer = 0x5242;
static LRESULT CALLBACK RichProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0, shift = GetKeyState(VK_SHIFT) < 0, edit = !(GetWindowLongW(h, GWL_STYLE) & ES_READONLY);
    switch (m) {
    case WM_GETDLGCODE:
        if (w == VK_TAB && !ctrl) return DLGC_WANTCHARS | DLGC_WANTARROWS;      // Tab moves on, as in the other boxes
        return DefSubclassProc(h, m, w, l) & ~static_cast<LRESULT>(DLGC_HASSETSEL);     // and doesn't select everything on arrival
    case WM_LBUTTONDOWN:
        g_pressed = LinkAtPoint(h, { GET_X_LPARAM(l), GET_Y_LPARAM(l) });
        if (edit && ctrl && !g_pressed.empty()) { SetFocus(h); return 0; }      // Ctrl+click would select the sentence
        break;
    case WM_LBUTTONUP: {
        const LRESULT r = DefSubclassProc(h, m, w, l);
        LONG at = 0;
        const wstring link = LinkAtPoint(h, { GET_X_LPARAM(l), GET_Y_LPARAM(l) }, &at), was = g_pressed;
        g_pressed.clear();
        const CHARRANGE sel = RichSel(h);
        if (link.empty() || link != was || (sel.cpMin != sel.cpMax && !(edit && ctrl))) return r;      // selecting text, not clicking
        if (edit && !ctrl) SetStatus(L"Hold Ctrl and click to open a link while you're editing.");
        else if (!edit && h == g_box[fSettings]) { g_openSoon = link; g_openLine = RestOfLine(h, at); SetTimer(h, kOpenTimer, GetDoubleClickTime(), nullptr); }
        else OpenLink(link, RestOfLine(h, at));
        return r;
    }
    case WM_LBUTTONDBLCLK:
        if (g_editing || h != g_box[fSettings]) break;
        KillTimer(h, kOpenTimer);
        CopyLineValue(h, l);
        return 0;
    case WM_TIMER:
        if (w != kOpenTimer) break;
        KillTimer(h, kOpenTimer);
        OpenLink(wstring(g_openSoon), wstring(g_openLine));
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT && (!edit || ctrl)) {
            POINT p;
            if (GetCursorPos(&p) && ScreenToClient(h, &p) && !LinkAtPoint(h, p).empty()) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        }
        break;
    case WM_PASTE: PasteInto(h, false); return 0;
    case WM_COPY: CopySelection(h, false); return 0;
    case WM_CUT: CopySelection(h, true); return 0;
    case WM_CONTEXTMENU: RichMenu(h, { GET_X_LPARAM(l), GET_Y_LPARAM(l) }); return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) return 0;
        if (w == VK_RETURN && !edit) { const wstring u = LinkAtCaret(h); if (!u.empty()) OpenLink(u, RestOfLine(h, RichSel(h).cpMin)); return 0; }
        if (w == VK_RETURN) LeaveLink(h);
        if (shift && w == VK_INSERT) { PasteInto(h, false); return 0; }
        if (shift && !ctrl && w == VK_DELETE) { CopySelection(h, true); return 0; }
        if (ctrl) switch (w) {
        case 'V': PasteInto(h, shift); return 0;
        case 'C': case VK_INSERT: CopySelection(h, false); return 0;
        case 'X': CopySelection(h, true); return 0;
        case 'A': RichSelect(h, 0, -1); return 0;
        case 'B': if (edit) ToggleStyle(h, CFM_BOLD, CFE_BOLD); return 0;
        case 'I': if (edit) ToggleStyle(h, CFM_ITALIC, CFE_ITALIC); return 0;
        case 'U': if (edit) ToggleStyle(h, CFM_UNDERLINE, CFE_UNDERLINE); return 0;
        default: break;
        }
        break;
    case WM_CHAR:
        if (w == VK_ESCAPE || (ctrl && w < 32 && w != VK_RETURN)) return 0;
        if (edit && w >= 32) LeaveLink(h);
        break;
    case WM_IME_STARTCOMPOSITION:
        if (edit) LeaveLink(h);
        break;
    default: break;
    }
    return DefSubclassProc(h, m, w, l);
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
static bool RichBox(HWND h) {
    if (h == g_scratch) return true;
    for (int i = 0; i < fCount; ++i) if (g_rich[i] && g_box[i] == h) return true;
    return false;
}
static void MakeFonts() {
    for (HFONT f : { g_font, g_bold }) if (f) DeleteObject(f);
    auto make = [](int weight) { return CreateFontW(-S(13), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"); };
    g_font = make(FW_NORMAL);
    g_bold = make(FW_SEMIBOLD);
    for (HWND c = GetWindow(g_wnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) if (!RichBox(c)) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), FALSE);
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
    for (int i = 0; i < fCount; ++i) {
        if (!g_rich[i]) continue;
        RichDefaults(g_box[i]);
        Recolor(g_box[i], NoteColors());
        SendMessageW(g_box[i], EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(g_editing ? T().input : T().panel));
        SendMessageW(g_box[i], EM_EMPTYUNDOBUFFER, 0, 0);       // or Undo would bring back the other theme's colors
    }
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
static void CopyKeyText(HWND h, bool cut) {
    DWORD a = 0, b = 0;
    SendMessageW(h, EM_GETSEL, reinterpret_cast<WPARAM>(&a), reinterpret_cast<LPARAM>(&b));
    wstring t = WindowText(h);
    if (a < b && b <= t.size() && (g_keysShown || g_keysEditing)) {
        wstring part = t.substr(a, b - a);
        const bool ok = CopyText(part, true);
        SetStatus(ok ? L"Copied the selected text." : L"The clipboard is busy, so nothing was copied. Try again.");
        if (ok && cut && g_keysEditing) SendMessageW(h, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
        Wipe(part);
    }
    Wipe(t);
}
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (h == g_box[fKeys]) {                // license keys stay out of the clipboard history, however they're copied
        const bool ctrl = GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0, shift = GetKeyState(VK_SHIFT) < 0;
        if (m == WM_COPY || m == WM_CUT) { CopyKeyText(h, m == WM_CUT); return 0; }
        if (m == WM_KEYDOWN && ctrl && (w == 'C' || w == VK_INSERT)) { CopyKeyText(h, false); return 0; }
        if (m == WM_KEYDOWN && ((ctrl && w == 'X') || (shift && !ctrl && w == VK_DELETE))) { CopyKeyText(h, true); return 0; }
        if (m == WM_CHAR && (w == 3 || w == 24)) return 0;
    }
    // Moving into a long box with Tab shouldn't select it all, where one key would replace everything.
    if (m == WM_GETDLGCODE && (GetWindowLongW(h, GWL_STYLE) & ES_MULTILINE)) return DefSubclassProc(h, m, w, l) & ~static_cast<LRESULT>(DLGC_HASSETSEL);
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
    static const HMODULE rich = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    g_scratch = rich ? CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | ES_MULTILINE | ES_NOOLEDRAGDROP, 0, 0, 400, 100, g_wnd, nullptr, g_inst, nullptr) : nullptr;
    if (g_scratch) SendMessageW(g_scratch, EM_EXLIMITTEXT, 0, 4000000);
    for (int i = 0; i < fCount; ++i) {
        g_box[i] = nullptr;
        g_shown[i].clear();
        if (Formatted(i) && g_scratch) g_box[i] = make(MSFTEDIT_CLASS, L"", many | ES_NOOLEDRAGDROP, idField + i);
        g_rich[i] = g_box[i] != nullptr;
        if (g_rich[i]) {
            SendMessageW(g_box[i], EM_EXLIMITTEXT, 0, 200000);
            RichDefaults(g_box[i]);
        }
        if (!g_box[i]) {
            g_box[i] = make(L"EDIT", L"", kField[i].multi ? many : one, idField + i);
            SendMessageW(g_box[i], EM_SETLIMITTEXT, kField[i].multi ? 200000 : 2000, 0);
        }
        if (i == fMedia) g_openMedia = make(L"BUTTON", L"Open folder", BS_OWNERDRAW, idOpenMedia);
        if (i == fKeys) g_showKeys = make(L"BUTTON", L"Show", BS_OWNERDRAW, idShowKeys);
        g_copy[i] = make(L"BUTTON", L"Copy", BS_OWNERDRAW, idCopyField + i);
        SetWindowSubclass(g_box[i], g_rich[i] ? RichProc : EditProc, 1, 0);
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
        if (g_rich[i] && !g_cur.rtf[i].empty() && CopyRich(ToUtf8(g_cur.rtf[i]))) { SetStatus(L"Copied " + wstring(kField[i].label) + L", with formatting."); return; }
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

// Remembers where the window is and how big. The size is kept in 96-DPI units.
static void SavePlace() {
    WINDOWPLACEMENT p = {};
    p.length = sizeof p;
    if (GetWindowPlacement(g_wnd, &p)) {
        RECT r = p.rcNormalPosition;
        g_set.maximized = p.showCmd == SW_SHOWMAXIMIZED || (p.showCmd == SW_SHOWMINIMIZED && (p.flags & WPF_RESTORETOMAXIMIZED));
        if (IsIconic(g_wnd) || IsZoomed(g_wnd)) {           // this rectangle doesn't count a taskbar at the top or left
            MONITORINFO m = {};
            m.cbSize = sizeof m;
            if (GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &m)) OffsetRect(&r, m.rcWork.left - m.rcMonitor.left, m.rcWork.top - m.rcMonitor.top);
        } else GetWindowRect(g_wnd, &r);                    // also right when the window is snapped to a side
        g_set.left = r.left;
        g_set.top = r.top;
        g_set.width = MulDiv(r.right - r.left, 96, g_dpi);
        g_set.height = MulDiv(r.bottom - r.top, 96, g_dpi);
    }
    SaveSettings();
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
                if (i == fSettings && !g_editing && g_haveCur && !g_cur.f[i].empty()) t += L"  (double-click to copy)";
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
    case WM_ENDSESSION:
        if (w) SavePlace();                                 // signing out or shutting down
        return 0;
    case WM_QUERYENDSESSION:
        return !Dirty();                                    // don't lose an edit when signing out
    case WM_CLOSE: {
        if (Dirty()) {
            int a = Ask(L"Save your changes before closing?", MB_YESNOCANCEL | MB_ICONQUESTION);
            if (a == IDCANCEL || (a == IDYES && !SaveEdit())) return 0;
        }
        SavePlace();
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
    if (wnd) { RestorePlace(wnd); ShowWindow(wnd, g_set.maximized ? SW_SHOWMAXIMIZED : show); UpdateWindow(wnd); }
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
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN && !(msg.lParam & (1 << 30)) && (SendMessageW(msg.hwnd, WM_GETDLGCODE, 0, 0) & DLGC_BUTTON) && GetParent(msg.hwnd) == wnd) {
            SendMessageW(msg.hwnd, BM_CLICK, 0, 0);         // Enter presses the button that has the focus
            continue;
        }
        if (TranslateAcceleratorW(wnd, acc, &msg) || IsDialogMessageW(wnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
#endif
