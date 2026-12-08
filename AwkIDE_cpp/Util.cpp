// Util.cpp -- text encoding, file and path helpers for AwkIDE.

#include "AwkIDE.h"

HINSTANCE g_hInst = nullptr;
UINT g_dpi = 96;

int DpiScale(int px) { return MulDiv(px, (int)g_dpi, 96); }

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring DecodeBytes(const std::string& b) {
    const unsigned char* u = reinterpret_cast<const unsigned char*>(b.data());
    if (b.size() >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) return Utf8ToWide(b.substr(3));
    if (b.size() >= 2 && ((u[0] == 0xFF && u[1] == 0xFE) || (u[0] == 0xFE && u[1] == 0xFF))) {
        const bool big = (u[0] == 0xFE);
        std::wstring w((b.size() - 2) / 2, L'\0');
        for (size_t i = 0; i < w.size(); ++i) {
            const unsigned char a = u[2 + 2 * i], c = u[3 + 2 * i];
            w[i] = big ? (wchar_t)((a << 8) | c) : (wchar_t)((c << 8) | a);
        }
        return w;
    }
    if (b.empty()) return std::wstring();
    // Valid UTF-8 (which includes plain ASCII) is taken as UTF-8; anything
    // else is assumed to be in the ANSI code page.
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b.data(), (int)b.size(), nullptr, 0) > 0)
        return Utf8ToWide(b);
    int n = MultiByteToWideChar(CP_ACP, 0, b.data(), (int)b.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    if (n > 0) MultiByteToWideChar(CP_ACP, 0, b.data(), (int)b.size(), &w[0], n);
    return w;
}

std::wstring ToLF(const std::wstring& t, bool* hadCrlf) {
    std::wstring out;
    out.reserve(t.size());
    bool crlf = false;
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i] == L'\r') {
            if (i + 1 < t.size() && t[i + 1] == L'\n') {
                crlf = true;
                ++i;
            }
            out.push_back(L'\n');
        } else {
            out.push_back(t[i]);
        }
    }
    if (hadCrlf) *hadCrlf = crlf;
    return out;
}

std::wstring LastErrorText(DWORD code) {
    wchar_t* buf = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                 FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, code, 0, (LPWSTR)&buf, 0, nullptr);
    std::wstring s = (n && buf) ? std::wstring(buf, n) : L"error " + std::to_wstring(code);
    if (buf) LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.'))
        s.pop_back();
    return s;
}

bool ReadTextFile(const std::wstring& path, std::wstring& textLF, bool* hadCrlf, std::wstring& err) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = LastErrorText(GetLastError());
        return false;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size)) {
        err = LastErrorText(GetLastError());
        CloseHandle(h);
        return false;
    }
    if (size.QuadPart > (LONGLONG)256 * 1024 * 1024) {
        err = L"The file is larger than 256 MB.";
        CloseHandle(h);
        return false;
    }
    std::string bytes((size_t)size.QuadPart, '\0');
    size_t got = 0;
    while (got < bytes.size()) {
        DWORD n = 0;
        if (!ReadFile(h, &bytes[got], (DWORD)std::min<size_t>(bytes.size() - got, 1u << 24), &n, nullptr) || n == 0)
            break;
        got += n;
    }
    CloseHandle(h);
    bytes.resize(got);
    textLF = ToLF(DecodeBytes(bytes), hadCrlf);
    return true;
}

bool WriteTextFile(const std::wstring& path, const std::wstring& textLF, bool crlf, std::wstring& err) {
    std::wstring t;
    if (crlf) {
        t.reserve(textLF.size() + textLF.size() / 16);
        for (wchar_t c : textLF) {
            if (c == L'\n') t.push_back(L'\r');
            t.push_back(c);
        }
    }
    const std::string bytes = WideToUtf8(crlf ? t : textLF);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = LastErrorText(GetLastError());
        return false;
    }
    size_t done = 0;
    bool ok = true;
    while (done < bytes.size()) {
        DWORD n = 0;
        if (!WriteFile(h, bytes.data() + done, (DWORD)std::min<size_t>(bytes.size() - done, 1u << 24), &n, nullptr) ||
            n == 0) {
            err = LastErrorText(GetLastError());
            ok = false;
            break;
        }
        done += n;
    }
    CloseHandle(h);
    return ok;
}

std::wstring FileNamePart(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return p == std::wstring::npos ? path : path.substr(p + 1);
}

std::wstring DirPart(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return p == std::wstring::npos ? std::wstring() : path.substr(0, p);
}

std::wstring ExeDir() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, &buf[0], (DWORD)buf.size());
        if (n < buf.size()) {
            buf.resize(n);
            break;
        }
        buf.resize(buf.size() * 2);
    }
    return DirPart(buf);
}

bool FileExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool DirExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring Trim(const std::wstring& s) {
    size_t b = 0, e = s.size();
    while (b < e && iswspace(s[b])) ++b;
    while (e > b && iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

std::vector<std::wstring> SplitLines(const std::wstring& s) {
    std::vector<std::wstring> out;
    const std::wstring t = ToLF(s);
    size_t start = 0;
    for (;;) {
        size_t p = t.find(L'\n', start);
        if (p == std::wstring::npos) {
            if (start < t.size()) out.push_back(t.substr(start));
            break;
        }
        out.push_back(t.substr(start, p - start));
        start = p + 1;
    }
    return out;
}

bool StartsWithNoCase(const std::wstring& s, const std::wstring& prefix) {
    return s.size() >= prefix.size() &&
           CompareStringOrdinal(s.c_str(), (int)prefix.size(), prefix.c_str(), (int)prefix.size(), TRUE) == CSTR_EQUAL;
}

bool EqualsNoCase(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}
