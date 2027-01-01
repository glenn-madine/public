// cmlog.cpp - See cmlog.h.

#include "cmlog.h"
#include <cstdint>
#include <set>

size_t ScanCcm(const wstring& t, bool skipCut, const std::function<void(CcmRecord&)>& found) {
    static const wchar_t kStart[] = L"<![LOG[";
    size_t used = 0;
    for (size_t at = 0; (at = t.find(kStart, at)) != wstring::npos;) {
        const size_t text = at + 7, end = t.find(L"]LOG]!>", text);
        if (end == wstring::npos) break;
        if (skipCut) { const size_t next = t.find(kStart, text); if (next < end) { at = next; continue; } }
        const size_t from = end + 7;
        size_t to = from;
        bool quoted = false;
        for (; to < t.size(); ++to) { if (t[to] == L'"') quoted = !quoted; else if (t[to] == L'>' && !quoted) break; }
        if (to >= t.size()) break;                  // still being written
        CcmRecord r;
        r.at = at;
        r.text = t.substr(text, end - text);
        for (size_t i = from; i < to;) {            // name="value" pairs
            while (i < to && (iswspace(t[i]) || t[i] == L'<')) ++i;
            const size_t n = i;
            while (i < to && t[i] != L'=' && !iswspace(t[i])) ++i;
            const wstring name = t.substr(n, i - n);
            while (i < to && t[i] != L'"') ++i;
            if (i >= to) break;
            const size_t v = ++i;
            while (i < to && t[i] != L'"') ++i;
            const wstring value = t.substr(v, i - v);
            ++i;
            if (name == L"time") r.time = value;
            else if (name == L"date") r.date = value;
            else if (name == L"component") r.component = value;
            else if (name == L"type") r.type = _wtoi(value.c_str());
            else if (name == L"thread") r.thread = value;
            else if (name == L"file") r.file = value;
        }
        if (r.type < 0 || r.type > 3) r.type = 1;
        found(r);
        used = at = to + 1;
    }
    return used;
}

// ---------------------------------------------------------------------------
// Error codes. 'brief' fits in a list; 'full' replaces Windows' own text where that isn't helpful.
// ---------------------------------------------------------------------------

static const struct { DWORD code; const wchar_t* brief; const wchar_t* full; } kCodes[] = {
    { 0x87D00324, L"not detected after installing", L"ConfigMgr: the application was not detected after installation completed (check the detection method)." },
    { 0x87D00325, L"still detected after uninstalling", L"ConfigMgr: the application was still detected after uninstall completed." },
    { 0x87D00213, L"the installation took too long", L"ConfigMgr: timeout occurred while waiting for the installation to finish (max run time)." },
    { 0x80041001, L"a WMI call failed", L"WBEM_E_FAILED - WMI call failed." },
    { 0x80041002, L"a WMI object wasn't found, usually harmless", L"WBEM_E_NOT_FOUND - WMI object not found (usually harmless in AppEnforce: no previous status instance)." },
    { 0x80041003, L"WMI access denied", L"WBEM_E_ACCESS_DENIED - WMI access denied." },
    { 0x8004100E, L"a WMI namespace is missing", L"WBEM_E_INVALID_NAMESPACE - a WMI namespace is missing." },
    { 0x80041010, L"a WMI class is missing", L"WBEM_E_INVALID_CLASS - WMI class does not exist (possible WMI repository problem)." },
    { 0x80041013, L"a WMI provider couldn't load", L"WBEM_E_PROVIDER_LOAD_FAILURE - a WMI provider failed to load." },
    { 0x80072EE2, L"the server took too long to answer", nullptr },
    { 0x80072EE7, L"the server name couldn't be found in DNS", nullptr },
    { 0x80072EFD, L"couldn't connect to the server", nullptr },
    { 0x80072EFE, L"the connection was cut off", nullptr },
    { 0x80072F8F, L"the server's certificate wasn't accepted, or the clock is wrong", nullptr },
    { 0x80190191, L"the server refused the sign-in (401)", nullptr },
    { 0x80190193, L"the server refused access (403)", nullptr },
    { 0x80190194, L"not found on the server (404)", nullptr },
    { 0x801901F4, L"the server had an internal error (500)", nullptr },
    { 0x801901F7, L"the server is unavailable (503)", nullptr },
    { 0x80070005, L"access denied", nullptr },
    { 0x80070070, L"the disk is full", nullptr },
    { 0x800706BA, L"RPC is unavailable", nullptr },
    { 0x800B0109, L"the certificate's issuer isn't trusted", nullptr },
};

