// Settings.cpp -- AwkIDE settings, kept in %USERPROFILE%\AwkIDE_Storage\AwkIDE.ini.

#include "AwkIDE.h"

Settings g_set;

std::wstring StorageDir() {
    static std::wstring dir;
    if (!dir.empty()) return dir;
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, (DWORD)(sizeof buf / sizeof buf[0]));
    std::wstring base = (n > 0 && n < sizeof buf / sizeof buf[0]) ? std::wstring(buf, n) : ExeDir();
    dir = base + L"\\AwkIDE_Storage";
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW((dir + L"\\run").c_str(), nullptr);
    return dir;
}

namespace {

std::wstring IniPath() { return StorageDir() + L"\\AwkIDE.ini"; }

// Multi-line values are stored on one line: backslash and newline escaped.
std::wstring Escape(const std::wstring& s) {
    std::wstring r;
    for (wchar_t c : s) {
        if (c == L'\\')
            r += L"\\\\";
        else if (c == L'\n')
            r += L"\\n";
        else if (c != L'\r')
            r.push_back(c);
    }
    return r;
}

std::wstring Unescape(const std::wstring& s) {
    std::wstring r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\\' && i + 1 < s.size()) {
            ++i;
            r.push_back(s[i] == L'n' ? L'\n' : s[i]);
        } else {
            r.push_back(s[i]);
        }
    }
    return r;
}

std::wstring GetStr(const wchar_t* sec, const wchar_t* key, const std::wstring& def) {
    std::wstring buf(32768, L'\0');
    DWORD n = GetPrivateProfileStringW(sec, key, L"\x01", &buf[0], (DWORD)buf.size(), IniPath().c_str());
    buf.resize(n);
    if (buf == L"\x01") return def;
    return Unescape(buf);
}

int GetInt(const wchar_t* sec, const wchar_t* key, int def) {
    return (int)GetPrivateProfileIntW(sec, key, def, IniPath().c_str());
}

// Values are written in double quotes: GetPrivateProfileString removes the
// quotes but keeps what is inside, so leading and trailing spaces survive
// (a field separator of " " stays a space).
void PutStr(const wchar_t* sec, const wchar_t* key, const std::wstring& v) {
    const std::wstring quoted = L"\"" + Escape(v) + L"\"";
    WritePrivateProfileStringW(sec, key, quoted.c_str(), IniPath().c_str());
}

void PutInt(const wchar_t* sec, const wchar_t* key, int v) { PutStr(sec, key, std::to_wstring(v)); }

int Clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

}  // namespace

void LoadSettings() {
    Settings& s = g_set;
    s.winX = GetInt(L"Window", L"X", CW_USEDEFAULT);
    s.winY = GetInt(L"Window", L"Y", CW_USEDEFAULT);
    s.winW = GetInt(L"Window", L"Width", 0);
    s.winH = GetInt(L"Window", L"Height", 0);
    s.maximized = GetInt(L"Window", L"Maximized", 0) != 0;
    s.splitV = Clamp(GetInt(L"Window", L"SplitV", s.splitV), 100, 900);
    s.splitH = Clamp(GetInt(L"Window", L"SplitH", s.splitH), 100, 900);
    s.splitMsg = Clamp(GetInt(L"Window", L"SplitMsg", s.splitMsg), 50, 700);

    s.fontFace = GetStr(L"Editor", L"FontFace", s.fontFace);
    s.fontSize = Clamp(GetInt(L"Editor", L"FontSize", s.fontSize), 6, 48);
    s.tabWidth = Clamp(GetInt(L"Editor", L"TabWidth", s.tabWidth), 1, 16);
    s.useSpaces = GetInt(L"Editor", L"UseSpaces", s.useSpaces ? 1 : 0) != 0;

    s.interpreter = GetStr(L"Run", L"Interpreter", s.interpreter);
    s.clearOutput = GetInt(L"Run", L"ClearOutput", s.clearOutput ? 1 : 0) != 0;
    s.saveBeforeRun = GetInt(L"Run", L"SaveBeforeRun", s.saveBeforeRun ? 1 : 0) != 0;
    s.autoJump = GetInt(L"Run", L"AutoJump", s.autoJump ? 1 : 0) != 0;
    s.fs = GetStr(L"Run", L"FS", s.fs);
    s.vars = GetStr(L"Run", L"Vars", s.vars);
    s.options = GetStr(L"Run", L"Options", s.options);
    s.operands = GetStr(L"Run", L"Operands", s.operands);
    s.inputMode = Clamp(GetInt(L"Run", L"InputMode", s.inputMode), 0, 2);
    s.files = GetStr(L"Run", L"Files", s.files);
    s.workDir = GetStr(L"Run", L"WorkDir", s.workDir);

    s.lastFile = GetStr(L"Files", L"Last", L"");
    s.mru.clear();
    for (int i = 0; i <= IDM_MRU_LAST - IDM_MRU_FIRST; ++i) {
        std::wstring f = GetStr(L"Files", (L"Recent" + std::to_wstring(i + 1)).c_str(), L"");
        if (!f.empty()) s.mru.push_back(f);
    }
    if (s.fontFace.empty()) s.fontFace = L"Consolas";
}

void SaveSettings() {
    // WritePrivateProfileString keeps a file in UTF-16 only when it already
    // starts with a UTF-16 byte-order mark; create it that way so non-ASCII
    // paths survive.
    const std::wstring ini = IniPath();
    if (!FileExists(ini)) {
        HANDLE h = CreateFileW(ini.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            const unsigned char bom[2] = {0xFF, 0xFE};
            DWORD n = 0;
            WriteFile(h, bom, 2, &n, nullptr);
            CloseHandle(h);
        }
    }
    const Settings& s = g_set;
    PutInt(L"Window", L"X", s.winX);
    PutInt(L"Window", L"Y", s.winY);
    PutInt(L"Window", L"Width", s.winW);
    PutInt(L"Window", L"Height", s.winH);
    PutInt(L"Window", L"Maximized", s.maximized ? 1 : 0);
    PutInt(L"Window", L"SplitV", s.splitV);
    PutInt(L"Window", L"SplitH", s.splitH);
    PutInt(L"Window", L"SplitMsg", s.splitMsg);

    PutStr(L"Editor", L"FontFace", s.fontFace);
    PutInt(L"Editor", L"FontSize", s.fontSize);
    PutInt(L"Editor", L"TabWidth", s.tabWidth);
    PutInt(L"Editor", L"UseSpaces", s.useSpaces ? 1 : 0);

    PutStr(L"Run", L"Interpreter", s.interpreter);
    PutInt(L"Run", L"ClearOutput", s.clearOutput ? 1 : 0);
    PutInt(L"Run", L"SaveBeforeRun", s.saveBeforeRun ? 1 : 0);
    PutInt(L"Run", L"AutoJump", s.autoJump ? 1 : 0);
    PutStr(L"Run", L"FS", s.fs);
    PutStr(L"Run", L"Vars", s.vars);
    PutStr(L"Run", L"Options", s.options);
    PutStr(L"Run", L"Operands", s.operands);
    PutInt(L"Run", L"InputMode", s.inputMode);
    PutStr(L"Run", L"Files", s.files);
    PutStr(L"Run", L"WorkDir", s.workDir);

    PutStr(L"Files", L"Last", s.lastFile);
    for (int i = 0; i <= IDM_MRU_LAST - IDM_MRU_FIRST; ++i) {
        const std::wstring key = L"Recent" + std::to_wstring(i + 1);
        PutStr(L"Files", key.c_str(), i < (int)s.mru.size() ? s.mru[(size_t)i] : std::wstring());
    }
}