wstring KnownProblem(const wstring& text) {
    const wstring l = Lower(text);
    for (const auto& k : kCodes) {
        wchar_t hex[12];
        swprintf(hex, 12, L"%08lx", static_cast<unsigned long>(k.code));
        if (l.find(hex) != wstring::npos) return k.brief;
    }
    return wstring();
}

static wstring MessageFrom(DWORD flags, HMODULE mod, DWORD code) {
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(flags | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS, mod, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    wstring r;
    if (n && buf) r = buf;
    if (buf) LocalFree(buf);
    for (wchar_t& c : r) if (c == L'\r' || c == L'\n') c = L' ';
    return Trim(r);
}
wstring SystemMessage(DWORD code) { return MessageFrom(FORMAT_MESSAGE_FROM_SYSTEM, nullptr, code); }

wstring LookupCode(DWORD code) {
    const wchar_t* brief = nullptr;
    for (const auto& k : kCodes) if (k.code == code) { if (k.full) return k.full; brief = k.brief; }
    wstring s = SystemMessage(code);
    if (s.empty() && HRESULT_FACILITY(code) == FACILITY_WIN32) s = SystemMessage(HRESULT_CODE(code));
    if (s.empty()) {
        static const wchar_t* const mods[] = { L"wmiutils.dll", L"winhttp.dll", L"wininet.dll", L"msi.dll", L"ntdll.dll", L"wuaueng.dll" };
        static HMODULE hm[ARRAYSIZE(mods)] = {};
        for (size_t i = 0; i < ARRAYSIZE(mods) && s.empty(); ++i) {
            if (!hm[i]) hm[i] = LoadLibraryExW(mods[i], nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (hm[i]) s = MessageFrom(FORMAT_MESSAGE_FROM_HMODULE, hm[i], code);
        }
    }
    if (s.empty() && brief) { s = brief; s[0] = static_cast<wchar_t>(towupper(s[0])); s += L"."; }
    return s.empty() ? wstring(L"(no description available)") : s;
}

// Collects codes in a message: 0xXXXXXXXX, HRESULT=XXXXXXXX, exitcode: N, exit code N
vector<std::pair<wstring, DWORD>> FindCodes(const wstring& m) {
    vector<std::pair<wstring, DWORD>> out; std::set<DWORD> seen;
    auto add = [&](const wstring& label, DWORD c) { if (c && seen.insert(c).second) out.push_back({ label, c }); };
    for (size_t i = 0; i + 2 < m.size(); ++i) {
        if (m[i] == L'0' && (m[i + 1] == L'x' || m[i + 1] == L'X') && (i == 0 || !iswalnum(m[i - 1]))) {
            size_t j = i + 2; while (j < m.size() && iswxdigit(m[j])) ++j;
            if (j - (i + 2) == 8) add(m.substr(i, 10), (DWORD)wcstoul(m.substr(i + 2, 8).c_str(), nullptr, 16));
        }
    }
    wstring lm = Lower(m);
    for (size_t p = 0; (p = lm.find(L"hresult=", p)) != wstring::npos; p += 8) {
        size_t j = p + 8; while (j < m.size() && iswxdigit(m[j])) ++j;
        if (j - (p + 8) == 8) add(L"0x" + m.substr(p + 8, 8), (DWORD)wcstoul(m.substr(p + 8, 8).c_str(), nullptr, 16));
    }
    for (const wchar_t* key : { L"exitcode:", L"exit code", L"exitcode =", L"error code" }) {
        for (size_t p = 0; (p = lm.find(key, p)) != wstring::npos; p += wcslen(key)) {
            const wchar_t* s = m.c_str() + p + wcslen(key);
            while (*s == L' ' || *s == L'=' || *s == L':') ++s;
            if (s[0] == L'0' && (s[1] == L'x' || s[1] == L'X')) continue; // handled above
            wchar_t* end = nullptr;
            long long v = wcstoll(s, &end, 10);
            if (end != s && v != 0) add(std::to_wstring(v), (DWORD)(uint32_t)(int32_t)v);
        }
    }
    return out;
}
