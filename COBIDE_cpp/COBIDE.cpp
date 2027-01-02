// ============================================================================
//  COBIDE - a Turbo Pascal style IDE for the COB64 COBOL compiler
//
//  Build (x64 Native Tools Command Prompt for VS):
//      cl /nologo /EHsc /std:c++17 /O2 COBIDE.cpp
//
//  Keep COBIDE.exe and COB64.exe in the same folder. The IDE runs COB64 behind
//  the scenes; if ml64 and link are not on the PATH it finds Visual Studio and
//  loads the x64 tools environment by itself, so it can be started from
//  Explorer.
//
//  Layout of this file: screen, events, language, document, windows, dialogs,
//  menus, compiling and running, help, outline and templates, commands, main.
// ============================================================================
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#endif

using std::string;
using std::vector;
using std::wstring;
typedef unsigned char Attr;

static const wchar_t* const kTitle = L"COB64 IDE";
static const wchar_t* const kVersion = L"1.1"; // shown in Help | About
static const wchar_t* const kCreated = L"January 2, 2027";
static const wchar_t* const kAuthor = L"Glenn Madine";

// ------------------------------------------------------------------ strings --
static const wchar_t kCpLow[33] =
    L" \x263A\x263B\x2665\x2666\x2663\x2660\x2022\x25D8\x25CB\x25D9\x2642\x2640\x266A\x266B\x263C"
    L"\x25BA\x25C4\x2195\x203C\x00B6\x00A7\x25AC\x21A8\x2191\x2193\x2192\x2190\x221F\x2194\x25B2\x25BC";
static wchar_t cp437(unsigned char c) { // the DOS character set, as on a real text screen
    static wchar_t hi[128];
    static bool init = false;
    if (!init) {
        init = true;
        for (int i = 0; i < 128; i++) {
            char b = (char)(128 + i);
            MultiByteToWideChar(437, 0, &b, 1, &hi[i], 1);
        }
    }
    return c < 32 ? kCpLow[c] : c == 127 ? L'\x2302' : c < 127 ? (wchar_t)c : hi[c - 128];
}
static string toCp(const wstring& w) {
    string r;
    for (wchar_t c : w) {
        if (c == L'\n' || c == L'\t') {
            r += (char)c;
            continue;
        }
        if (c == L'\r') continue;
        if (c >= 32 && c < 127) {
            r += (char)c;
            continue;
        }
        for (int i = 1; i < 32; i++)
            if (kCpLow[i] == c) {
                r += (char)i;
                c = 0;
                break;
            }
        if (!c) continue;
        char b[4];
        BOOL bad = FALSE;
        int n = WideCharToMultiByte(437, 0, &c, 1, b, 4, "?", &bad);
        if (n == 1) r += b[0];
    }
    return r;
}
static wstring fromCp(const string& s) {
    wstring r;
    for (char c : s) r += c == '\n' ? wstring(L"\r\n") : c == '\t' ? wstring(L"\t") : wstring(1, cp437((unsigned char)c));
    return r;
}
static wstring widen(const string& s, UINT cp = CP_ACP) {
    int n = MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), nullptr, 0);
    wstring w((size_t)n, 0);
    if (n) MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
static string narrow(const wstring& w, UINT cp = CP_ACP) {
    int n = WideCharToMultiByte(cp, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    string s((size_t)n, 0);
    if (n) WideCharToMultiByte(cp, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static wstring num(long long v) { return std::to_wstring(v); }
static wstring upper(wstring s) {
    for (wchar_t& c : s) c = (wchar_t)towupper(c);
    return s;
}
static string lowerA(string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
static wstring trim(const wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == wstring::npos ? L"" : s.substr(a, b - a + 1);
}
static wstring dirOf(const wstring& p) {
    size_t i = p.find_last_of(L"/\\");
    return i == wstring::npos ? L"" : p.substr(0, i + 1);
}
static wstring nameOf(const wstring& p) {
    size_t i = p.find_last_of(L"/\\");
    return i == wstring::npos ? p : p.substr(i + 1);
}
static wstring extOf(const wstring& p) {
    wstring n = nameOf(p);
    size_t i = n.find_last_of(L'.');
    return i == wstring::npos ? L"" : upper(n.substr(i));
}
static wstring noExt(const wstring& p) { return p.substr(0, p.size() - extOf(p).size()); }
static wstring fullPath(const wstring& p) {
    wchar_t b[2048];
    DWORD n = GetFullPathNameW(p.c_str(), 2048, b, nullptr);
    return n && n < 2048 ? wstring(b, n) : p;
}
static bool samePath(const wstring& a, const wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }
static bool fileExists(const wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool dirExists(const wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static unsigned long long fileTime(const wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return 0;
    return ((unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
}
static bool readFile(const wstring& p, string& s) {
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return false;
    char b[65536];
    size_t n;
    s.clear();
    while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}
static bool writeRaw(const wstring& p, const string& s) {
    FILE* f = _wfopen(p.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
    if (fclose(f)) ok = false;
    return ok;
}

// Write a new file and swap it in, so a failed save never damages the old one.
static bool writeFile(const wstring& p, const string& s) {
    if (fileExists(p) && !(GetFileAttributesW(p.c_str()) & FILE_ATTRIBUTE_READONLY)) {
        wstring t = p + L".tp$";
        if (writeRaw(t, s) && ReplaceFileW(p.c_str(), t.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr))
            return true;
        DeleteFileW(t.c_str());
        if (!fileExists(p)) return writeRaw(p, s);
    }
    return writeRaw(p, s);
}

// ----------------------------------------------------------------- settings --
struct Settings {
    bool checks = true;
    int format = 0; // format: 0 look at the source, 1 fixed, 2 free
    bool autoIndent = true, pauseRun = true, classicKeys = false, keepAsm = false, restoreFiles = true;
    int tabSize = 4, fontPt = 12;
    wstring unitDirs, compiler, vcvars, params, primary;
    vector<wstring> recent;
} cfg;

// ------------------------------------------------------------------- screen --
struct Cell {
    wchar_t ch;
    Attr at;
    bool operator==(const Cell& o) const { return ch == o.ch && at == o.at; }
};
static const COLORREF kPal[16] = {RGB(0, 0, 0),     RGB(0, 0, 170),    RGB(0, 170, 0),    RGB(0, 170, 170),
                                  RGB(170, 0, 0),   RGB(170, 0, 170),  RGB(170, 85, 0),   RGB(170, 170, 170),
                                  RGB(85, 85, 85),  RGB(85, 85, 255),  RGB(85, 255, 85),  RGB(85, 255, 255),
                                  RGB(255, 85, 85), RGB(255, 85, 255), RGB(255, 255, 85), RGB(255, 255, 255)};
static HWND gWnd;
static HFONT gFont;
static int gCw = 8, gCh = 16, W = 100, H = 34, gDpi = 96;
static vector<Cell> gBuf;
static int gCurX = -1, gCurY = -1;
static bool gCurBlock = false, gBlink = true;
static bool gDirty = true;

static void put(int x, int y, wchar_t c, Attr a) {
    if (x >= 0 && y >= 0 && x < W && y < H) gBuf[(size_t)(y * W + x)] = {c, a};
}
static void text(int x, int y, const wstring& s, Attr a) {
    for (wchar_t c : s) put(x++, y, c, a);
}
static void fill(int x, int y, int w, int h, wchar_t c, Attr a) {
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) put(x + i, y + j, c, a);
}
static void shadow(int x, int y, int w, int h) {
    auto dim = [](int a, int b) {
        if (a >= 0 && b >= 0 && a < W && b < H) gBuf[(size_t)(b * W + a)].at = 0x08;
    };
    for (int j = 1; j <= h; j++) {
        dim(x + w, y + j);
        dim(x + w + 1, y + j);
    }
    for (int i = 2; i < w; i++) dim(x + i, y + h);
}
static void frame(int x, int y, int w, int h, Attr a, bool dbl) {
    const wchar_t* b = dbl ? L"\x2554\x2550\x2557\x2551\x255A\x255D" : L"\x250C\x2500\x2510\x2502\x2514\x2518";
    for (int i = 1; i < w - 1; i++) {
        put(x + i, y, b[1], a);
        put(x + i, y + h - 1, b[1], a);
    }
    for (int j = 1; j < h - 1; j++) {
        put(x, y + j, b[3], a);
        put(x + w - 1, y + j, b[3], a);
    }
    put(x, y, b[0], a);
    put(x + w - 1, y, b[2], a);
    put(x, y + h - 1, b[4], a);
    put(x + w - 1, y + h - 1, b[5], a);
}
// "~F~ile" draws F as the hot key. plain() protects a ~ that is part of a file name.
static const wchar_t kTilde = 0xE07E;
static wstring plain(wstring s) {
    for (wchar_t& c : s)
        if (c == L'~') c = kTilde;
    return s;
}
static int hotLen(const wstring& s) {
    int n = 0;
    for (wchar_t c : s)
        if (c != L'~') n++;
    return n;
}
static wchar_t hotKey(const wstring& s) {
    size_t i = s.find(L'~');
    return i == wstring::npos || i + 1 >= s.size() ? 0 : (wchar_t)towupper(s[i + 1]);
}
static void hotText(int x, int y, const wstring& s, Attr a, Attr hot) {
    bool h = false;
    for (wchar_t c : s) {
        if (c == L'~') {
            h = !h;
            continue;
        }
        put(x++, y, c == kTilde ? L'~' : c, h ? hot : a);
    }
}

static HBRUSH gShade[3]; // the three dotted shades
static void makeShades() {
    int s = std::max(1, gCh / 16), n = 4 * s, stride = (n + 15) / 16 * 2;
    for (int k = 0; k < 3; k++) {
        vector<unsigned char> bits((size_t)(stride * n), 0); // a 0 bit takes the text colour
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++) {
                int i = x / s, j = y / s;
                bool few = j % 2 == 0 && (i + j) % 4 == 0, on = k == 0 ? few : k == 1 ? (i + j) % 2 == 0 : !few;
                if (!on) bits[(size_t)(y * stride + x / 8)] |= (unsigned char)(0x80 >> (x % 8));
            }
        HBITMAP b = CreateBitmap(n, n, 1, 1, bits.data());
        if (gShade[k]) DeleteObject(gShade[k]);
        gShade[k] = CreatePatternBrush(b);
        DeleteObject(b);
    }
}
// Line and block characters are drawn by hand, so they always join up.
static bool drawLineChar(HDC dc, wchar_t c, RECT r, COLORREF fg) {
    int w = r.right - r.left, h = r.bottom - r.top, cx = r.left + w / 2, cy = r.top + h / 2, t = std::max(1, w / 8),
        g = std::max(1, w / 5);
    HBRUSH b = nullptr;
    auto bar = [&](int x0, int y0, int x1, int y1) {
        if (!b) b = CreateSolidBrush(fg);
        RECT q{x0, y0, x1, y1};
        FillRect(dc, &q, b);
    };
    auto done = [&] {
        if (b) DeleteObject(b);
        return true;
    };
    if (c == 0x2588) {
        bar(r.left, r.top, r.right, r.bottom);
        return done();
    }
    if (c == 0x2584) {
        bar(r.left, cy, r.right, r.bottom);
        return done();
    }
    if (c == 0x2580) {
        bar(r.left, r.top, r.right, cy);
        return done();
    }
    if (c == 0x25A0) {
        int q = w * 3 / 10;
        bar(cx - q, cy - q, cx + q, cy + q);
        return done();
    }
    if (c < 0x2500 || c > 0x256C) return false;
    // arms: left, up, right, down; 1 = single, 2 = double
    int a[4];
    switch (c) {
#define A4(l, u, R, d)                                                                                                           \
    a[0] = l;                                                                                                                    \
    a[1] = u;                                                                                                                    \
    a[2] = R;                                                                                                                    \
    a[3] = d;                                                                                                                    \
    break
    case 0x2500: A4(1, 0, 1, 0);
    case 0x2502: A4(0, 1, 0, 1);
    case 0x250C: A4(0, 0, 1, 1);
    case 0x2510: A4(1, 0, 0, 1);
    case 0x2514: A4(0, 1, 1, 0);
    case 0x2518: A4(1, 1, 0, 0);
    case 0x251C: A4(0, 1, 1, 1);
    case 0x2524: A4(1, 1, 0, 1);
    case 0x252C: A4(1, 0, 1, 1);
    case 0x2534: A4(1, 1, 1, 0);
    case 0x253C: A4(1, 1, 1, 1);
    case 0x2550: A4(2, 0, 2, 0);
    case 0x2551: A4(0, 2, 0, 2);
    case 0x2554: A4(0, 0, 2, 2);
    case 0x2557: A4(2, 0, 0, 2);
    case 0x255A: A4(0, 2, 2, 0);
    case 0x255D: A4(2, 2, 0, 0);
    case 0x2560: A4(0, 2, 2, 2);
    case 0x2563: A4(2, 2, 0, 2);
    case 0x2566: A4(2, 0, 2, 2);
    case 0x2569: A4(2, 2, 2, 0);
    case 0x256C: A4(2, 2, 2, 2);
#undef A4
    default: return false;
    }
    bool dbl = a[0] == 2 || a[1] == 2 || a[2] == 2 || a[3] == 2;
    if (!dbl) {
        int x0 = cx - t / 2, y0 = cy - t / 2;
        if (a[0]) bar(r.left, y0, x0 + t, y0 + t);
        if (a[2]) bar(x0, y0, r.right, y0 + t);
        if (a[1]) bar(x0, r.top, x0 + t, y0 + t);
        if (a[3]) bar(x0, y0, x0 + t, r.bottom);
        return done();
    }
    int x1 = cx - g, x2 = cx + g - t + 1, y1 = cy - g, y2 = cy + g - t + 1; // the two parallel lines
    bool L = a[0] != 0, U = a[1] != 0, RR = a[2] != 0, D = a[3] != 0;
    // upper horizontal / lower horizontal / left vertical / right vertical
    if (L) {
        bar(r.left, y1, (U ? x1 : x2) + t, y1 + t);
        bar(r.left, y2, (D ? x1 : x2) + t, y2 + t);
    }
    if (RR) {
        bar(U ? x2 : x1, y1, r.right, y1 + t);
        bar(D ? x2 : x1, y2, r.right, y2 + t);
    }
    if (U) {
        bar(x1, r.top, x1 + t, (L ? y1 : y2) + t);
        bar(x2, r.top, x2 + t, (RR ? y1 : y2) + t);
    }
    if (D) {
        bar(x1, L ? y2 : y1, x1 + t, r.bottom);
        bar(x2, RR ? y2 : y1, x2 + t, r.bottom);
    }
    if (L && RR && !U) bar(r.left, y1, r.right, y1 + t);
    if (L && RR && !D) bar(r.left, y2, r.right, y2 + t);
    if (U && D && !L) bar(x1, r.top, x1 + t, r.bottom);
    if (U && D && !RR) bar(x2, r.top, x2 + t, r.bottom);
    return done();
}
static void paint(HDC out, const RECT& clip) { // only the part that changed
    RECT cr;
    GetClientRect(gWnd, &cr);
    HDC dc = CreateCompatibleDC(out);
    HBITMAP bm = CreateCompatibleBitmap(out, std::max(1L, cr.right), std::max(1L, cr.bottom));
    HGDIOBJ ob = SelectObject(dc, bm), of = SelectObject(dc, gFont);
    FillRect(dc, &clip, (HBRUSH)GetStockObject(BLACK_BRUSH));
    int y0 = std::max(0, (int)clip.top / gCh), y1 = std::min(H, ((int)clip.bottom + gCh - 1) / gCh);
    SetBkMode(dc, TRANSPARENT);
    HBRUSH br[16];
    for (int i = 0; i < 16; i++) br[i] = CreateSolidBrush(kPal[i]);
    vector<int> dx((size_t)W + 1, gCw);
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < W;) {
            Attr a = gBuf[(size_t)(y * W + x)].at;
            int e = x;
            wstring s;
            bool any = false;
            RECT r{x * gCw, y * gCh, 0, (y + 1) * gCh};
            while (e < W && gBuf[(size_t)(y * W + e)].at == a) e++;
            r.right = e * gCw;
            FillRect(dc, &r, br[(a >> 4) & 15]);
            for (int i = x; i < e; i++) {
                wchar_t c = gBuf[(size_t)(y * W + i)].ch;
                RECT q{i * gCw, y * gCh, (i + 1) * gCw, (y + 1) * gCh};
                if (c >= 0x2591 && c <= 0x2593) {
                    SetTextColor(dc, kPal[a & 15]);
                    SetBkColor(dc, kPal[(a >> 4) & 15]);
                    FillRect(dc, &q, gShade[c - 0x2591]);
                    c = L' ';
                }
                if (c >= 0x2500 && c <= 0x25A0 && drawLineChar(dc, c, q, kPal[a & 15])) c = L' ';
                if (c < 32) c = L' ';
                if (c != L' ') any = true;
                s += c;
            }
            if (any) {
                SetTextColor(dc, kPal[a & 15]);
                ExtTextOutW(dc, x * gCw, y * gCh, 0, nullptr, s.data(), (UINT)s.size(), dx.data());
            }
            x = e;
        }
    if (gCurX >= 0 && gBlink && GetFocus() == gWnd) {
        int h = gCurBlock ? gCh : std::max(2, gCh / 7);
        RECT q{gCurX * gCw, (gCurY + 1) * gCh - h, (gCurX + 1) * gCw, (gCurY + 1) * gCh};
        InvertRect(dc, &q);
    }
    for (HBRUSH b : br) DeleteObject(b);
    BitBlt(out, clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top, dc, clip.left, clip.top, SRCCOPY);
    SelectObject(dc, of);
    SelectObject(dc, ob);
    DeleteObject(bm);
    DeleteDC(dc);
}
static void makeFont() {
    if (gFont) DeleteObject(gFont);
    HDC dc = GetDC(gWnd);
    gFont = nullptr;
    for (const wchar_t* n : {L"Consolas", L"Lucida Console", L"DejaVu Sans Mono", L"Courier New"}) {
        gFont = CreateFontW(-MulDiv(cfg.fontPt, gDpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                            FIXED_PITCH | FF_MODERN, n);
        HGDIOBJ o = SelectObject(dc, gFont);
        wchar_t f[64] = L"";
        GetTextFaceW(dc, 64, f);
        TEXTMETRICW tm;
        GetTextMetricsW(dc, &tm);
        SIZE z;
        GetTextExtentPoint32W(dc, L"M", 1, &z);
        SelectObject(dc, o);
        gCw = z.cx;
        gCh = tm.tmHeight;
        if (_wcsicmp(f, n) == 0) break;
        if (wcscmp(n, L"Courier New") != 0) {
            DeleteObject(gFont);
            gFont = nullptr;
        }
    }
    ReleaseDC(gWnd, dc);
    makeShades();
}
static vector<Cell> gShown;
static int gShownX = -1, gShownY = -1;
static void cursorRect(int x, int y) {
    if (x >= 0) {
        RECT r{x * gCw, y * gCh, (x + 1) * gCw, (y + 1) * gCh};
        InvalidateRect(gWnd, &r, FALSE);
    }
}
static void refresh() { // repaint the rows that differ from what is on screen
    if (gShown.size() != gBuf.size())
        InvalidateRect(gWnd, nullptr, FALSE);
    else
        for (int y = 0; y < H; y++)
            if (!std::equal(gBuf.begin() + y * W, gBuf.begin() + (y + 1) * W, gShown.begin() + y * W)) {
                RECT r{0, y * gCh, W * gCw, (y + 1) * gCh};
                InvalidateRect(gWnd, &r, FALSE);
            }
    cursorRect(gShownX, gShownY);
    cursorRect(gCurX, gCurY);
    gShownX = gCurX;
    gShownY = gCurY;
    gShown = gBuf;
    UpdateWindow(gWnd);
}

// ------------------------------------------------------------------- events --
enum class E { None, Key, Char, Down, Up, Move, Dbl, Wheel, Close, Build, RunMsg, Drop, Active, Resize, Tick };
struct Ev {
    E t = E::None;
    int vk = 0;
    bool ctrl = false, alt = false, shift = false;
    wchar_t ch = 0;
    int x = 0, y = 0, d = 0;
    wstring s;
};
static std::deque<Ev> gQ;
static vector<std::function<void()>> gLayers; // what to draw, back to front
static void drawAll() {
    gCurX = -1;
    for (size_t i = 0; i < gLayers.size(); i++) gLayers[i]();
}
struct Layer {
    explicit Layer(std::function<void()> f) {
        gLayers.push_back(std::move(f));
        gDirty = true;
    }
    ~Layer() {
        gLayers.pop_back();
        gDirty = true;
    }
    Layer(const Layer&) = delete;
    Layer& operator=(const Layer&) = delete;
};
static bool gSwallow = false;          // the last key was a command: drop the character it also typed
static vector<Ev> gPending;            // things to deal with once no menu or dialog is open
static Ev getEvent(bool top = false) { // top: called from the main loop
    for (;;) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) {
                PostQuitMessage((int)m.wParam);
                Ev e;
                e.t = E::Close;
                return e;
            }
            TranslateMessage(&m);
            DispatchMessageW(&m);
            if (!gQ.empty()) break;
        }
        if (!gQ.empty()) {
            Ev e = gQ.front();
            gQ.pop_front();
            gDirty = true;
            if (!top && (e.t == E::RunMsg || e.t == E::Drop || e.t == E::Active)) {
                gPending.push_back(e);
                continue;
            }
            if (e.t == E::Key) gSwallow = false;
            if (e.t == E::Char && gSwallow) {
                gSwallow = false;
                continue;
            }
            return e;
        }
        if (gDirty) {
            gDirty = false;
            drawAll();
            refresh();
            continue;
        }
        WaitMessage();
    }
}
static Ev mkEv(E t) {
    Ev e;
    e.t = t;
    e.ctrl = GetKeyState(VK_CONTROL) < 0;
    e.alt = GetKeyState(VK_MENU) < 0;
    e.shift = GetKeyState(VK_SHIFT) < 0;
    return e;
}

// ---------------------------------------------------------------- clipboard --
static void setClip(const string& s) {
    wstring w = fromCp(s);
    if (!OpenClipboard(gWnd)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t))) {
        if (void* p = GlobalLock(h)) {
            memcpy(p, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            SetClipboardData(CF_UNICODETEXT, h);
        }
    }
    CloseClipboard();
}
static string getClip() {
    string r;
    if (!OpenClipboard(gWnd)) return r;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT))
        if (const wchar_t* p = (const wchar_t*)GlobalLock(h)) {
            r = toCp(p);
            GlobalUnlock(h);
        }
    CloseClipboard();
    return r;
}

// ----------------------------------------------------------------- document --
struct Pos {
    int l = 0, c = 0;
    bool operator==(const Pos& o) const { return l == o.l && c == o.c; }
    bool operator!=(const Pos& o) const { return !(*this == o); }
    bool operator<(const Pos& o) const { return l != o.l ? l < o.l : c < o.c; }
};
enum class Lang { Plain, Cob, Free, Asm }; // Cob: fixed format, columns 8 to 72
struct Edit {
    Pos at, curB;
    string del, ins;
    int grp;
};
static bool isCob(Lang g) { return g == Lang::Cob || g == Lang::Free; }

static const std::set<string>& keywords() {
    static const std::set<string> k = {"accept",
                                       "access",
                                       "add",
                                       "address",
                                       "advancing",
                                       "after",
                                       "all",
                                       "allocate",
                                       "alphabetic",
                                       "alphabetic-lower",
                                       "alphabetic-upper",
                                       "alphanumeric",
                                       "also",
                                       "alter",
                                       "alternate",
                                       "and",
                                       "any",
                                       "are",
                                       "area",
                                       "ascending",
                                       "assign",
                                       "at",
                                       "author",
                                       "auto",
                                       "background-color",
                                       "based",
                                       "before",
                                       "bell",
                                       "binary",
                                       "binary-long",
                                       "blank",
                                       "blink",
                                       "block",
                                       "by",
                                       "call",
                                       "cancel",
                                       "cf",
                                       "ch",
                                       "characters",
                                       "class",
                                       "close",
                                       "col",
                                       "column",
                                       "comma",
                                       "comp",
                                       "comp-1",
                                       "comp-2",
                                       "comp-3",
                                       "comp-4",
                                       "comp-5",
                                       "computational",
                                       "computational-3",
                                       "compute",
                                       "configuration",
                                       "constant",
                                       "contains",
                                       "content",
                                       "continue",
                                       "control",
                                       "controls",
                                       "converting",
                                       "copy",
                                       "corr",
                                       "corresponding",
                                       "count",
                                       "crt",
                                       "currency",
                                       "cycle",
                                       "data",
                                       "date",
                                       "date-compiled",
                                       "date-written",
                                       "day",
                                       "day-of-week",
                                       "de",
                                       "decimal-point",
                                       "declaratives",
                                       "delete",
                                       "delimited",
                                       "delimiter",
                                       "depending",
                                       "descending",
                                       "detail",
                                       "display",
                                       "divide",
                                       "division",
                                       "down",
                                       "duplicates",
                                       "dynamic",
                                       "else",
                                       "end",
                                       "end-accept",
                                       "end-add",
                                       "end-call",
                                       "end-compute",
                                       "end-delete",
                                       "end-display",
                                       "end-divide",
                                       "end-evaluate",
                                       "end-if",
                                       "end-multiply",
                                       "end-perform",
                                       "end-read",
                                       "end-return",
                                       "end-rewrite",
                                       "end-search",
                                       "end-start",
                                       "end-string",
                                       "end-subtract",
                                       "end-unstring",
                                       "end-write",
                                       "entry",
                                       "environment",
                                       "eol",
                                       "eos",
                                       "equal",
                                       "erase",
                                       "error",
                                       "evaluate",
                                       "exception",
                                       "exit",
                                       "extend",
                                       "external",
                                       "false",
                                       "fd",
                                       "file",
                                       "file-control",
                                       "filler",
                                       "final",
                                       "first",
                                       "footing",
                                       "for",
                                       "foreground-color",
                                       "free",
                                       "from",
                                       "full",
                                       "function",
                                       "generate",
                                       "giving",
                                       "global",
                                       "go",
                                       "goback",
                                       "greater",
                                       "group",
                                       "heading",
                                       "high-value",
                                       "high-values",
                                       "highlight",
                                       "i-o",
                                       "i-o-control",
                                       "id",
                                       "identification",
                                       "if",
                                       "in",
                                       "index",
                                       "indexed",
                                       "indicate",
                                       "initial",
                                       "initialize",
                                       "initialized",
                                       "initiate",
                                       "input",
                                       "input-output",
                                       "inspect",
                                       "installation",
                                       "into",
                                       "invalid",
                                       "is",
                                       "just",
                                       "justified",
                                       "key",
                                       "last",
                                       "leading",
                                       "length",
                                       "less",
                                       "limit",
                                       "line",
                                       "line-counter",
                                       "lines",
                                       "linkage",
                                       "local-storage",
                                       "low-value",
                                       "low-values",
                                       "lowlight",
                                       "merge",
                                       "mode",
                                       "move",
                                       "multiply",
                                       "native",
                                       "negative",
                                       "next",
                                       "no",
                                       "not",
                                       "null",
                                       "nulls",
                                       "number",
                                       "numeric",
                                       "object-computer",
                                       "occurs",
                                       "of",
                                       "off",
                                       "omitted",
                                       "on",
                                       "open",
                                       "optional",
                                       "or",
                                       "order",
                                       "organization",
                                       "other",
                                       "output",
                                       "overflow",
                                       "packed-decimal",
                                       "page",
                                       "page-counter",
                                       "paragraph",
                                       "perform",
                                       "pf",
                                       "ph",
                                       "pic",
                                       "picture",
                                       "plus",
                                       "pointer",
                                       "positive",
                                       "present",
                                       "previous",
                                       "printing",
                                       "procedure",
                                       "procedure-pointer",
                                       "proceed",
                                       "program",
                                       "program-id",
                                       "quote",
                                       "quotes",
                                       "random",
                                       "rd",
                                       "read",
                                       "record",
                                       "records",
                                       "redefines",
                                       "reel",
                                       "reference",
                                       "relative",
                                       "release",
                                       "remainder",
                                       "renames",
                                       "replace",
                                       "replacing",
                                       "report",
                                       "reporting",
                                       "reports",
                                       "required",
                                       "reset",
                                       "return",
                                       "returning",
                                       "reverse-video",
                                       "rewind",
                                       "rewrite",
                                       "rf",
                                       "rh",
                                       "right",
                                       "rounded",
                                       "run",
                                       "screen",
                                       "sd",
                                       "search",
                                       "section",
                                       "secure",
                                       "security",
                                       "select",
                                       "sentence",
                                       "separate",
                                       "sequential",
                                       "set",
                                       "sign",
                                       "size",
                                       "sort",
                                       "source",
                                       "source-computer",
                                       "space",
                                       "spaces",
                                       "special-names",
                                       "standard",
                                       "start",
                                       "status",
                                       "stop",
                                       "string",
                                       "subtract",
                                       "sum",
                                       "suppress",
                                       "symbolic",
                                       "sync",
                                       "synchronized",
                                       "tallying",
                                       "terminate",
                                       "test",
                                       "than",
                                       "then",
                                       "through",
                                       "thru",
                                       "time",
                                       "times",
                                       "to",
                                       "trailing",
                                       "true",
                                       "type",
                                       "underline",
                                       "unstring",
                                       "until",
                                       "up",
                                       "update",
                                       "upon",
                                       "upper",
                                       "usage",
                                       "use",
                                       "using",
                                       "value",
                                       "values",
                                       "varying",
                                       "when",
                                       "with",
                                       "working-storage",
                                       "write",
                                       "zero",
                                       "zeroes",
                                       "zeros"};
    return k;
}
static bool isWord(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }

// Fixed or free format, decided by the first line that says something, as COB64 does. 0: nothing to go by yet
static int formatOf(const vector<string>& ln) {
    for (size_t k = 0; k < ln.size() && k < 400; k++) {
        string u;
        for (char c : ln[k]) {
            if (c == '\t')
                u += string(8 - u.size() % 8, ' ');
            else
                u += (char)toupper((unsigned char)c);
        }
        size_t a = u.find_first_not_of(' ');
        if (a == string::npos) continue;
        size_t q = u.find("FORMAT");
        if (q != string::npos && (u.find(">>") != string::npos || u.find("$SET") != string::npos))
            return u.find("FREE", q) == string::npos ? 1 : 2;
        if (u.size() > 6 && (u[6] == '*' || u[6] == '/')) return 1;
        if (u.compare(a, 2, "*>") == 0 || u[a] == '*') {
            if (a < 6) return 2;
            continue;
        }
        bool seq = true;
        for (size_t i = 0; i < 6 && i < u.size(); i++)
            if (u[i] != ' ' && !isdigit((unsigned char)u[i])) seq = false;
        return (seq && a >= 6) || (seq && u.size() > 7 && isdigit((unsigned char)u[0]) && u[6] == ' ') ? 1 : 2;
    }
    return 0;
}
// The screen column of every character (tabs go to the next multiple of 8)
static vector<int> columns(const string& s) {
    vector<int> v(s.size() + 1);
    int q = 0;
    for (size_t i = 0; i < s.size(); i++) {
        v[i] = q;
        q = s[i] == '\t' ? (q / 8 + 1) * 8 : q + 1;
    }
    v[s.size()] = q;
    return v;
}

// The part of a line that holds code: from a up to b. Comment lines have none.
static void codePart(Lang g, const string& s, size_t& a, size_t& b) {
    a = 0;
    b = s.size();
    if (g == Lang::Cob) {
        vector<int> v = columns(s);
        while (a < s.size() && v[a] < 6) {
            if (s[a] == '\t') break;
            a++;
        }
        while (b > a && v[b - 1] >= 72) b--;
        if (a < b && s[a] != '\t') {
            char c = s[a];
            if (c == '*' || c == '/') {
                a = b = 0;
                return;
            }
            a++;
        }
    }
    char q = 0;
    for (size_t i = a; i < b; i++) {
        if (q) {
            if (s[i] == q) q = 0;
        } else if (s[i] == '"' || s[i] == '\'')
            q = s[i];
        else if (s[i] == '*' && i + 1 < b && s[i + 1] == '>') {
            b = i;
            break;
        }
    }
}
struct Tk {
    string s;
    size_t c;
}; // a word in capitals, a period, or a literal with its first quote
static vector<Tk> tokens(Lang g, const string& s) {
    vector<Tk> r;
    size_t i, n;
    codePart(g, s, i, n);
    while (i < n) {
        char c = s[i];
        size_t e = i + 1;
        if (c == '"' || c == '\'') {
            while (e < n && s[e] != c) e++;
            r.push_back({s.substr(i, e - i), i});
            i = e < n ? e + 1 : n;
            continue;
        }
        if (isalnum((unsigned char)c)) {
            while (e < n && (isWord(s[e]) || s[e] == ':')) e++;
            string w = s.substr(i, e - i);
            for (char& x : w) x = (char)toupper((unsigned char)x);
            r.push_back({w, i});
            i = e;
            continue;
        }
        if (c == '.' && (e >= n || s[e] == ' ' || s[e] == '\t')) r.push_back({".", i});
        i = e;
    }
    return r;
}
static bool isNumber(const string& s) { return !s.empty() && s.find_first_not_of("0123456789") == string::npos; }

// Syntax colouring. COBOL needs no state between lines; the state stays for the sake of the document class.
static int colour(Lang g, const string& s, int, vector<Attr>* out) {
    if (!out) return 0;
    const Attr cText = 0x1E, cKey = 0x1F, cCom = 0x17, cStr = 0x1B, cNum = 0x1B, cHead = 0x1A;
    size_t n = s.size();
    out->assign(n, cText);
    auto set = [&](size_t a, size_t b, Attr c) {
        for (size_t i = a; i < b && i < n; i++) (*out)[i] = c;
    };
    if (g == Lang::Plain) return 0;
    if (g == Lang::Asm) {
        size_t sc = s.find(';');
        size_t q = s.find('\'');
        if (q != string::npos && q < sc) {
            size_t q2 = s.find('\'', q + 1);
            sc = q2 == string::npos ? string::npos : s.find(';', q2);
        }
        if (sc != string::npos) set(sc, n, 0x1A);
        size_t lim = std::min(n, sc), a = s.find_first_not_of(' ');
        if (a != string::npos && a < lim) {
            size_t b = a;
            while (b < lim && s[b] != ' ') b++;
            set(a, b, a == 0 ? 0x1B : 0x1F);
        }
        return 0;
    }
    size_t i, e;
    codePart(g, s, i, e);
    set(0, n, cCom);
    set(i, e, cText);
    size_t first = i;
    while (first < e && (s[first] == ' ' || s[first] == '\t')) first++;
    vector<int> col = columns(s);
    bool areaA = g == Lang::Free || (first < n && col[first] < 11), pic = false;
    int words = 0;
    while (i < e) {
        char ch = s[i];
        size_t k = i + 1;
        if (ch == ' ' || ch == '\t') {
            i++;
            continue;
        }
        if (pic && !isspace((unsigned char)ch)) { // the picture string
            string w;
            k = i;
            while (k < e && s[k] != ' ' && s[k] != '\t') k++;
            if (k > i + 1 && s[k - 1] == '.') k--;
            w = lowerA(s.substr(i, k - i));
            if (w == "is") {
                set(i, k, cKey);
                i = k;
                continue;
            }
            set(i, k, cNum);
            pic = false;
            i = k;
            continue;
        }
        if (ch == '"' || ch == '\'') {
            while (k < e && s[k] != ch) k++;
            if (k < e) k++;
            set(i, k, cStr);
            i = k;
            words++;
            continue;
        }
        if (isWord(ch) && ch != '-') {
            while (k < e && isWord(s[k])) k++;
            string w = lowerA(s.substr(i, k - i));
            bool digits = isdigit((unsigned char)ch) != 0;
            for (char c : w)
                if (isalpha((unsigned char)c) || c == '_') digits = false;
            if (digits) {
                while (k < e && (isdigit((unsigned char)s[k]) ||
                                 ((s[k] == '.' || s[k] == ',') && k + 1 < e && isdigit((unsigned char)s[k + 1]))))
                    k++;
                set(i, k, cNum);
            } else if (keywords().count(w)) {
                set(i, k, cKey);
                if (w == "pic" || w == "picture") pic = true;
                if (w == "division" || w == "section") set(first, k, cHead);
            }
            if (words == 0 && areaA && i == first && k < e && s[k] == '.' && !keywords().count(w) &&
                (k + 1 >= e || s[k + 1] == ' '))
                set(i, k, cHead); // a paragraph name
            i = k;
            words++;
            continue;
        }
        i++;
    }
    return 0;
}

struct Doc {
    wstring path;
    vector<string> ln{""};
    Lang lang = Lang::Cob;
    bool ro = false, mod = false;
    unsigned long long mtime = 0;
    vector<Edit> un, re;
    int grp = 0;
    int savedAt = 0;
    bool brk = true;
    vector<int> st{0, 0}; // colouring state at the start of each line

    int lines() const { return (int)ln.size(); }
    Pos clamp(Pos p) const {
        p.l = std::max(0, std::min(p.l, lines() - 1));
        p.c = std::max(0, std::min(p.c, (int)ln[(size_t)p.l].size()));
        return p;
    }
    Pos end() const { return {lines() - 1, (int)ln.back().size()}; }
    void setText(const string& s) {
        ln.clear();
        size_t a = 0;
        for (;;) {
            size_t b = s.find('\n', a);
            string l = s.substr(a, b == string::npos ? string::npos : b - a);
            if (!l.empty() && l.back() == '\r') l.pop_back();
            ln.push_back(l);
            if (b == string::npos) break;
            a = b + 1;
        }
        un.clear();
        re.clear();
        savedAt = 0;
        mod = false;
        brk = true;
        newLang();
        restate(0);
    }
    string get(Pos a, Pos b) const {
        if (a.l == b.l) return ln[(size_t)a.l].substr((size_t)a.c, (size_t)(b.c - a.c));
        string r = ln[(size_t)a.l].substr((size_t)a.c);
        for (int i = a.l + 1; i < b.l; i++) r += "\n" + ln[(size_t)i];
        return r + "\n" + ln[(size_t)b.l].substr(0, (size_t)b.c);
    }
    string all() const { return get({0, 0}, end()); }
    void newLang() {
        if (isCob(lang)) {
            int f = cfg.format ? cfg.format : formatOf(ln);
            if (f) lang = f == 2 ? Lang::Free : Lang::Cob;
        }
    }
    void restate(int from, int settle = 1 << 30) {
        bool same = st.size() == ln.size() + 1; // no lines added or removed: stop when the state settles
        st.resize(ln.size() + 1, 0);
        if (from == 0) st[0] = 0;
        for (size_t i = (size_t)from; i < ln.size(); i++) {
            int n = colour(lang, ln[i], st[i], nullptr);
            if (same && st[i + 1] == n && (int)i >= settle) break;
            st[i + 1] = n;
        }
    }
    Pos raw(Pos a, Pos b, const string& ins) { // replace a..b, return the end of the new text
        string head = ln[(size_t)a.l].substr(0, (size_t)a.c), tail = ln[(size_t)b.l].substr((size_t)b.c);
        vector<string> n;
        size_t p = 0;
        for (;;) {
            size_t q = ins.find('\n', p);
            n.push_back(ins.substr(p, q == string::npos ? string::npos : q - p));
            if (q == string::npos) break;
            p = q + 1;
        }
        Pos r{a.l + (int)n.size() - 1, (int)n.back().size() + (n.size() == 1 ? a.c : 0)};
        n.front() = head + n.front();
        n.back() += tail;
        if (n.size() == 1 && a.l == b.l)
            ln[(size_t)a.l] = n[0];
        else {
            ln.erase(ln.begin() + a.l, ln.begin() + b.l + 1);
            ln.insert(ln.begin() + a.l, n.begin(), n.end());
        }
        if (a.l < 400) newLang();
        restate(a.l, r.l);
        return r;
    }
    static Pos after(Pos a, const string& s) {
        Pos r = a;
        for (char c : s)
            if (c == '\n') {
                r.l++;
                r.c = 0;
            } else
                r.c++;
        return r;
    }
    Pos replace(Pos a, Pos b, const string& ins, Pos cur) {
        if (b < a) std::swap(a, b);
        string del = get(a, b);
        if (del.empty() && ins.empty()) return a;
        Pos r = raw(a, b, ins);
        re.clear();
        if (savedAt > (int)un.size()) savedAt = -1;
        bool joined = false;
        if (!brk && !un.empty() && (int)un.size() != savedAt) { // one undo step for a run of typing or deleting
            Edit& u = un.back();
            if (del.empty() && ins.size() == 1 && ins[0] != '\n' && u.del.empty() && after(u.at, u.ins) == a) {
                u.ins += ins;
                joined = true;
            } else if (ins.empty() && u.ins.empty() && del.size() == 1 && del[0] != '\n') {
                if (after(a, del) == u.at) {
                    u.del = del + u.del;
                    u.at = a;
                    joined = true;
                } else if (a == u.at) {
                    u.del += del;
                    joined = true;
                }
            }
        }
        if (!joined) un.push_back({a, cur, del, ins, grp});
        brk = ins.size() > 1 || del.size() > 1 || ins == "\n" || del == "\n";
        mod = true;
        return r;
    }
    bool undo(Pos& cur) {
        if (un.empty()) return false;
        int g = un.back().grp;
        while (!un.empty() && un.back().grp == g) {
            Edit u = un.back();
            un.pop_back();
            raw(u.at, after(u.at, u.ins), u.del);
            cur = u.curB;
            re.push_back(u);
            if (g == 0) break;
        }
        brk = true;
        mod = (int)un.size() != savedAt;
        return true;
    }
    bool redo(Pos& cur) {
        if (re.empty()) return false;
        int g = re.back().grp;
        while (!re.empty() && re.back().grp == g) {
            Edit u = re.back();
            re.pop_back();
            cur = raw(u.at, after(u.at, u.del), u.ins);
            un.push_back(u);
            if (g == 0) break;
        }
        brk = true;
        mod = (int)un.size() != savedAt;
        return true;
    }
    bool save() {
        string s;
        for (size_t i = 0; i < ln.size(); i++) {
            if (i) s += "\r\n";
            s += ln[i];
        }
        if (!writeFile(path, s)) return false;
        mod = false;
        savedAt = (int)un.size();
        brk = true;
        mtime = fileTime(path);
        return true;
    }
    bool load(const wstring& p) {
        string s;
        if (!readFile(p, s)) return false;
        size_t z = isCob(lang) ? s.find('\x1A') : string::npos;
        if (z != string::npos) s.resize(z);
        if (s.compare(0, 3, "\xEF\xBB\xBF") == 0) s.erase(0, 3);
        path = p;
        setText(s);
        mtime = fileTime(p);
        return true;
    }
};
// one undo group around several edits
struct Group {
    Doc& d;
    int old;
    explicit Group(Doc& x) : d(x), old(x.grp) {
        static int serial = 0;
        if (!old) d.grp = ++serial;
        d.brk = true;
    }
    ~Group() {
        d.grp = old;
        d.brk = true;
    }
    Group(const Group&) = delete;
    Group& operator=(const Group&) = delete;
};

// ------------------------------------------------------------------ windows --
enum class Kind { Edit, Asm, Output, Help };
struct Win {
    int x = 0, y = 1, w = 80, h = 20;
    bool zoom = false;
    RECT back{0, 0, 0, 0};
    int no = 0;
    Kind kind = Kind::Edit;
    wstring title;
    Doc d;
    Pos cur, anc;
    bool sel = false;
    int top = 0, left = 0, want = -1;
    bool block = false;
    wstring err;
    int errLine = -1;

    int vw() const { return w - 2; }
    int vh() const { return h - 2; }
    const string& line(int l) const { return d.ln[(size_t)l]; }
    int vcol(int l, int c) const {
        int v = 0;
        const string& s = line(l);
        for (int i = 0; i < c && i < (int)s.size(); i++) v = s[(size_t)i] == '\t' ? (v / 8 + 1) * 8 : v + 1;
        return v;
    }
    int idx(int l, int v) const {
        int q = 0;
        const string& s = line(l);
        for (int i = 0; i < (int)s.size(); i++) {
            int nq = s[(size_t)i] == '\t' ? (q / 8 + 1) * 8 : q + 1;
            if (v < nq) return i;
            q = nq;
        }
        return (int)s.size();
    }
    void show() {
        cur = d.clamp(cur);
        int v = vcol(cur.l, cur.c);
        if (cur.l < top) top = cur.l;
        if (cur.l >= top + vh()) top = cur.l - vh() + 1;
        if (v < left) left = std::max(0, v - 8);
        if (v >= left + vw()) left = v - vw() + 9;
        top = std::max(0, std::min(top, d.lines() - 1));
    }
    void centre() {
        top = std::max(0, cur.l - vh() / 2);
        show();
    }
    bool hasSel() const { return sel && anc != cur; }
    Pos a() const { return anc < cur ? anc : cur; }
    Pos b() const { return anc < cur ? cur : anc; }
    void to(Pos p, bool ext, bool keep = false) {
        if (ext) {
            if (!sel) {
                anc = cur;
                sel = true;
            }
        } else if (!keep)
            sel = false;
        cur = d.clamp(p);
        d.brk = true;
        want = -1;
        show();
    }
    void vert(int dl, bool ext) {
        int v = want >= 0 ? want : vcol(cur.l, cur.c);
        int l = std::max(0, std::min(cur.l + dl, d.lines() - 1));
        to({l, idx(l, v)}, ext);
        want = v;
    }
    void insert(const string& s) {
        if (d.ro) {
            MessageBeep(MB_OK);
            return;
        }
        Pos p = a(), q = hasSel() ? b() : cur;
        if (!hasSel()) p = cur;
        Pos c = cur;
        sel = false;
        cur = d.replace(p, q, s, c);
        want = -1;
        show();
    }
    void del(Pos p, Pos q) {
        if (d.ro) {
            MessageBeep(MB_OK);
            return;
        }
        Pos c = cur;
        sel = false;
        if (q < p) std::swap(p, q);
        cur = d.replace(p, q, "", c);
        want = -1;
        show();
    }
    Pos prevWord(Pos p) const {
        if (p.c == 0) return p.l ? Pos{p.l - 1, (int)line(p.l - 1).size()} : p;
        const string& s = line(p.l);
        while (p.c > 0 && !isWord(s[(size_t)p.c - 1])) p.c--;
        while (p.c > 0 && isWord(s[(size_t)p.c - 1])) p.c--;
        return p;
    }
    Pos nextWord(Pos p) const {
        const string& s = line(p.l);
        int n = (int)s.size();
        if (p.c >= n) return p.l + 1 < d.lines() ? Pos{p.l + 1, 0} : p;
        while (p.c < n && isWord(s[(size_t)p.c])) p.c++;
        while (p.c < n && !isWord(s[(size_t)p.c])) p.c++;
        return p;
    }
    string wordAt() const {
        const string& s = line(cur.l);
        int i = cur.c, j = cur.c;
        while (i > 0 && isWord(s[(size_t)i - 1])) i--;
        while (j < (int)s.size() && isWord(s[(size_t)j])) j++;
        return s.substr((size_t)i, (size_t)(j - i));
    }
    void draw(bool act) {
        Attr fa = act ? 0x1F : 0x17;
        if (kind == Kind::Help) fa = act ? 0x3F : 0x30;
        Attr body = kind == Kind::Help ? 0x30 : 0x1E;
        fill(x, y, w, h, L' ', body);
        frame(x, y, w, h, fa, act);
        wstring t = L" " + title + L" ";
        if ((int)t.size() > w - 18) t = L" ..." + t.substr(t.size() - (size_t)std::max(0, w - 22));
        text(x + (w - (int)t.size()) / 2, y, t, fa);
        if (no) text(x + w - 7, y, num(no), fa);
        if (act) {
            put(x + 2, y, L'[', fa);
            put(x + 3, y, 0x25A0, (Attr)((fa & 0xF0) | 0x0A));
            put(x + 4, y, L']', fa);
            put(x + w - 5, y, L'[', fa);
            put(x + w - 4, y, zoom ? 0x2195 : 0x2191, (Attr)((fa & 0xF0) | 0x0A));
            put(x + w - 3, y, L']', fa);
        }
        int n = d.lines(), v = vcol(cur.l, cur.c);
        Pos sa = a(), sb = b();
        bool hs = hasSel();
        vector<Attr> col;
        for (int r = 0; r < vh(); r++) {
            int l = top + r;
            if (l >= n) break;
            const string& s = line(l);
            if (kind == Kind::Edit || kind == Kind::Asm)
                colour(d.lang, s, d.st[(size_t)l], &col);
            else
                col.assign(s.size(), body);
            if (kind == Kind::Help && !s.empty() && s[0] == '\x01') col.assign(s.size(), 0x3F);
            Attr bar = l == errLine ? 0x30 : 0;
            if (bar) fill(x + 1, y + 1 + r, vw(), 1, L' ', bar);
            int q = 0;
            for (int i = 0; i <= (int)s.size(); i++) {
                Pos p{l, i};
                bool in = hs && !(p < sa) && p < sb;
                if (i == (int)s.size()) {
                    if (in && q >= left && q < left + vw()) put(x + 1 + q - left, y + 1 + r, L' ', 0x71);
                    break;
                }
                int nq = s[(size_t)i] == '\t' ? (q / 8 + 1) * 8 : q + 1;
                for (int k = q; k < nq; k++)
                    if (k >= left && k < left + vw())
                        put(x + 1 + k - left, y + 1 + r,
                            s[(size_t)i] == '\t' || s[(size_t)i] == '\x01' ? L' ' : cp437((unsigned char)s[(size_t)i]),
                            in    ? 0x71
                            : bar ? bar
                                  : col[(size_t)i]);
                q = nq;
            }
            if (kind == Kind::Edit && d.lang == Lang::Cob && !bar && q <= 72 && left <= 72 && 72 < left + vw() &&
                !(q == 72 && hs))
                put(x + 1 + 72 - left, y + 1 + r, 0x2502, 0x13); // the code ends here
        }
        if (!err.empty()) {
            int ey = cur.l == top ? y + vh() : y + 1; // never on top of the line itself
            fill(x + 1, ey, vw(), 1, L' ', 0x4F);
            text(x + 2, ey, err.substr(0, (size_t)std::max(0, vw() - 2)), 0x4F);
        }
        if (act) {
            // scroll bars
            int bh = h - 2;
            if (bh > 3) {
                fill(x + w - 1, y + 1, 1, bh, 0x2592, 0x31);
                put(x + w - 1, y + 1, 0x25B2, 0x31);
                put(x + w - 1, y + bh, 0x25BC, 0x31);
                int p = n > 1 ? (int)((long long)cur.l * (bh - 3) / (n - 1)) : 0;
                put(x + w - 1, y + 2 + p, 0x25A0, 0x31);
            }
            int bx = x + 20, bw = w - 22;
            if (bw > 6) {
                fill(bx, y + h - 1, bw, 1, 0x2592, 0x31);
                put(bx, y + h - 1, 0x25C4, 0x31);
                put(bx + bw - 1, y + h - 1, 0x25BA, 0x31);
                put(bx + 1 + std::min(bw - 3, left * (bw - 3) / 200), y + h - 1, 0x25A0, 0x31);
            }
            wstring lc = L" " + num(cur.l + 1) + L":" + num(v + 1) + L" ";
            text(x + 9 - (int)lc.size() / 2, y + h - 1, lc, d.lang == Lang::Cob && kind == Kind::Edit && v >= 72 ? 0x4F : fa);
            if (d.mod) put(x + 2, y + h - 1, L'*', fa);
            if (d.ro && kind != Kind::Help) text(x + 1, y + h - 1, L"R/O", fa);
            if (cur.l >= top && cur.l < top + vh() && v >= left && v < left + vw()) {
                gCurX = x + 1 + v - left;
                gCurY = y + 1 + cur.l - top;
                gCurBlock = block;
            }
        }
    }
};
static vector<std::unique_ptr<Win>> wins; // back to front; the last one is active
static Win* active() { return wins.empty() ? nullptr : wins.back().get(); }
static Win* editor() {
    Win* w = active();
    return w && w->kind == Kind::Edit ? w : nullptr;
}
static void raise(Win* w) {
    for (size_t i = 0; i < wins.size(); i++)
        if (wins[i].get() == w) {
            auto p = std::move(wins[i]);
            wins.erase(wins.begin() + (long)i);
            wins.push_back(std::move(p));
            return;
        }
}
static void fit(Win& w) {
    if (w.zoom) {
        w.x = 0;
        w.y = 1;
        w.w = W;
        w.h = H - 2;
    }
    w.w = std::max(26, std::min(w.w, W));
    w.h = std::max(5, std::min(w.h, H - 2));
    w.x = std::max(3 - w.w + 6, std::min(w.x, W - 8));
    w.y = std::max(1, std::min(w.y, H - 3));
}
static void zoomWin(Win& w) {
    if (w.zoom) {
        w.zoom = false;
        w.x = w.back.left;
        w.y = w.back.top;
        w.w = w.back.right;
        w.h = w.back.bottom;
    } else {
        w.back = {w.x, w.y, w.w, w.h};
        w.zoom = true;
    }
    fit(w);
    w.show();
}
static Win* newWin(Kind k, const wstring& title) {
    auto p = std::make_unique<Win>();
    Win* w = p.get();
    w->kind = k;
    w->title = title;
    w->d.lang = k == Kind::Edit ? Lang::Cob : k == Kind::Asm ? Lang::Asm : Lang::Plain;
    w->d.ro = k != Kind::Edit;
    std::set<int> used;
    for (auto& q : wins) used.insert(q->no);
    int n = 1;
    while (used.count(n)) n++;
    w->no = n;
    int o = (int)(wins.size() % 6);
    w->x = o;
    w->y = 1 + o;
    w->w = W - o;
    w->h = H - 2 - o;
    if (wins.empty() || active()->zoom) {
        w->back = {2, 2, W - 6, H - 6};
        w->zoom = true;
    }
    if (k == Kind::Output) {
        w->zoom = false;
        w->h = std::max(8, H / 3);
        w->y = H - 1 - w->h;
        w->x = 0;
        w->w = W;
    }
    if (k == Kind::Help) {
        w->zoom = false;
        w->w = std::min(W - 4, 76);
        w->h = H - 6;
        w->x = (W - w->w) / 2;
        w->y = 3;
    }
    wins.push_back(std::move(p));
    fit(*w);
    return w;
}

// -------------------------------------------------------------- menu bar etc --
enum Cmd {
    cNone,
    cNew,
    cOpen,
    cSave,
    cSaveAs,
    cSaveAll,
    cChDir,
    cShell,
    cExit,
    cUndo,
    cRedo,
    cCut,
    cCopy,
    cPaste,
    cClear,
    cSelAll,
    cNewProg,
    cComment,
    cFind,
    cReplace,
    cAgain,
    cGoto,
    cProcs,
    cDef,
    cNextErr,
    cPrevErr,
    cLastErr,
    cRun,
    cParams,
    cStop,
    cCompile,
    cMake,
    cPrimary,
    cClrPrimary,
    cAsm,
    cInfo,
    cUser,
    cOutput,
    cAscii,
    cOptComp,
    cOptDir,
    cOptEnv,
    cTile,
    cCascade,
    cCloseAll,
    cMove,
    cZoom,
    cNext,
    cPrev,
    cClose,
    cList,
    cHelp,
    cIndex,
    cTopic,
    cKeys,
    cAbout,
    cMenu,
    cRecent0 = 200,
    cWin0 = 300
};
struct Item {
    wstring t, key;
    int cmd;
};
struct Menu {
    wstring t;
    vector<Item> i;
    int x = 0;
};
static vector<Menu> gMenus;
static int gOpenMenu = -1, gOpenItem = 0;
static void buildMenus() {
    gMenus = {
        {L"~F~ile",
         {{L"~N~ew", L"", cNew},
          {L"New from ~t~emplate...", L"", cNewProg},
          {L"~O~pen...", L"F3", cOpen},
          {L"~S~ave", L"F2", cSave},
          {L"Save ~a~s...", L"", cSaveAs},
          {L"Save a~l~l", L"", cSaveAll},
          {},
          {L"~C~hange dir...", L"", cChDir},
          {L"Command ~p~rompt", L"", cShell},
          {L"E~x~it", L"Alt+X", cExit}}},
        {L"~E~dit",
         {{L"~U~ndo", L"Alt+BkSp", cUndo},
          {L"~R~edo", L"Ctrl+Shift+Z", cRedo},
          {},
          {L"Cu~t~", L"Shift+Del", cCut},
          {L"~C~opy", L"Ctrl+Ins", cCopy},
          {L"~P~aste", L"Shift+Ins", cPaste},
          {L"C~l~ear", L"Ctrl+Del", cClear},
          {},
          {L"Select ~a~ll", L"Ctrl+A", cSelAll},
          {},
          {L"Co~m~ment in/out", L"Ctrl+/", cComment}}},
        {L"~S~earch",
         {{L"~F~ind...", L"Ctrl+F", cFind},
          {L"~R~eplace...", L"Ctrl+H", cReplace},
          {L"~S~earch again", L"Ctrl+L", cAgain},
          {},
          {L"~G~o to line...", L"Ctrl+G", cGoto},
          {L"~O~utline...", L"F11", cProcs},
          {L"Go to ~d~efinition", L"F12", cDef},
          {},
          {L"~N~ext error", L"F8", cNextErr},
          {L"~P~revious error", L"Shift+F8", cPrevErr},
          {L"Show last ~e~rror", L"", cLastErr}}},
        {L"~R~un", {{L"~R~un", L"Ctrl+F9", cRun}, {L"~S~top program", L"Ctrl+F2", cStop}, {L"P~a~rameters...", L"", cParams}}},
        {L"~C~ompile",
         {{L"~C~ompile", L"Alt+F9", cCompile},
          {L"~M~ake", L"F9", cMake},
          {},
          {L"~P~rimary file...", L"", cPrimary},
          {cfg.primary.empty() ? wstring(L"C~l~ear primary file") : L"C~l~ear primary (" + plain(nameOf(cfg.primary)) + L")", L"",
           cClrPrimary},
          {},
          {L"~V~iew assembly", L"Shift+F9", cAsm},
          {L"~I~nformation...", L"", cInfo}}},
        {L"~D~ebug", {{L"~U~ser screen", L"Alt+F5", cUser}, {L"Compiler ~o~utput", L"", cOutput}}},
        {L"~T~ools", {{L"~A~SCII chart...", L"", cAscii}}},
        {L"~O~ptions",
         {{L"~C~ompiler...", L"", cOptComp}, {L"~D~irectories...", L"", cOptDir}, {L"~E~nvironment...", L"", cOptEnv}}},
        {L"~W~indow",
         {{L"~T~ile", L"", cTile},
          {L"C~a~scade", L"", cCascade},
          {L"Cl~o~se all", L"", cCloseAll},
          {},
          {L"~S~ize/Move", L"Ctrl+F5", cMove},
          {L"~Z~oom", L"F5", cZoom},
          {L"~N~ext", L"F6", cNext},
          {L"~P~revious", L"Shift+F6", cPrev},
          {L"~C~lose", L"Alt+F3", cClose},
          {},
          {L"~L~ist...", L"Alt+0", cList}}},
        {L"~H~elp",
         {{L"~C~ontents", L"F1", cHelp},
          {L"~I~ndex...", L"Shift+F1", cIndex},
          {L"~T~opic search", L"Ctrl+F1", cTopic},
          {L"~K~eyboard", L"", cKeys},
          {},
          {L"~A~bout...", L"", cAbout}}}};
    if (!cfg.recent.empty()) {
        auto& f = gMenus[0].i;
        f.push_back({});
        for (size_t k = 0; k < cfg.recent.size() && k < 6; k++) {
            wstring n = cfg.recent[k];
            if (n.size() > 34) n = L"..." + n.substr(n.size() - 31);
            f.push_back({L"~" + num((long long)k + 1) + L"~ " + plain(n), L"", cRecent0 + (int)k});
        }
    }
    int x = 3;
    for (Menu& m : gMenus) {
        m.x = x;
        x += hotLen(m.t) + 2;
    }
}
struct Hint {
    const wchar_t* key;
    const wchar_t* t;
    int cmd;
};
static const Hint kHints[] = {{L"F1", L" Help", cHelp},           {L"F2", L" Save", cSave},    {L"F3", L" Open", cOpen},
                              {L"Alt+F9", L" Compile", cCompile}, {L"Ctrl+F9", L" Run", cRun}, {L"Shift+F9", L" Assembly", cAsm},
                              {L"F10", L" Menu", cMenu}};
static wstring gStatus;
static bool gRunning = false;
static void drawDesktop() {
    fill(0, 1, W, H - 2, 0x2591, 0x71);
    for (size_t i = 0; i < wins.size(); i++) wins[i]->draw(i + 1 == wins.size());
    fill(0, 0, W, 1, L' ', 0x70);
    for (size_t i = 0; i < gMenus.size(); i++) {
        bool o = (int)i == gOpenMenu;
        if (o) fill(gMenus[i].x - 1, 0, hotLen(gMenus[i].t) + 2, 1, L' ', 0x20);
        hotText(gMenus[i].x, 0, gMenus[i].t, o ? 0x20 : 0x70, o ? 0x24 : 0x74);
    }
    fill(0, H - 1, W, 1, L' ', 0x70);
    if (!gStatus.empty()) {
        text(1, H - 1, gStatus, 0x70);
        return;
    }
    int x = 1;
    for (const Hint& h : kHints) {
        int n = (int)(wcslen(h.key) + wcslen(h.t));
        if (x + n >= W) break;
        text(x, H - 1, h.key, 0x74);
        text(x + (int)wcslen(h.key), H - 1, h.t, 0x70);
        x += n + 2;
    }
    if (gRunning && x + 10 < W) text(W - 10, H - 1, L"\x25BA running", 0x72);
}
static int hintAt(int mx) {
    int x = 1;
    for (const Hint& h : kHints) {
        int n = (int)(wcslen(h.key) + wcslen(h.t));
        if (x + n >= W) break;
        if (mx >= x && mx < x + n) return h.cmd;
        x += n + 2;
    }
    return 0;
}

// Drop-down menus. Returns the chosen command.
static int menuLoop(int start, bool open) {
    gOpenMenu = start;
    gOpenItem = 0;
    bool drop = open;
    int n = (int)gMenus.size();
    bool pressed = open;
    auto geo = [&](int& x, int& w, int& h) {
        const Menu& m = gMenus[(size_t)gOpenMenu];
        w = 0;
        for (const Item& i : m.i) w = std::max(w, hotLen(i.t) + (i.key.empty() ? 0 : (int)i.key.size() + 2));
        w += 6;
        h = (int)m.i.size() + 2;
        x = std::max(0, std::min(m.x - 2, W - w - 2));
    };
    Layer l([&] {
        if (!drop || gOpenMenu < 0) return;
        int x, w, h;
        geo(x, w, h);
        const Menu& m = gMenus[(size_t)gOpenMenu];
        shadow(x, 1, w, h);
        fill(x, 1, w, h, L' ', 0x70);
        frame(x + 1, 1, w - 2, h, 0x70, false);
        for (size_t k = 0; k < m.i.size(); k++) {
            int y = 2 + (int)k;
            const Item& it = m.i[k];
            if (!it.cmd) {
                put(x + 1, y, 0x251C, 0x70);
                for (int i = 2; i < w - 2; i++) put(x + i, y, 0x2500, 0x70);
                put(x + w - 2, y, 0x2524, 0x70);
                continue;
            }
            bool s = (int)k == gOpenItem;
            if (s) fill(x + 2, y, w - 4, 1, L' ', 0x20);
            hotText(x + 3, y, it.t, s ? 0x20 : 0x70, s ? 0x24 : 0x74);
            text(x + w - 3 - (int)it.key.size(), y, it.key, s ? 0x20 : 0x70);
        }
    });
    auto step = [&](int d) {
        const auto& it = gMenus[(size_t)gOpenMenu].i;
        int k = (int)it.size();
        do gOpenItem = (gOpenItem + d + k) % k;
        while (!it[(size_t)gOpenItem].cmd);
    };
    int res = 0;
    for (;;) {
        Ev e = getEvent();
        if (e.t == E::Key) {
            if (e.vk == VK_ESCAPE) {
                if (drop && !open) {
                    drop = false;
                    continue;
                }
                break;
            }
            if (e.vk == VK_F10 || e.vk == VK_MENU) break;
            if (e.vk == VK_LEFT || e.vk == VK_RIGHT) {
                gOpenMenu = (gOpenMenu + (e.vk == VK_LEFT ? n - 1 : 1)) % n;
                gOpenItem = 0;
                continue;
            }
            if (e.vk == VK_DOWN) {
                if (!drop)
                    drop = true;
                else
                    step(1);
                continue;
            }
            if (e.vk == VK_UP) {
                if (drop) step(-1);
                continue;
            }
            if (e.vk == VK_HOME) {
                gOpenItem = 0;
                continue;
            }
            if (e.vk == VK_END) {
                gOpenItem = 0;
                step(-1);
                continue;
            }
            if (e.vk == VK_RETURN) {
                if (!drop) {
                    drop = true;
                    continue;
                }
                res = gMenus[(size_t)gOpenMenu].i[(size_t)gOpenItem].cmd;
                break;
            }
            if ((e.vk >= 'A' && e.vk <= 'Z') || (e.vk >= '0' && e.vk <= '9')) {
                gSwallow = true;
                if (drop && !e.alt) {
                    for (const Item& i : gMenus[(size_t)gOpenMenu].i)
                        if (i.cmd && hotKey(i.t) == e.vk) res = i.cmd;
                    if (res) break;
                } else
                    for (int k = 0; k < n; k++)
                        if (hotKey(gMenus[(size_t)k].t) == e.vk) {
                            gOpenMenu = k;
                            gOpenItem = 0;
                            drop = true;
                        }
            }
        } else if (e.t == E::Down || e.t == E::Up || (e.t == E::Move && pressed)) {
            if (e.t == E::Down) pressed = true;
            if (e.y == 0) {
                int hit = -1;
                for (int k = 0; k < n; k++)
                    if (e.x >= gMenus[(size_t)k].x - 1 && e.x <= gMenus[(size_t)k].x + hotLen(gMenus[(size_t)k].t)) hit = k;
                if (e.t == E::Down && hit == gOpenMenu && drop) break;
                if (hit >= 0 && (hit != gOpenMenu || !drop)) {
                    gOpenMenu = hit;
                    gOpenItem = 0;
                    drop = true;
                }
            } else if (drop) {
                int x, w, h;
                geo(x, w, h);
                int k = e.y - 2;
                bool in = e.x > x + 1 && e.x < x + w - 2 && k >= 0 && k < h - 2;
                if (in && gMenus[(size_t)gOpenMenu].i[(size_t)k].cmd) {
                    gOpenItem = k;
                    if (e.t == E::Up) {
                        res = gMenus[(size_t)gOpenMenu].i[(size_t)k].cmd;
                        break;
                    }
                } else if (e.t == E::Down && !in)
                    break;
            } else if (e.t == E::Down)
                break;
            if (e.t == E::Up) pressed = false;
        } else if (e.t == E::Close) {
            gQ.push_back(e);
            break;
        } else if (e.t == E::RunMsg || e.t == E::Drop)
            gPending.push_back(e);
    }
    gOpenMenu = -1;
    return res;
}

// ------------------------------------------------------------------ dialogs --
struct Ctl {
    enum T { Label, Input, Check, Radio, List, Button } t;
    int x, y, w, h;
    wstring s;
    int id = 0;
    wstring v;
    bool on = false;
    vector<wstring> items;
    int sel = 0, top = 0, pos = 0, off = 0;
    bool fresh = true;
};
enum { idOK = 1, idCancel = 2, idYes = 3, idNo = 4, idAll = 5 };
class Dialog {
public:
    wstring title;
    int w, h;
    vector<Ctl> c;
    int focus = -1;
    int def = idOK;
    Attr bg = 0x70;
    std::function<int(int)> onCmd;  // button or double-click: 0 = stay, otherwise close with the value
    std::function<void(int)> onSel; // the highlighted list item changed
    Dialog(const wstring& t, int ww, int hh) : title(t), w(ww), h(hh) {}
    Ctl& add(Ctl::T t, int x, int y, int ww, int hh, const wstring& s, int id = 0) {
        Ctl k;
        k.t = t;
        k.x = x;
        k.y = y;
        k.w = ww;
        k.h = hh;
        k.s = s;
        k.id = id;
        c.push_back(k);
        return c.back();
    }
    void label(int x, int y, const wstring& s) { add(Ctl::Label, x, y, hotLen(s), 1, s); }
    Ctl& input(int x, int y, int ww, const wstring& cap, const wstring& v, int id) {
        if (!cap.empty()) label(x, y - 1, cap);
        Ctl& k = add(Ctl::Input, x, y, ww, 1, cap, id);
        k.v = v;
        k.pos = (int)v.size();
        return k;
    }
    void check(int x, int y, const wstring& s, bool on, int id) { add(Ctl::Check, x, y, hotLen(s) + 5, 1, s, id).on = on; }
    void button(int x, int y, const wstring& s, int id, int ww = 10) { add(Ctl::Button, x, y, ww, 1, s, id); }
    Ctl& get(int id) {
        for (Ctl& k : c)
            if (k.id == id) return k;
        return c[0];
    }

    int exec() {
        int dx = (W - w) / 2, dy = std::max(1, (H - h) / 2);
        if (focus < 0)
            for (size_t i = 0; i < c.size(); i++)
                if (c[i].t != Ctl::Label) {
                    focus = (int)i;
                    break;
                }
        Layer l([&] { draw(dx, dy); });
        int downBtn = -1;
        for (;;) {
            Ev e = getEvent();
            int cmd = 0;
            Ctl* f = focus >= 0 ? &c[(size_t)focus] : nullptr;
            if (e.t == E::Key) {
                if (e.vk == VK_ESCAPE) {
                    return idCancel;
                }
                if (e.vk == VK_TAB) {
                    move(e.shift ? -1 : 1);
                    continue;
                }
                if (e.vk == VK_RETURN) {
                    cmd = f && f->t == Ctl::Button ? f->id : def;
                } else if (e.alt && !e.ctrl) {
                    gSwallow = true;
                    cmd = hot(e.vk);
                } else if (f && f->t == Ctl::Input)
                    inputKey(*f, e);
                else if (f && f->t == Ctl::List)
                    listKey(*f, e);
                else if (f && e.vk == VK_SPACE) {
                    gSwallow = true;
                    if (f->t == Ctl::Button)
                        cmd = f->id;
                    else
                        toggle(*f);
                } else if (e.vk == VK_DOWN || e.vk == VK_RIGHT)
                    move(1);
                else if (e.vk == VK_UP || e.vk == VK_LEFT)
                    move(-1);
                else if (e.vk >= 'A' && e.vk <= 'Z') {
                    gSwallow = true;
                    cmd = hot(e.vk);
                }
            } else if (e.t == E::Char && f && f->t == Ctl::Input) {
                if (f->fresh) {
                    f->v.clear();
                    f->pos = 0;
                }
                f->fresh = false;
                f->v.insert((size_t)f->pos++, 1, e.ch);
                if (onSel) onSel(-f->id);
            } else if (e.t == E::Char && f && f->t == Ctl::List) {
                int n = (int)f->items.size();
                for (int k = 1; k <= n; k++) {
                    int q = (f->sel + k) % n;
                    const wstring& s = f->items[(size_t)q];
                    if (!s.empty() && towupper(s[0]) == towupper(e.ch)) {
                        select(*f, q);
                        break;
                    }
                }
            } else if (e.t == E::Down || e.t == E::Dbl) {
                int mx = e.x - dx, my = e.y - dy;
                if (my == 0 && mx >= 2 && mx <= 4) return idCancel;
                if (my == 0 && mx >= 0 && mx < w) {
                    drag(e, dx, dy);
                    continue;
                }
                for (size_t i = 0; i < c.size(); i++) {
                    Ctl& k = c[i];
                    if (k.t == Ctl::Label || mx < k.x || mx >= k.x + k.w || my < k.y || my >= k.y + k.h) continue;
                    setFocus((int)i);
                    if (k.t == Ctl::Button)
                        downBtn = (int)i;
                    else if (k.t == Ctl::Check || k.t == Ctl::Radio)
                        toggle(k);
                    else if (k.t == Ctl::Input) {
                        k.fresh = false;
                        k.pos = std::min((int)k.v.size(), k.off + std::max(0, mx - k.x - 1));
                    } else if (k.t == Ctl::List) {
                        if (mx == k.x + k.w - 1) {
                            int q = (int)k.items.size();
                            select(k, my == k.y             ? k.sel - 1
                                      : my == k.y + k.h - 1 ? k.sel + 1
                                                            : (my - k.y - 1) * (q - 1) / std::max(1, k.h - 3));
                        } else {
                            int q = k.top + my - k.y;
                            if (q < (int)k.items.size()) {
                                select(k, q);
                                if (e.t == E::Dbl) cmd = def;
                            }
                        }
                    }
                }
            } else if (e.t == E::Up && downBtn >= 0) {
                Ctl& k = c[(size_t)downBtn];
                if (e.x - dx >= k.x && e.x - dx < k.x + k.w && e.y - dy == k.y) cmd = k.id;
                downBtn = -1;
            } else if (e.t == E::Wheel && f && f->t == Ctl::List)
                select(*f, f->sel - e.d * 3);
            else if (e.t == E::Close) {
                gQ.push_back(e);
                return idCancel;
            } else if (e.t == E::RunMsg || e.t == E::Drop)
                gPending.push_back(e);
            if (cmd) {
                int r = cmd == idCancel ? idCancel : onCmd ? onCmd(cmd) : cmd;
                if (r) return r;
            }
        }
    }

private:
    void setFocus(int i) {
        focus = i;
        if (c[(size_t)i].t == Ctl::Input) c[(size_t)i].fresh = true;
    }
    void move(int d) {
        int n = (int)c.size();
        int i = focus;
        do i = (i + d + n) % n;
        while (c[(size_t)i].t == Ctl::Label);
        setFocus(i);
    }
    void toggle(Ctl& k) {
        if (k.t == Ctl::Check)
            k.on = !k.on;
        else if (k.t == Ctl::Radio) {
            for (Ctl& q : c)
                if (q.t == Ctl::Radio) q.on = false;
            k.on = true;
        }
    }
    int hot(int vk) {
        for (size_t i = 0; i < c.size(); i++) {
            if (hotKey(c[i].s) != (wchar_t)vk) continue;
            if (c[i].t == Ctl::Button) return c[i].id;
            if (c[i].t == Ctl::Label) {
                if (i + 1 < c.size()) setFocus((int)i + 1);
                return 0;
            }
            if (c[i].t == Ctl::Input) continue;
            setFocus((int)i);
            toggle(c[i]);
            return 0;
        }
        return 0;
    }
    void select(Ctl& k, int i) {
        int n = (int)k.items.size();
        if (!n) return;
        k.sel = std::max(0, std::min(i, n - 1));
        if (k.sel < k.top) k.top = k.sel;
        if (k.sel >= k.top + k.h) k.top = k.sel - k.h + 1;
        if (onSel) onSel(k.id);
    }
    void listKey(Ctl& k, const Ev& e) {
        switch (e.vk) {
        case VK_UP: select(k, k.sel - 1); break;
        case VK_DOWN: select(k, k.sel + 1); break;
        case VK_PRIOR: select(k, k.sel - k.h); break;
        case VK_NEXT: select(k, k.sel + k.h); break;
        case VK_HOME: select(k, 0); break;
        case VK_END: select(k, 1 << 30); break;
        default: break;
        }
    }
    void inputKey(Ctl& k, const Ev& e) {
        int n = (int)k.v.size();
        bool ch = false;
        if (e.ctrl && e.vk == 'V') {
            wstring s = trim(fromCp(getClip()));
            size_t q = s.find(L'\r');
            if (q != wstring::npos) s.resize(q);
            if (k.fresh) {
                k.v.clear();
                k.pos = 0;
            }
            k.v.insert((size_t)k.pos, s);
            k.pos += (int)s.size();
            ch = true;
        } else if (e.ctrl && e.vk == 'C') {
            setClip(toCp(k.v));
            return;
        } else if (e.ctrl && e.vk == 'A') {
            k.fresh = true;
            return;
        } else if (e.shift && e.vk == VK_INSERT) {
            Ev p = e;
            p.shift = false;
            p.ctrl = true;
            p.vk = 'V';
            inputKey(k, p);
            return;
        } else if (e.ctrl && e.vk == VK_INSERT) {
            setClip(toCp(k.v));
            return;
        } else
            switch (e.vk) {
            case VK_LEFT: k.pos = std::max(0, k.pos - 1); break;
            case VK_RIGHT: k.pos = std::min(n, k.pos + 1); break;
            case VK_HOME: k.pos = 0; break;
            case VK_END: k.pos = n; break;
            case VK_BACK:
                if (k.fresh) {
                    k.v.clear();
                    k.pos = 0;
                } else if (k.pos > 0)
                    k.v.erase((size_t)--k.pos, 1);
                ch = true;
                break;
            case VK_DELETE:
                if (k.fresh) {
                    k.v.clear();
                    k.pos = 0;
                } else if (k.pos < n)
                    k.v.erase((size_t)k.pos, 1);
                ch = true;
                break;
            case VK_DOWN: move(1); return;
            case VK_UP: move(-1); return;
            default: return;
            }
        k.fresh = false;
        if (ch && onSel) onSel(-k.id);
    }
    void drag(const Ev& e, int& dx, int& dy) {
        int ox = e.x - dx, oy = e.y - dy;
        for (;;) {
            Ev m = getEvent();
            if (m.t == E::Up || m.t == E::Close) {
                if (m.t == E::Close) gQ.push_back(m);
                return;
            }
            if (m.t == E::Move) {
                dx = std::max(0, std::min(m.x - ox, W - 4));
                dy = std::max(1, std::min(m.y - oy, H - 3));
            }
        }
    }
    void draw(int dx, int dy) {
        gCurX = -1;
        shadow(dx, dy, w, h);
        fill(dx, dy, w, h, L' ', bg);
        Attr fr = (Attr)((bg & 0xF0) | 0x0F);
        frame(dx, dy, w, h, fr, true);
        wstring t = L" " + title + L" ";
        text(dx + (w - (int)t.size()) / 2, dy, t, fr);
        put(dx + 2, dy, L'[', fr);
        put(dx + 3, dy, 0x25A0, (Attr)((bg & 0xF0) | 0x0A));
        put(dx + 4, dy, L']', fr);
        for (size_t i = 0; i < c.size(); i++) {
            Ctl& k = c[i];
            int x = dx + k.x, y = dy + k.y;
            bool f = (int)i == focus;
            Attr hotA = (Attr)((bg & 0xF0) | (bg == 0x70 ? 0x04 : 0x0E));
            switch (k.t) {
            case Ctl::Label: {
                bool lit = i + 1 < c.size() && (int)i + 1 == focus && k.s.find(L'~') != wstring::npos;
                hotText(x, y, k.s, lit ? fr : bg, hotA);
                break;
            }
            case Ctl::Input: {
                int vis = k.w - 2;
                if (k.pos < k.off) k.off = k.pos;
                if (k.pos > k.off + vis) k.off = k.pos - vis;
                fill(x, y, k.w, 1, L' ', 0x1F);
                wstring s = k.v.substr((size_t)k.off, (size_t)vis);
                text(x + 1, y, s, f && k.fresh ? 0x2F : 0x1F);
                if (k.off > 0) put(x, y, 0x25C4, 0x1A);
                if ((int)k.v.size() > k.off + vis) put(x + k.w - 1, y, 0x25BA, 0x1A);
                if (f) {
                    gCurX = x + 1 + k.pos - k.off;
                    gCurY = y;
                    gCurBlock = false;
                }
                break;
            }
            case Ctl::Check:
            case Ctl::Radio: {
                Attr a = f ? 0x3F : 0x30;
                fill(x, y, k.w, 1, L' ', a);
                text(x, y, k.t == Ctl::Check ? (k.on ? L"[X]" : L"[ ]") : (k.on ? L"(\x2022)" : L"( )"), a);
                hotText(x + 4, y, k.s, a, 0x3E);
                break;
            }
            case Ctl::List: {
                fill(x, y, k.w, k.h, L' ', 0x30);
                int n = (int)k.items.size();
                for (int r = 0; r < k.h && k.top + r < n; r++) {
                    int q = k.top + r;
                    Attr a = q == k.sel ? (f ? 0x2F : 0x3E) : 0x30;
                    if (q == k.sel) fill(x, y + r, k.w - 1, 1, L' ', a);
                    text(x + 1, y + r, k.items[(size_t)q].substr(0, (size_t)std::max(0, k.w - 3)), a);
                }
                fill(x + k.w - 1, y, 1, k.h, 0x2592, 0x31);
                put(x + k.w - 1, y, 0x25B2, 0x31);
                put(x + k.w - 1, y + k.h - 1, 0x25BC, 0x31);
                if (k.h > 3) put(x + k.w - 1, y + 1 + (n > 1 ? k.sel * (k.h - 3) / (n - 1) : 0), 0x25A0, 0x31);
                break;
            }
            case Ctl::Button: {
                Attr a = f ? 0x2F : k.id == def ? 0x2B : 0x20;
                fill(x, y, k.w, 1, L' ', a);
                hotText(x + (k.w - hotLen(k.s)) / 2, y, k.s, a, 0x2E);
                Attr sh = (Attr)(bg & 0xF0);
                put(x + k.w, y, 0x2584, sh);
                for (int q = 1; q <= k.w; q++) put(x + q, y + 1, 0x2580, sh);
                break;
            }
            }
        }
    }
};
static vector<wstring> wrap(const wstring& s, size_t w) {
    vector<wstring> r;
    size_t a = 0;
    while (a <= s.size()) {
        size_t nl = s.find(L'\n', a);
        if (nl == wstring::npos) nl = s.size();
        wstring l = s.substr(a, nl - a);
        while (l.size() > w) {
            size_t k = l.rfind(L' ', w);
            if (k == wstring::npos || k == 0) k = w;
            r.push_back(l.substr(0, k));
            l = l.substr(k + (k < l.size() && l[k] == L' ' ? 1 : 0));
        }
        r.push_back(l);
        a = nl + 1;
    }
    return r;
}
static int message(const wstring& title, const wstring& s, bool yesNo = false, bool error = false, bool cancel = true) {
    auto l = wrap(s, (size_t)std::min(60, W - 10));
    size_t m = title.size() + 12;
    for (auto& q : l) m = std::max(m, q.size());
    int w = std::max((int)m + 6, yesNo ? (cancel ? 42 : 30) : 24), h = (int)l.size() + 6;
    Dialog d(title, w, h);
    if (error) d.bg = 0x4F;
    for (size_t i = 0; i < l.size(); i++) d.label(3, 2 + (int)i, plain(l[i]));
    if (yesNo) {
        d.def = idYes;
        int n = cancel ? 3 : 2, x = (w - n * 12 + 2) / 2;
        d.button(x, h - 3, L"~Y~es", idYes);
        d.button(x + 12, h - 3, L"~N~o", idNo);
        if (cancel) d.button(x + 24, h - 3, L"Cancel", idCancel);
    } else
        d.button((w - 10) / 2, h - 3, L"~O~K", idOK);
    return d.exec();
}
static bool ask(const wstring& title, const wstring& label, wstring& v, int w = 50) {
    Dialog d(title, std::min(w + 6, W - 2), 8);
    d.input(3, 3, d.w - 6, label, v, 10);
    d.button(d.w / 2 - 12, 5, L"O~K~", idOK);
    d.button(d.w / 2 + 2, 5, L"Cancel", idCancel);
    if (d.exec() != idOK) return false;
    v = trim(d.get(10).v);
    return true;
}
// --------------------------------------------------------------------- help --
struct Topic {
    const char* name;
    const char* syntax;
    const char* text;
};
static const Topic kTopics[] = {
    {"ACCEPT", "ACCEPT item [FROM DATE [YYYYMMDD] | DAY | TIME | DAY-OF-WEEK | COMMAND-LINE]",
     "Reads a line from the keyboard, or the date, time or command line. ACCEPT screen-name runs a form. ACCEPT item LINE n "
     "COLUMN m WITH attributes reads one field anywhere on the screen."},
    {"ADD", "ADD a b TO c [ROUNDED] [ON SIZE ERROR ...] [END-ADD]    ADD a b GIVING c",
     "ADD CORRESPONDING group1 TO group2 adds the items with the same names. On a size error the result keeps its old value."},
    {"ALLOCATE", "ALLOCATE n CHARACTERS [INITIALIZED] RETURNING pointer    ALLOCATE based-item",
     "Gets memory while the program runs. FREE gives it back. The memory starts out as binary zeros; INITIALIZED sets a based "
     "item to zeros and spaces."},
    {"ALTER", "ALTER paragraph-1 TO PROCEED TO paragraph-2",
     "Changes where the GO TO in paragraph-1 goes. Only for keeping old programs alive."},
    {"CALL", "CALL \"NAME\" USING a b [BY CONTENT c] [BY VALUE d] [ON EXCEPTION ...]",
     "NAME can be in the same source, or in NAME.CBL beside the program or in Options | Directories; COB64 compiles it in. F12 "
     "on the name opens it. CALL also takes an item holding the name, or a PROCEDURE-POINTER."},
    {"CANCEL", "CANCEL \"NAME\"", "The next CALL finds the program's WORKING-STORAGE as it was at the start."},
    {"CLASS", "SPECIAL-NAMES. CLASS name IS \"A\" THRU \"F\" \"x\"",
     "Then IF item IS name tests that every character is one of these."},
    {"CLOSE", "CLOSE file ...", "Writes out what is buffered. Files still open at STOP RUN are closed for you."},
    {"COLUMN", "COLUMN n    COLUMN PLUS n",
     "In the SCREEN and REPORT sections: the column of an item. COL is the same. In fixed-format source, columns 1-6 are a "
     "sequence number, 7 is the indicator, 8-11 area A, 12-72 area B."},
    {"COMP", "USAGE COMP  (BINARY, COMP-4)",
     "A binary number of 2, 4 or 8 bytes for up to 4, 9 or 18 digits. Values are cut to the digits of the picture. COMP-5 uses "
     "the full binary range."},
    {"COMP-1", "COMP-1    COMP-2", "Floating point, 4 and 8 bytes. They have no picture."},
    {"COMP-3", "USAGE COMP-3  (PACKED-DECIMAL)", "Two digits in each byte and the sign in the last half byte."},
    {"COMPUTE", "COMPUTE a [ROUNDED] b = expression [ON SIZE ERROR ...] [END-COMPUTE]",
     "Operators: + - * / and ** for powers. Put spaces around the minus sign, because it can be part of a name."},
    {"CONTINUE", "CONTINUE", "Does nothing. Useful where a statement is needed."},
    {"COPY", "COPY \"FILE.CPY\" [REPLACING ==:TAG:== BY ==CUST==].",
     "Includes a file. It is looked for beside the program and in Options | Directories. REPLACING LEADING | TRAILING changes "
     "parts of names. F12 on the name opens the file."},
    {"CRT STATUS", "SPECIAL-NAMES. CRT STATUS IS item",
     "After ACCEPT of a screen: 0 Enter, 1001 F1 to 1024, 2001 PgUp, 2002 PgDn, 2005 Esc. The item is PIC 9(4)."},
    {"DECLARATIVES", "DECLARATIVES. name SECTION. USE AFTER ERROR PROCEDURE ON file. ... END DECLARATIVES.",
     "Code that runs when a file operation fails, or BEFORE REPORTING a report group."},
    {"DELETE", "DELETE file [INVALID KEY ...] [END-DELETE]",
     "Removes a record of a relative or indexed file: the one read last (ACCESS SEQUENTIAL) or the one whose key is set."},
    {"DISPLAY", "DISPLAY a b \"text\" [WITH NO ADVANCING]",
     "Shows values. DISPLAY screen-name shows a form. DISPLAY a LINE n COLUMN m WITH HIGHLIGHT shows a value at a position."},
    {"DIVIDE", "DIVIDE a INTO b    DIVIDE a BY b GIVING c [REMAINDER d]",
     "Dividing by zero is a size error: the result keeps its old value."},
    {"EVALUATE", "EVALUATE item [ALSO item] WHEN value [THRU value] statements WHEN OTHER statements END-EVALUATE",
     "EVALUATE TRUE with conditions after WHEN replaces a chain of IFs. WHENs without statements share those of the next one. "
     "ANY matches everything."},
    {"EXIT", "EXIT    EXIT PROGRAM    EXIT PERFORM [CYCLE]    EXIT PARAGRAPH    EXIT SECTION",
     "EXIT alone does nothing; it gives PERFORM THRU a place to end. EXIT PERFORM leaves an inline loop, CYCLE goes on with the "
     "next round."},
    {"EXTERNAL", "01 name EXTERNAL.", "One item shared by all programs that describe it under the same name."},
    {"FD", "FD file [RECORD CONTAINS n] [REPORT IS name]. 01 record ...",
     "Describes the record of a file named in SELECT. Several 01 records share the same memory."},
    {"FILE STATUS", "FILE STATUS IS item",
     "Two characters set by every file operation. 00 fine, 02 duplicate key, 10 end of file, 22 duplicate key refused, 23 not "
     "found, 35 no such file, 37 access denied, 39 other record or keys, 41 already open, 42 not open, 46 read past the end, 47 "
     "48 49 wrong open mode."},
    {"FUNCTION", "FUNCTION name(arguments)",
     "Numbers: ABS ACOS ASIN ATAN COS EXP FACTORIAL INTEGER INTEGER-PART LOG LOG10 MOD REM SIN SQRT TAN RANDOM PI E. Lists: MAX "
     "MIN SUM MEAN MEDIAN RANGE ORD-MAX ORD-MIN; SUM(T(ALL)) takes a whole table. Text: LENGTH TRIM UPPER-CASE LOWER-CASE "
     "REVERSE CONCATENATE CHAR ORD NUMVAL NUMVAL-C. Dates: CURRENT-DATE INTEGER-OF-DATE DATE-OF-INTEGER INTEGER-OF-DAY "
     "DAY-OF-INTEGER."},
    {"GENERATE", "GENERATE detail-group    GENERATE report-name",
     "Prints a detail line of a report, with any page and control headings and footings that are due. With the report's name "
     "only the totals are kept."},
    {"GLOBAL", "01 name GLOBAL.", "Makes an item or file visible in nested programs."},
    {"GO TO", "GO TO paragraph    GO TO p1 p2 p3 DEPENDING ON n",
     "Jumps. With DEPENDING ON, n picks the paragraph; if it is out of range the next statement runs."},
    {"GOBACK", "GOBACK", "Returns from a called program; ends the main program."},
    {"IF", "IF condition [THEN] statements [ELSE statements] END-IF",
     "Conditions: = < > <= >= <> or words, AND OR NOT, IS NUMERIC, IS ALPHABETIC, IS ZERO, IS NEGATIVE, level 88 names. IF A = 1 "
     "OR 2 OR 3 is allowed. A period ends every open IF."},
    {"INDEXED", "ORGANIZATION IS INDEXED  RECORD KEY IS item [ALTERNATE RECORD KEY IS item [WITH DUPLICATES]]",
     "An ISAM file: NAME.DAT holds the records and NAME.IDX the index, which is rebuilt if it is missing or the program was "
     "killed. ACCESS MODE is SEQUENTIAL, RANDOM or DYNAMIC."},
    {"INITIALIZE", "INITIALIZE item [REPLACING NUMERIC DATA BY value]",
     "Sets numbers to zero and text to spaces, item by item. FILLER is left alone."},
    {"INITIATE", "INITIATE report-name", "Starts a report: counters and sums go to zero. The file must be open."},
    {"INSPECT",
     "INSPECT item TALLYING n FOR ALL \"x\"    INSPECT item REPLACING ALL \"x\" BY \"y\"    INSPECT item CONVERTING \"abc\" TO "
     "\"ABC\"",
     "Counts or changes characters. Also LEADING, FIRST, TRAILING and CHARACTERS, each with BEFORE or AFTER INITIAL \"text\"."},
    {"JUSTIFIED", "JUSTIFIED RIGHT", "Text moved to the item is aligned to the right."},
    {"LEVEL 66", "66 name RENAMES first [THRU last].", "Another name for a run of items in the record above it."},
    {"LEVEL 77", "77 name PIC ...", "A single item that is not part of a group. 01 does the same."},
    {"LEVEL 78", "78 name VALUE literal.    01 name CONSTANT AS literal.", "A constant."},
    {"LEVEL 88", "88 name VALUE \"A\" \"B\" THRU \"F\" [WHEN SET TO FALSE IS \"N\"].",
     "A condition on the item above it: IF name, SET name TO TRUE."},
    {"LINAGE", "(not supported)", "Use a REPORT SECTION, or WRITE ... AFTER ADVANCING PAGE."},
    {"LINKAGE SECTION", "LINKAGE SECTION. 01 parameter ...",
     "Describes what the caller passes. Name the items in PROCEDURE DIVISION USING. SET ADDRESS OF item TO pointer places one "
     "anywhere in memory."},
    {"MERGE", "MERGE sort-file ON ASCENDING KEY k USING f1 f2 GIVING f3", "Like SORT, for files that are in order already."},
    {"MOVE", "MOVE a TO b c    MOVE CORRESPONDING group1 TO group2",
     "Converts to the picture of the target: numbers line up at the decimal point, text is cut or filled with spaces on the "
     "right. An edited number can be moved back to a number."},
    {"MULTIPLY", "MULTIPLY a BY b [ROUNDED]    MULTIPLY a BY b GIVING c", "The result goes to b, or to c."},
    {"OCCURS", "OCCURS n TIMES [INDEXED BY i]    OCCURS 1 TO n DEPENDING ON item",
     "A table. Refer to an element as NAME(3) or NAME(I, J + 1). Wrong subscripts stop the program with the line number, unless "
     "the checks are off in Options | Compiler."},
    {"OPEN", "OPEN INPUT f    OPEN OUTPUT f    OPEN I-O f    OPEN EXTEND f",
     "OUTPUT empties or creates the file, EXTEND adds to it, I-O allows REWRITE and DELETE."},
    {"PERFORM",
     "PERFORM para [THRU para] [n TIMES]    PERFORM [WITH TEST AFTER] UNTIL condition ... END-PERFORM    PERFORM VARYING i FROM "
     "a BY b UNTIL condition [AFTER j ...]",
     "Runs a paragraph, a range of paragraphs or the statements up to END-PERFORM. The condition is tested before each round "
     "unless TEST AFTER is given."},
    {"PICTURE", "PIC S9(5)V99    PIC X(20)    PIC $ZZ,ZZ9.99-",
     "9 digit, X any character, A letter, S sign, V decimal point (not stored), P scaling. For printing: Z and * replace leading "
     "zeros, $ + - float, comma . / B 0 are inserted, CR DB show a negative value."},
    {"POINTER", "USAGE POINTER",
     "Holds an address. SET p TO ADDRESS OF item, SET ADDRESS OF linkage-item TO p, SET p UP BY n, IF p = NULL."},
    {"READ", "READ file [NEXT | PREVIOUS] [INTO item] [KEY IS k] [AT END ...] [INVALID KEY ...] [NOT AT END ...] [END-READ]",
     "Reads the next record, or the one with the key that is set (ACCESS RANDOM, or DYNAMIC without NEXT)."},
    {"REDEFINES", "05 b REDEFINES a PIC ...", "Another description of the same memory."},
    {"REFERENCE MODIFICATION", "item(start:length)    item(start:)", "Part of an item. The first character is 1."},
    {"RELATIVE", "ORGANIZATION IS RELATIVE  RELATIVE KEY IS item",
     "Records are found by number. The key item must not be in the record."},
    {"RELEASE", "RELEASE sort-record [FROM item]", "In the INPUT PROCEDURE of a SORT: hands a record to the sort."},
    {"REPLACE", "REPLACE ==old== BY ==new== .    REPLACE OFF.", "Changes the source text that follows."},
    {"REPORT SECTION", "REPORT SECTION. RD name CONTROLS ARE ... PAGE LIMIT n LINES ... . 01 TYPE IS DETAIL ...",
     "Describes a printed report. Types: REPORT HEADING, PAGE HEADING, CONTROL HEADING, DETAIL, CONTROL FOOTING, PAGE FOOTING, "
     "REPORT FOOTING. Items have COLUMN, PIC and SOURCE, VALUE or SUM. File | New from template has an example."},
    {"RETURN", "RETURN sort-file AT END ... END-RETURN", "In the OUTPUT PROCEDURE of a SORT: gets the next sorted record."},
    {"RETURN-CODE", "MOVE n TO RETURN-CODE", "The exit code of the program. The IDE shows it when the program ends."},
    {"REWRITE", "REWRITE record [FROM item] [INVALID KEY ...]", "Replaces the record read last, or the one with the same key."},
    {"ROUNDED", "ADD a TO b ROUNDED", "Rounds the result instead of cutting it off. Halves go away from zero."},
    {"SCREEN SECTION", "SCREEN SECTION. 01 name. 05 LINE n COLUMN m VALUE \"text\". 05 LINE n COLUMN m PIC p USING item.",
     "A form. FROM shows an item, TO reads one, USING does both. Attributes: HIGHLIGHT LOWLIGHT REVERSE-VIDEO UNDERLINE BLINK "
     "SECURE AUTO REQUIRED FULL UPPER LOWER BELL, FOREGROUND-COLOR and BACKGROUND-COLOR 0 black 1 blue 2 green 3 cyan 4 red 5 "
     "magenta 6 yellow 7 white, BLANK SCREEN, BLANK LINE, ERASE EOL, ERASE EOS."},
    {"SEARCH",
     "SEARCH table [VARYING i] [AT END ...] WHEN condition statements END-SEARCH    SEARCH ALL table WHEN key(i) = value ...",
     "SEARCH starts at the current index, so SET it to 1 first. SEARCH ALL looks at the whole table."},
    {"SELECT",
     "SELECT [OPTIONAL] file ASSIGN TO \"NAME\" [ORGANIZATION IS LINE SEQUENTIAL | SEQUENTIAL | RELATIVE | INDEXED] [FILE STATUS "
     "IS item].",
     "Connects a file to a name on disk, given as a literal or an item. LINE SEQUENTIAL is an ordinary text file."},
    {"SET", "SET i TO 1    SET i UP BY 1    SET condition-name TO TRUE    SET pointer TO ADDRESS OF item",
     "For indexes, level 88 conditions and pointers."},
    {"SIGN", "SIGN IS LEADING | TRAILING [SEPARATE CHARACTER]",
     "Where the sign of a DISPLAY number goes. Without SEPARATE it is part of a digit."},
    {"SIZE ERROR", "ON SIZE ERROR statements NOT ON SIZE ERROR statements",
     "Runs when a result does not fit or a division by zero was tried. The target keeps its value. Without it, high digits are "
     "lost."},
    {"SORT", "SORT sort-file ON ASCENDING KEY k USING file GIVING file    SORT table ON ASCENDING KEY k",
     "INPUT PROCEDURE and OUTPUT PROCEDURE can take the place of USING and GIVING. The sort file needs an SD entry. Equal keys "
     "keep their order."},
    {"START", "START file KEY IS >= key [INVALID KEY ...]", "Sets the position for READ NEXT and READ PREVIOUS. Also = > < <=."},
    {"STOP", "STOP RUN    STOP \"message\"", "STOP RUN ends the program. STOP with a literal shows it and waits for Enter."},
    {"STRING", "STRING a DELIMITED BY SPACE b DELIMITED BY SIZE INTO c [WITH POINTER p] [ON OVERFLOW ...] END-STRING",
     "Joins text. The rest of the target is not cleared, so MOVE SPACES to it first."},
    {"SUBTRACT", "SUBTRACT a FROM b [ROUNDED]    SUBTRACT a FROM b GIVING c", "SUBTRACT CORRESPONDING works on groups."},
    {"SUPPRESS", "SUPPRESS PRINTING", "In a USE BEFORE REPORTING section: this group is not printed."},
    {"TERMINATE", "TERMINATE report-name", "Prints the last control footings, the page footing and the report footing."},
    {"UNSTRING",
     "UNSTRING a DELIMITED BY \",\" OR ALL SPACE INTO b [COUNT IN n] c [POINTER p] [TALLYING IN n] [ON OVERFLOW ...] "
     "END-UNSTRING",
     "Splits text into items."},
    {"USAGE", "USAGE IS DISPLAY | COMP | COMP-3 | COMP-5 | COMP-1 | COMP-2 | INDEX | POINTER",
     "How a number is stored. DISPLAY, one digit in each byte, is the default. On a group it holds for all its items."},
    {"VALUE", "VALUE literal", "The value at the start of the program. ALL \"x\" repeats a literal."},
    {"WORKING-STORAGE", "WORKING-STORAGE SECTION.", "Items that exist as long as the program does."},
    {"WRITE", "WRITE record [FROM item] [AFTER | BEFORE ADVANCING n LINES | PAGE] [INVALID KEY ...]",
     "Writes the record, not the file name."},
    {"ZERO", "ZERO SPACE HIGH-VALUES LOW-VALUES QUOTE ALL \"x\"",
     "Figurative constants: as long as the item they are used with."}};

static const char* const kContents =
    "\x01 COB64 IDE\n\n"
    "Write a program, press Ctrl+F9, and it is compiled by COB64 to 64-bit\nassembly, assembled and linked with the Microsoft "
    "tools, and run in a\nconsole window of its own. File | New from template gives you a start.\n\n"
    "\x01 Everyday keys\n\n"
    "  F2  save            F3  open             Alt+F9    compile\n"
    "  F5  zoom window     F6  next window      Ctrl+F9   run\n"
    "  F8  next error      F11 outline          F12       go to definition\n"
    "  F10 menu            Alt+F3 close window  Shift+F9  view assembly\n"
    "  Ctrl+F1  help on the word at the cursor\n\n"
    "\x01 Fixed and free format\n\n"
    "The IDE looks at the source to tell which one it is, as COB64 does. In\nfixed format the line at column 73 marks the end of "
    "the code: what is to\nthe right of it is grey because the compiler ignores it. Tab goes to\ncolumn 8 first, then to 12, 16 "
    "and so on.\n\n"
    "\x01 Errors\n\n"
    "A compile error puts the cursor on the mistake, also in a copy file or a\ncalled program. F8 goes to the next error. If a "
    "running program stops with\na run-time error, the cursor goes to the line that caused it.\n\n"
    "\x01 Copy files and called programs\n\n"
    "When the active window holds a copy file or a called program, the IDE\ncompiles the program you compiled last. To fix which "
    "program that is, use\nCompile | Primary file.\n\n"
    "\x01 View assembly\n\n"
    "Shift+F9 shows the assembly for the COBOL line at the cursor. It does not\nneed the Microsoft tools. The .ASM file is not "
    "kept, unless you ask for\nthat in Options | Compiler.\n\n"
    "\x01 More\n\n"
    "Help | Keyboard lists every key. Help | Index covers the language.\n";
static const char* const kKeysText = "\x01 Program\n\n"
                                     "  Ctrl+F9     Run                     Ctrl+F2     Stop the program\n"
                                     "  Alt+F9      Compile                 F9          Make (if changed)\n"
                                     "  Shift+F9    View assembly           Alt+F5      User screen\n"
                                     "  F8          Next error              Shift+F8    Previous error\n\n"
                                     "\x01 Files and windows\n\n"
                                     "  F2          Save                    F3          Open\n"
                                     "  F5          Zoom                    Ctrl+F5     Size/Move (arrows)\n"
                                     "  F6          Next window             Shift+F6    Previous window\n"
                                     "  Alt+F3      Close                   Alt+1..9    Go to window\n"
                                     "  Alt+0       Window list             Alt+X       Exit\n\n"
                                     "\x01 Moving and marking\n\n"
                                     "  Arrows, Home, End, PgUp, PgDn       Shift marks text\n"
                                     "  Ctrl+Left/Right  by word            Ctrl+Home/End    window top/bottom\n"
                                     "  Ctrl+PgUp/PgDn   file start/end     Ctrl+Up/Down     scroll\n"
                                     "  F11              outline            F12              go to definition\n"
                                     "  Ctrl+G           go to line         Ctrl+Q [         matching bracket\n"
                                     "  Ctrl+K 0..9      set a marker       Ctrl+Q 0..9      go to it\n\n"
                                     "\x01 Editing\n\n"
                                     "  Ctrl+Y      Delete line             Ctrl+T      Delete word\n"
                                     "  Ctrl+Q Y    Delete to end of line   Ctrl+N      Insert line\n"
                                     "  Ins         Insert/overwrite        Alt+BkSp    Undo (Ctrl+Z)\n"
                                     "  Ctrl+X C V  Cut, copy, paste        Tab / Shift+Tab  indent a block\n"
                                     "  Ctrl+/      Comment lines out or in\n"
                                     "  Ctrl+K B, Ctrl+K K   mark from B to K\n"
                                     "  Ctrl+K Y    Delete marked text      Ctrl+K H    Hide the marking\n"
                                     "  Ctrl+K S    Save\n\n"
                                     "\x01 Searching\n\n"
                                     "  Ctrl+F or Ctrl+Q F   Find           Ctrl+H or Ctrl+Q A   Replace\n"
                                     "  Ctrl+L               Again\n\n"
                                     "Options | Environment has 'WordStar keys', which gives Ctrl+E S D X,\nCtrl+A F, Ctrl+R C, "
                                     "Ctrl+W Z and Ctrl+V their WordStar meanings.\n";
static const char* runErrText(int c) {
    switch (c) {
    case 202: return "Stack overflow";
    case 203: return "Out of memory";
    case 216: return "Memory access error, such as a parameter that was not passed";
    }
    return "Run-time error";
}
static void showHelp(const wstring& title, const string& body) {
    Win* w = nullptr;
    for (auto& q : wins)
        if (q->kind == Kind::Help) w = q.get();
    if (w)
        raise(w);
    else
        w = newWin(Kind::Help, title);
    w->title = L"Help: " + title;
    w->d.setText(body);
    w->cur = w->anc = Pos();
    w->sel = false;
    w->top = w->left = 0;
}
static void showTopic(const Topic& t) {
    string b = string("\x01 ") + t.name + "\n\n", sy = t.syntax;
    size_t a = 0;
    while (a <= sy.size()) {
        size_t e = sy.find("    ", a);
        if (e == string::npos) e = sy.size();
        bool first = true;
        for (const wstring& l : wrap(widen(sy.substr(a, e - a)), 68)) {
            b += (first ? "  " : "      ") + narrow(l) + "\n";
            first = false;
        }
        a = e + 4;
    }
    b += "\n";
    for (const wstring& l : wrap(widen(t.text), 70)) b += narrow(l) + "\n";
    showHelp(widen(t.name), b);
}
static bool topicFor(const string& word) {
    string q = lowerA(word);
    if (q.empty()) return false;
    static const std::map<string, string> same = {{"pic", "picture"},
                                                  {"88", "level 88"},
                                                  {"66", "level 66"},
                                                  {"77", "level 77"},
                                                  {"78", "level 78"},
                                                  {"binary", "comp"},
                                                  {"comp-4", "comp"},
                                                  {"comp-5", "comp"},
                                                  {"packed-decimal", "comp-3"},
                                                  {"comp-2", "comp-1"},
                                                  {"computational", "comp"},
                                                  {"computational-3", "comp-3"},
                                                  {"else", "if"},
                                                  {"then", "if"},
                                                  {"when", "evaluate"},
                                                  {"also", "evaluate"},
                                                  {"go", "go to"},
                                                  {"until", "perform"},
                                                  {"varying", "perform"},
                                                  {"times", "perform"},
                                                  {"crt", "crt status"},
                                                  {"screen", "screen section"},
                                                  {"report", "report section"},
                                                  {"rd", "report section"},
                                                  {"linkage", "linkage section"},
                                                  {"status", "file status"},
                                                  {"zeros", "zero"},
                                                  {"zeroes", "zero"},
                                                  {"spaces", "zero"},
                                                  {"space", "zero"},
                                                  {"high-values", "zero"},
                                                  {"low-values", "zero"},
                                                  {"quote", "zero"},
                                                  {"col", "column"},
                                                  {"sd", "sort"},
                                                  {"replacing", "copy"},
                                                  {"corresponding", "move"},
                                                  {"corr", "move"},
                                                  {"tallying", "inspect"},
                                                  {"converting", "inspect"},
                                                  {"delimited", "string"},
                                                  {"ascending", "sort"},
                                                  {"descending", "sort"},
                                                  {"size", "size error"},
                                                  {"free", "allocate"},
                                                  {"based", "allocate"},
                                                  {"address", "pointer"},
                                                  {"procedure-pointer", "pointer"},
                                                  {"renames", "level 66"},
                                                  {"constant", "level 78"},
                                                  {"just", "justified"},
                                                  {"depending", "occurs"},
                                                  {"using", "call"},
                                                  {"organization", "select"},
                                                  {"assign", "select"},
                                                  {"alternate", "indexed"},
                                                  {"key", "indexed"},
                                                  {"access", "indexed"},
                                                  {"source", "report section"},
                                                  {"sum", "report section"},
                                                  {"foreground-color", "screen section"},
                                                  {"background-color", "screen section"},
                                                  {"use", "declaratives"},
                                                  {"invalid", "read"}};
    for (const char* f : {"abs",
                          "acos",
                          "asin",
                          "atan",
                          "cos",
                          "exp",
                          "factorial",
                          "integer",
                          "integer-part",
                          "log",
                          "log10",
                          "mod",
                          "rem",
                          "sin",
                          "sqrt",
                          "tan",
                          "random",
                          "pi",
                          "max",
                          "min",
                          "mean",
                          "median",
                          "range",
                          "ord-max",
                          "ord-min",
                          "length",
                          "trim",
                          "upper-case",
                          "lower-case",
                          "reverse",
                          "concatenate",
                          "char",
                          "ord",
                          "numval",
                          "numval-c",
                          "current-date",
                          "integer-of-date",
                          "date-of-integer",
                          "integer-of-day",
                          "day-of-integer"})
        if (q == f) return topicFor("function");
    if (q.compare(0, 4, "end-") == 0) q.erase(0, 4);
    auto s = same.find(q);
    if (s != same.end()) q = s->second;
    for (const Topic& t : kTopics)
        if (lowerA(t.name) == q) {
            showTopic(t);
            return true;
        }
    return false;
}
static void helpIndex() {
    Dialog d(L"Help index", 44, 22);
    d.input(3, 3, 38, L"~S~earch for", L"", 10);
    Ctl& l = d.add(Ctl::List, 3, 5, 38, 12, L"", 11);
    vector<const Topic*> ts;
    for (const Topic& t : kTopics) ts.push_back(&t);
    std::sort(ts.begin(), ts.end(), [](const Topic* a, const Topic* b) { return _stricmp(a->name, b->name) < 0; });
    for (const Topic* t : ts) l.items.push_back(widen(t->name));
    d.onSel = [&](int id) {
        if (id != -10) return;
        string q = lowerA(toCp(d.get(10).v));
        Ctl& k = d.get(11);
        for (size_t i = 0; i < ts.size(); i++)
            if (lowerA(ts[i]->name).compare(0, q.size(), q) == 0) {
                k.sel = (int)i;
                k.top = std::max(0, std::min(k.sel - 2, (int)ts.size() - k.h));
                break;
            }
    };
    d.button(10, 19, L"O~K~", idOK);
    d.button(24, 19, L"Cancel", idCancel);
    if (d.exec() == idOK) showTopic(*ts[(size_t)d.get(11).sel]);
}

// ------------------------------------------------- finding the build tools --
static wstring gExe; // this program
static std::mutex gEnvLock;
static wstring gEnv;
static bool gEnvDone = false, gEnvOK = false;
static std::thread gEnvThread;
static bool onPath(const wchar_t* n) {
    wchar_t b[1024];
    return SearchPathW(nullptr, n, nullptr, 1024, b, nullptr) > 0;
}
static wstring quote(const wstring& s) { return L"\"" + s + L"\""; }

// Run a command without a window and collect its output. on() sees the output as it arrives.
static bool capture(const wstring& cmd, const wstring& dir, const wchar_t* env, HANDLE job, string& out, DWORD& code,
                    const std::function<void(const string&)>& on = nullptr) {
    static std::mutex one;
    std::unique_lock<std::mutex> g(one); // so two children never inherit each other's pipe
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE r, w;
    if (!CreatePipe(&r, &w, &sa, 0)) return false;
    SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = w;
    si.hStdInput = nul;
    PROCESS_INFORMATION pi{};
    vector<wchar_t> c(cmd.begin(), cmd.end());
    c.push_back(0);
    BOOL ok = CreateProcessW(nullptr, c.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, (void*)env,
                             dir.empty() ? nullptr : dir.c_str(), &si, &pi);
    CloseHandle(w);
    CloseHandle(nul);
    g.unlock();
    if (!ok) {
        CloseHandle(r);
        return false;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    char b[4096];
    DWORD n;
    while (ReadFile(r, b, sizeof b, &n, nullptr) && n) {
        out.append(b, n);
        if (on) on(out);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(r);
    return true;
}
static wstring envVar(const wchar_t* n) {
    DWORD k = GetEnvironmentVariableW(n, nullptr, 0);
    if (!k) return L"";
    wstring s(k, 0);
    s.resize(GetEnvironmentVariableW(n, &s[0], k));
    return s;
}
static void loadTools(wstring bat) { // runs in the background at start-up
    bool ok = false;
    wstring env;
    if (bat.empty() && onPath(L"ml64.exe") && onPath(L"link.exe") && !envVar(L"LIB").empty())
        ok = true; // already in a tools prompt
    else {
        if (bat.empty())
            for (const wchar_t* v : {L"ProgramFiles(x86)", L"ProgramFiles"}) {
                wstring vw = envVar(v) + L"\\Microsoft Visual Studio\\Installer\\vswhere.exe";
                if (!bat.empty() || !fileExists(vw)) continue;
                string out;
                DWORD code = 0;
                capture(quote(vw) + L" -latest -prerelease -products * -requires "
                                    L"Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath -utf8",
                        L"", nullptr, nullptr, out, code);
                wstring p = trim(widen(out.substr(0, out.find('\n')), CP_UTF8));
                if (!p.empty()) bat = p + L"\\VC\\Auxiliary\\Build\\vcvars64.bat";
            }
        if (fileExists(bat)) {
            string out;
            DWORD code = 0;
            wstring sys = envVar(L"ComSpec");
            if (sys.empty()) sys = L"cmd.exe";
            capture(quote(sys) + L" /u /s /c \"call " + quote(bat) + L" >nul 2>&1 && set\"", L"", nullptr, nullptr, out, code);
            wstring all((const wchar_t*)out.data(), out.size() / 2);
            size_t a = 0;
            wstring path;
            while (a < all.size()) {
                size_t b = all.find(L'\n', a);
                if (b == wstring::npos) b = all.size();
                wstring l = all.substr(a, b - a);
                a = b + 1;
                while (!l.empty() && (l.back() == L'\r' || l.back() == L'\n')) l.pop_back();
                if (l.find(L'=', 1) == wstring::npos) continue;
                if (_wcsnicmp(l.c_str(), L"PATH=", 5) == 0) path = l.substr(5);
                env += l;
                env += L'\0';
            }
            env += L'\0';
            wchar_t t[1024];
            ok = !path.empty() && SearchPathW(path.c_str(), L"ml64.exe", nullptr, 1024, t, nullptr) > 0;
        }
    }
    std::lock_guard<std::mutex> g(gEnvLock);
    gEnv = ok ? env : L"";
    gEnvOK = ok;
    gEnvDone = true;
}
static void startToolSearch() {
    if (gEnvThread.joinable()) gEnvThread.join();
    gEnvDone = false;
    gEnvThread = std::thread(loadTools, cfg.vcvars);
}
static wstring findCompiler() {
    if (!cfg.compiler.empty()) return fileExists(cfg.compiler) ? cfg.compiler : L"";
    wstring p = dirOf(gExe) + L"COB64.exe";
    if (fileExists(p)) return p;
    wchar_t b[1024];
    return SearchPathW(nullptr, L"COB64.exe", nullptr, 1024, b, nullptr) ? wstring(b) : L"";
}

// ------------------------------------------------------------------- files --
static wstring gDir;
static Lang langOf(const wstring& x) {
    return x == L".ASM"                                                                     ? Lang::Asm
           : x == L".CBL" || x == L".COB" || x == L".CPY" || x == L".COBOL" || x == L".CBK" ? Lang::Cob
                                                                                            : Lang::Plain;
}
static const wchar_t* const kSources = L"*.CBL;*.COB;*.CPY";
static void addRecent(const wstring& p) {
    auto& r = cfg.recent;
    r.erase(std::remove_if(r.begin(), r.end(), [&](const wstring& q) { return samePath(p, q); }), r.end());
    r.insert(r.begin(), p);
    if (r.size() > 6) r.resize(6);
    buildMenus();
}
static Win* findWin(const wstring& path) {
    for (auto& w : wins)
        if (w->kind != Kind::Help && w->kind != Kind::Output && !w->d.path.empty() && samePath(w->d.path, path)) return w.get();
    return nullptr;
}
static bool untouched(Win* w) {
    return w && w->kind == Kind::Edit && w->d.path.empty() && !w->d.mod && w->d.lines() == 1 && w->d.ln[0].empty();
}
static void dropWin(Win* w) {
    for (size_t i = 0; i < wins.size(); i++)
        if (wins[i].get() == w) {
            wins.erase(wins.begin() + (long)i);
            return;
        }
}
static wstring noName() {
    for (int i = 0;; i++) {
        wchar_t b[20];
        swprintf(b, 20, L"NONAME%02d.CBL", i);
        bool used = false;
        for (auto& w : wins)
            if (w->title == b) used = true;
        if (!used) return b;
    }
}
static Win* openFile(const wstring& path0, bool quiet = false) {
    wstring path = fullPath(path0);
    if (dirExists(path)) {
        gDir = path;
        if (gDir.back() != L'\\') gDir += L'\\';
        return nullptr;
    }
    if (Win* w = findWin(path)) {
        raise(w);
        return w;
    }
    Doc d;
    wstring x = extOf(path);
    d.lang = langOf(x);
    WIN32_FIND_DATAW fd;
    HANDLE fh = FindFirstFileW(path.c_str(), &fd); // the name as it is on disk
    if (fh != INVALID_HANDLE_VALUE) {
        FindClose(fh);
        path = dirOf(path) + fd.cFileName;
    }
    if (fileExists(path)) {
        if (!d.load(path)) {
            if (!quiet) message(L"Error", L"Cannot read " + path, false, true);
            return nullptr;
        }
    } else {
        if (quiet) return nullptr;
        d.path = path;
    } // a new file
    if (untouched(active())) dropWin(active());
    Win* w = newWin(Kind::Edit, nameOf(path));
    w->d = std::move(d);
    addRecent(path);
    gDir = dirOf(path);
    return w;
}
static bool fileDialog(const wstring& title, const wstring& btn, const wstring& start, wstring& result) {
    Dialog d(title, 62, 20);
    wstring dir = gDir, mask = kSources;
    d.input(3, 3, 42, L"~N~ame", start, 10);
    d.label(3, 5, L"~F~iles");
    d.add(Ctl::List, 3, 6, 42, 10, L"", 11);
    d.add(Ctl::Label, 3, 17, 56, 1, L"");
    size_t pathLbl = d.c.size() - 1;
    d.button(48, 3, btn, idOK);
    d.button(48, 6, L"Cancel", idCancel);
    auto fillList = [&] {
        Ctl& l = d.get(11);
        l.items.clear();
        l.sel = l.top = 0;
        vector<wstring> ds;
        WIN32_FIND_DATAW f;
        HANDLE h;
        for (size_t a = 0; a < mask.size();) {
            size_t b = mask.find(L';', a);
            if (b == wstring::npos) b = mask.size();
            wstring m1 = mask.substr(a, b - a);
            a = b + 1;
            if (m1.empty()) continue;
            if ((h = FindFirstFileW((dir + m1).c_str(), &f)) != INVALID_HANDLE_VALUE) {
                do
                    if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                        std::find(l.items.begin(), l.items.end(), wstring(f.cFileName)) == l.items.end())
                        l.items.push_back(f.cFileName);
                while (FindNextFileW(h, &f));
                FindClose(h);
            }
        }
        if ((h = FindFirstFileW((dir + L"*").c_str(), &f)) != INVALID_HANDLE_VALUE) {
            do
                if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && wcscmp(f.cFileName, L".") &&
                    !(f.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))
                    ds.push_back(wstring(f.cFileName) + L"\\");
            while (FindNextFileW(h, &f));
            FindClose(h);
        }
        auto less = [](const wstring& a, const wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; };
        std::sort(l.items.begin(), l.items.end(), less);
        std::sort(ds.begin(), ds.end(), less);
        l.items.insert(l.items.end(), ds.begin(), ds.end());
        DWORD m = GetLogicalDrives();
        for (int i = 0; i < 26; i++)
            if (m & (1u << i)) l.items.push_back(wstring(1, (wchar_t)(L'A' + i)) + L":\\");
        wstring p = dir + mask;
        if (p.size() > 56) p = L"..." + p.substr(p.size() - 53);
        d.c[pathLbl].s = plain(p);
    };
    fillList();
    d.onSel = [&](int id) {
        if (id != 11) return;
        Ctl &l = d.get(11), &n = d.get(10);
        n.v = l.items[(size_t)l.sel];
        if (n.v.back() == L'\\') n.v += mask;
        n.pos = (int)n.v.size();
        n.off = 0;
    };
    d.onCmd = [&](int id) -> int {
        if (id != idOK) return id;
        wstring n = trim(d.get(10).v);
        if (n.size() > 1 && n.front() == L'"' && n.back() == L'"') n = n.substr(1, n.size() - 2);
        if (n.empty()) return 0;
        wstring p = n.size() > 1 && (n[1] == L':' || n[0] == L'\\') ? n : dir + n;
        bool wild = nameOf(p).find_first_of(L"*?") != wstring::npos;
        if (wild) {
            wstring q = fullPath(dirOf(p));
            if (!dirExists(q)) {
                message(L"Error", L"Directory not found.", false, true);
                return 0;
            }
            mask = nameOf(p);
            dir = q;
        } else {
            p = fullPath(p);
            if (dirExists(p)) {
                dir = p;
                wild = true;
            }
        }
        if (wild) {
            if (dir.back() != L'\\') dir += L'\\';
            fillList();
            Ctl& k = d.get(10);
            k.v = mask;
            k.pos = (int)k.v.size();
            k.fresh = true;
            return 0;
        }
        if (!dirExists(dirOf(p))) {
            message(L"Error", L"Directory not found.", false, true);
            return 0;
        }
        if (extOf(p).empty()) {
            if (nameOf(p).back() == L'.')
                p.pop_back();
            else
                p += L".CBL";
        }
        result = p;
        return idOK;
    };
    return d.exec() == idOK;
}
static bool saveAs(Win* w) {
    wstring p;
    if (!fileDialog(L"Save file as", L"~O~K", w->title, p)) return false;
    if (fileExists(p) && !samePath(p, w->d.path) &&
        message(L"Warning", nameOf(p) + L" already exists. Replace it?", true, false, false) != idYes)
        return false;
    if (Win* o = findWin(p))
        if (o != w) {
            message(L"Error", L"That file is open in another window.", false, true);
            return false;
        }
    wstring old = w->d.path;
    w->d.path = p;
    if (!w->d.save()) {
        w->d.path = old;
        message(L"Error", L"Cannot write " + p, false, true);
        return false;
    }
    w->title = nameOf(p);
    wstring x = extOf(p);
    w->d.lang = langOf(x);
    w->d.newLang();
    w->d.restate(0);
    addRecent(p);
    gDir = dirOf(p);
    return true;
}
static bool saveWin(Win* w) {
    if (!w || w->kind != Kind::Edit) return false;
    if (w->d.path.empty()) return saveAs(w);
    if (!w->d.save()) {
        message(L"Error", L"Cannot write " + w->d.path, false, true);
        return false;
    }
    return true;
}
static bool closeWin(Win* w) {
    if (w->kind == Kind::Edit && w->d.mod) {
        raise(w);
        int r = message(L"Information", w->title + L" has been modified. Save?", true);
        if (r == idCancel || (r == idYes && !saveWin(w))) return false;
    }
    dropWin(w);
    return true;
}
// ------------------------------------------------------ outline, definitions --
struct Place {
    int line, col;
    string s;
    int depth;
};
static bool nameStarts(Lang g, const string& s, size_t c) {
    if (g == Lang::Free) return true;
    vector<int> v = columns(s);
    return v[c] < 11;
} // area A
static vector<Place> outline(const Doc& d) {
    vector<Place> r;
    bool proc = false, sect = false;
    for (int i = 0; i < d.lines(); i++) {
        const string& s = d.ln[(size_t)i];
        vector<Tk> t = tokens(d.lang, s);
        if (t.empty()) continue;
        string a = t[0].s, b = t.size() > 1 ? t[1].s : "";
        int c = (int)t[0].c;
        if (b == "DIVISION") {
            proc = a == "PROCEDURE";
            sect = false;
            r.push_back({i, c, a + " DIVISION", 0});
            continue;
        }
        if (a == "PROGRAM-ID") {
            size_t k = b == "." ? 2 : 1;
            string n = t.size() > k ? t[k].s : "";
            if (!n.empty() && !isWord(n[0])) n.erase(0, 1);
            r.push_back({i, c, "PROGRAM-ID " + n, 0});
            proc = false;
            continue;
        }
        if (b == "SECTION") {
            sect = true;
            r.push_back({i, c, a + " SECTION", 1});
            continue;
        }
        if (!proc) {
            if ((a == "FD" || a == "SD" || a == "RD") && !b.empty())
                r.push_back({i, c, a + " " + b, 2});
            else if (isNumber(a) && (atoi(a.c_str()) == 1 || a == "77") && !b.empty() && b != ".")
                r.push_back({i, c, a + " " + b, 2});
            continue;
        }
        if (b == "." && nameStarts(d.lang, s, t[0].c) && !keywords().count(lowerA(a)) && a[0] != '"' && a[0] != '\'')
            r.push_back({i, c, a, sect ? 2 : 1});
    }
    return r;
}
// where a name is defined in a source file
static bool definition(const Doc& d, const string& n, Pos& at) {
    int best = 0;
    bool start = true, proc = false;
    string prev, prev2;
    for (int i = 0; i < d.lines(); i++) {
        const string& s = d.ln[(size_t)i];
        vector<Tk> t = tokens(d.lang, s);
        for (size_t k = 0; k < t.size(); k++) {
            const string &w = t[k].s, next = k + 1 < t.size() ? t[k + 1].s : "";
            int rank = 0;
            if (w == "DIVISION") proc = prev == "PROCEDURE";
            if (w == n) {
                if (proc && start && (next == "." || next == "SECTION") && nameStarts(d.lang, s, t[k].c))
                    rank = 5;
                else if (!proc && isNumber(prev) && prev.size() <= 2 && (prev2.empty() || prev2 == "."))
                    rank = 5;
                else if (prev == "FD" || prev == "SD" || prev == "RD" || prev == "PROGRAM-ID" ||
                         (prev2 == "PROGRAM-ID" && prev == "."))
                    rank = 4;
                else if (prev == "INDEXED" || (prev == "BY" && prev2 == "INDEXED"))
                    rank = 3;
                else if (!proc && (prev == "SELECT" || prev == "OPTIONAL"))
                    rank = 2;
            }
            if (rank > best) {
                best = rank;
                at = {i, (int)t[k].c};
            }
            start = w == ".";
            prev2 = prev;
            prev = w;
        }
    }
    return best > 0;
}
static vector<wstring> sourceDirs(const wstring& src) {
    vector<wstring> r{dirOf(src)};
    size_t a = 0;
    while (a < cfg.unitDirs.size()) {
        size_t b = cfg.unitDirs.find(L';', a);
        if (b == wstring::npos) b = cfg.unitDirs.size();
        wstring q = trim(cfg.unitDirs.substr(a, b - a));
        a = b + 1;
        if (q.empty()) continue;
        if (q.back() != L'\\' && q.back() != L'/') q += L'\\';
        r.push_back(q);
    }
    return r;
}
static wstring findSource(const wstring& from, const string& name, bool copy) { // the file of a COPY or CALL
    wstring n = widen(name);
    if (n.empty() || n.find_first_of(L"*?\"<>|") != wstring::npos) return L"";
    for (const wstring& d : sourceDirs(from))
        for (const wchar_t* x : {L"", L".CPY", L".CBL", L".COB"}) {
            if (!copy && !*x) continue;
            wstring p = d + n + x;
            if (fileExists(p)) return p;
        }
    return L"";
}
static string bare(const string& s) { return !s.empty() && (s[0] == '"' || s[0] == '\'') ? s.substr(1) : s; }
static void gotoDefinition(Win& w) {
    if (!isCob(w.d.lang)) return;
    vector<Tk> t = tokens(w.d.lang, w.line(w.cur.l));
    int hit = -1; // on COPY name or CALL "name": open that file
    for (size_t k = 0; k < t.size(); k++)
        if (w.cur.c >= (int)t[k].c && w.cur.c <= (int)(t[k].c + t[k].s.size())) {
            hit = (int)k;
            if (w.cur.c < (int)(t[k].c + t[k].s.size())) break;
        }
    if (hit >= 0) {
        size_t h = (size_t)hit;
        if (t[h].s == "COPY" && h + 1 < t.size()) h++;
        bool copy = h > 0 && t[h - 1].s == "COPY", call = h > 0 && t[h - 1].s == "CALL" && !isWord(t[h].s[0]);
        if (copy || call) {
            string n = bare(t[h].s);
            if (w.d.path.empty()) {
                message(L"Go to definition", L"Save this program first, so that its folder is known.");
                return;
            }
            if (call) {
                string u;
                for (char c : n) u += (char)toupper((unsigned char)c);
                Pos p;
                if (definition(w.d, u, p)) {
                    w.to(p, false);
                    w.centre();
                    return;
                }
            }
            wstring f = findSource(w.d.path, n, copy);
            if (f.empty()) {
                message(L"Go to definition", widen(n) + L" was not found beside this program or in Options | Directories.");
                return;
            }
            openFile(f, false);
            return;
        }
    }
    string n = w.wordAt();
    for (char& c : n) c = (char)toupper((unsigned char)c);
    if (n.empty()) return;
    Pos p;
    if (definition(w.d, n, p)) {
        w.to(p, false);
        w.centre();
        return;
    }
    std::set<wstring> seen;
    vector<std::pair<wstring, wstring>> todo; // then the copybooks
    auto copies = [&](const Doc& d, const wstring& path) {
        for (const string& s : d.ln) {
            vector<Tk> q = tokens(d.lang, s);
            for (size_t k = 0; k + 1 < q.size(); k++)
                if (q[k].s == "COPY") {
                    wstring f = findSource(path, bare(q[k + 1].s), true);
                    if (!f.empty() && seen.insert(upper(f)).second) todo.push_back({f, path});
                }
        }
    };
    if (!w.d.path.empty()) copies(w.d, w.d.path);
    for (size_t k = 0; k < todo.size() && k < 200; k++) {
        Doc d;
        d.lang = w.d.lang;
        if (!d.load(todo[k].first)) continue;
        if (definition(d, n, p)) {
            if (Win* o = openFile(todo[k].first, true)) {
                o->to(p, false);
                o->centre();
            }
            return;
        }
        copies(d, todo[k].first);
    }
    if (keywords().count(lowerA(n))) {
        message(L"Go to definition", widen(n) + L" is a COBOL word, not a name from the program. Ctrl+F1 looks for help on it.");
        return;
    }
    message(L"Go to definition", widen(n) + L" is not defined in this program or its copy files.");
}
static void outlineDialog(Win& w) {
    vector<Place> v = isCob(w.d.lang) ? outline(w.d) : vector<Place>();
    if (v.empty()) {
        message(L"Outline", L"There are no divisions or paragraphs in this file.");
        return;
    }
    int wd = std::min(W - 4, 66), h = std::min(H - 4, 26);
    Dialog d(L"Program outline", wd, h);
    Ctl& l = d.add(Ctl::List, 3, 2, wd - 6, h - 6, L"", 11);
    for (const Place& p : v) {
        l.items.push_back(wstring((size_t)p.depth * 3, L' ') + widen(p.s));
        if (p.line <= w.cur.l) l.sel = (int)l.items.size() - 1;
    }
    l.top = std::max(0, l.sel - l.h / 2);
    d.button(wd / 2 - 12, h - 3, L"O~K~", idOK);
    d.button(wd / 2 + 2, h - 3, L"Cancel", idCancel);
    if (d.exec() != idOK) return;
    const Place& p = v[(size_t)d.get(11).sel];
    w.to({p.line, p.col}, false);
    w.top = std::max(0, w.cur.l - 2);
}

// --------------------------------------------------------------- templates --
struct Template {
    const wchar_t* name;
    const char* text;
}; // fixed format; @ is the program name
static const Template kTemplates[] = {
    {L"Simple program",
     "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. @.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n       01  "
     "USER-NAME           PIC X(30).\n       PROCEDURE DIVISION.\n       MAIN-PARA.\n           DISPLAY \"What is your name? \" "
     "WITH NO ADVANCING.\n"
     "           ACCEPT USER-NAME.\n           DISPLAY \"Hello, \" FUNCTION TRIM(USER-NAME) \"!\".\n           STOP RUN.\n"},
    {L"Read a file, write a file",
     "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. @.\n       ENVIRONMENT DIVISION.\n       INPUT-OUTPUT SECTION.\n       "
     "FILE-CONTROL.\n           SELECT IN-FILE  ASSIGN TO \"INPUT.TXT\"\n               ORGANIZATION IS LINE SEQUENTIAL\n        "
     "       FILE STATUS IS IN-STATUS.\n"
     "           SELECT OUT-FILE ASSIGN TO \"OUTPUT.TXT\"\n               ORGANIZATION IS LINE SEQUENTIAL.\n       DATA "
     "DIVISION.\n       FILE SECTION.\n       FD  IN-FILE.\n       01  IN-RECORD           PIC X(80).\n       FD  OUT-FILE.\n    "
     "   01  OUT-RECORD          PIC X(80).\n"
     "       WORKING-STORAGE SECTION.\n       01  IN-STATUS           PIC XX.\n       01  EOF-SWITCH          PIC X VALUE "
     "\"N\".\n           88  END-OF-INPUT    VALUE \"Y\".\n       01  RECORD-COUNT        PIC 9(6) VALUE 0.\n       PROCEDURE "
     "DIVISION.\n       MAIN-PARA.\n           OPEN INPUT IN-FILE.\n"
     "           IF IN-STATUS NOT = \"00\"\n               DISPLAY \"Cannot open INPUT.TXT, status \" IN-STATUS\n               "
     "STOP RUN\n           END-IF.\n           OPEN OUTPUT OUT-FILE.\n           PERFORM UNTIL END-OF-INPUT\n               READ "
     "IN-FILE\n                   AT END SET END-OF-INPUT TO TRUE\n"
     "                   NOT AT END PERFORM PROCESS-RECORD\n               END-READ\n           END-PERFORM.\n           CLOSE "
     "IN-FILE OUT-FILE.\n           DISPLAY RECORD-COUNT \" records copied.\".\n           STOP RUN.\n\n       PROCESS-RECORD.\n "
     "          ADD 1 TO RECORD-COUNT.\n"
     "           MOVE FUNCTION UPPER-CASE(IN-RECORD) TO OUT-RECORD.\n           WRITE OUT-RECORD.\n"},
    {L"Screen form",
     "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. @.\n       ENVIRONMENT DIVISION.\n       CONFIGURATION SECTION.\n      "
     " SPECIAL-NAMES.\n           CRT STATUS IS KEY-PRESSED.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n       01  "
     "KEY-PRESSED         PIC 9(4) VALUE 0.\n"
     "      *    0 = Enter, 1001 = F1 and so on, 2005 = Esc\n       01  CUSTOMER.\n           05  CUST-NAME       PIC X(25).\n   "
     "        05  CUST-PHONE      PIC X(14).\n           05  CUST-BALANCE    PIC S9(5)V99 VALUE 0.\n       SCREEN SECTION.\n"
     "       01  CUSTOMER-SCREEN BACKGROUND-COLOR 1 FOREGROUND-COLOR 7.\n           05  BLANK SCREEN.\n           05  LINE 2 "
     "COLUMN 25 VALUE \" CUSTOMER \" REVERSE-VIDEO.\n           05  LINE 5 COLUMN 5  VALUE \"Name:\".\n           05  COLUMN 18 "
     "PIC X(25) USING CUST-NAME\n"
     "               REQUIRED FOREGROUND-COLOR 6 HIGHLIGHT.\n           05  LINE 7 COLUMN 5  VALUE \"Phone:\".\n           05  "
     "COLUMN 18 PIC X(14) USING CUST-PHONE\n               FOREGROUND-COLOR 6 HIGHLIGHT.\n           05  LINE 9 COLUMN 5  VALUE "
     "\"Balance:\".\n"
     "           05  COLUMN 18 PIC --,--9.99 USING CUST-BALANCE\n               FOREGROUND-COLOR 6 HIGHLIGHT.\n           05  "
     "LINE 20 COLUMN 5 VALUE \"Enter = save    Esc = quit\".\n       PROCEDURE DIVISION.\n       MAIN-PARA.\n           DISPLAY "
     "CUSTOMER-SCREEN.\n           ACCEPT CUSTOMER-SCREEN.\n"
     "           IF KEY-PRESSED = 0\n               DISPLAY \"Saved: \" LINE 15 COLUMN 5 CUST-NAME\n           END-IF.\n         "
     "  STOP RUN.\n"},
    {L"Report",
     "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. @.\n       ENVIRONMENT DIVISION.\n       INPUT-OUTPUT SECTION.\n       "
     "FILE-CONTROL.\n           SELECT PRINT-FILE ASSIGN TO \"REPORT.TXT\"\n               ORGANIZATION IS LINE SEQUENTIAL.\n    "
     "   DATA DIVISION.\n       FILE SECTION.\n"
     "       FD  PRINT-FILE REPORT IS SALES-REPORT.\n       WORKING-STORAGE SECTION.\n       01  DEPARTMENT          PIC 9(2).\n "
     "      01  ITEM-NUMBER         PIC 9(3).\n       01  AMOUNT              PIC 9(5)V99.\n       REPORT SECTION.\n       RD  "
     "SALES-REPORT\n           CONTROLS ARE FINAL DEPARTMENT\n"
     "           PAGE LIMIT IS 60 LINES\n           HEADING 1  FIRST DETAIL 4  LAST DETAIL 54  FOOTING 57.\n       01  TYPE IS "
     "PAGE HEADING.\n           05  LINE 1.\n               10  COLUMN 1    VALUE \"SALES REPORT\".\n               10  COLUMN "
     "40   VALUE \"PAGE\".\n"
     "               10  COLUMN 45   PIC ZZ9 SOURCE PAGE-COUNTER.\n       01  DETAIL-LINE TYPE IS DETAIL.\n           05  LINE "
     "PLUS 1.\n               10  COLUMN 1    PIC Z9 SOURCE DEPARTMENT GROUP INDICATE.\n               10  COLUMN 10   PIC 9(3) "
     "SOURCE ITEM-NUMBER.\n"
     "               10  COLUMN 20   PIC ZZ,ZZ9.99 SOURCE AMOUNT.\n       01  TYPE IS CONTROL FOOTING DEPARTMENT NEXT GROUP PLUS "
     "1.\n           05  LINE PLUS 1.\n               10  COLUMN 1    VALUE \"DEPARTMENT TOTAL\".\n               10  DEPT-TOTAL "
     " COLUMN 19 PIC ZZZ,ZZ9.99 SUM AMOUNT.\n"
     "       01  TYPE IS CONTROL FOOTING FINAL.\n           05  LINE PLUS 1.\n               10  COLUMN 1    VALUE \"GRAND "
     "TOTAL\".\n               10  COLUMN 19   PIC ZZZ,ZZ9.99 SUM DEPT-TOTAL.\n       PROCEDURE DIVISION.\n       MAIN-PARA.\n   "
     "        OPEN OUTPUT PRINT-FILE.\n"
     "           INITIATE SALES-REPORT.\n           PERFORM VARYING DEPARTMENT FROM 1 BY 1 UNTIL DEPARTMENT > 3\n               "
     "PERFORM VARYING ITEM-NUMBER FROM 1 BY 1\n                       UNTIL ITEM-NUMBER > 5\n                   COMPUTE AMOUNT = "
     "DEPARTMENT * 100 + ITEM-NUMBER * 9.95\n"
     "                   GENERATE DETAIL-LINE\n               END-PERFORM\n           END-PERFORM.\n           TERMINATE "
     "SALES-REPORT.\n           CLOSE PRINT-FILE.\n           DISPLAY \"The report is in REPORT.TXT.\".\n           STOP RUN.\n"},
    {L"Called program", "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. @.\n      *    CALL \"@\" USING FIRST-VALUE "
                        "SECOND-VALUE RESULT.\n       DATA DIVISION.\n       LINKAGE SECTION.\n       01  L-FIRST             "
                        "PIC 9(5).\n       01  L-SECOND            PIC 9(5).\n       01  L-RESULT            PIC 9(6).\n"
                        "       PROCEDURE DIVISION USING L-FIRST L-SECOND L-RESULT.\n       MAIN-PARA.\n           ADD L-FIRST "
                        "L-SECOND GIVING L-RESULT.\n           GOBACK.\n"},
    {L"Empty", "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. @.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n "
               "      PROCEDURE DIVISION.\n       MAIN-PARA.\n           \n           STOP RUN.\n"}};
static string fromTemplate(const Template& t, const string& name, bool freeFmt) {
    string s, r;
    for (const char* p = t.text; *p; p++)
        if (*p == '@')
            s += name;
        else
            s += *p;
    if (!freeFmt) return s;
    size_t a = 0;
    while (a < s.size()) {
        size_t b = s.find('\n', a);
        if (b == string::npos) b = s.size();
        string l = s.substr(a, b - a);
        a = b + 1;
        if (l.size() > 6) l = l[6] == '*' ? "*>" + l.substr(7) : l.substr(7);
        r += l + "\n";
    }
    return r;
}
static void newFromTemplate() {
    Dialog d(L"New program", 56, 18);
    d.input(3, 3, 30, L"Program ~n~ame", L"MYPROG", 10);
    d.label(3, 5, L"~K~ind");
    Ctl& l = d.add(Ctl::List, 3, 6, 30, 7, L"", 11);
    for (const Template& t : kTemplates) l.items.push_back(t.name);
    d.label(37, 5, L"Source format");
    Ctl& a = d.add(Ctl::Radio, 37, 6, 15, 1, L"Fi~x~ed", 12);
    a.on = cfg.format != 2;
    d.add(Ctl::Radio, 37, 7, 15, 1, L"F~r~ee", 13).on = cfg.format == 2;
    d.button(15, 15, L"O~K~", idOK);
    d.button(30, 15, L"Cancel", idCancel);
    if (d.exec() != idOK) return;
    string n;
    for (wchar_t c : d.get(10).v)
        if (c < 127 && isWord((char)c) && c != L'_') n += (char)toupper((int)c);
    while (!n.empty() && n[0] == '-') n.erase(0, 1);
    while (!n.empty() && n.back() == '-') n.pop_back();
    if (n.size() > 30) n.resize(30);
    if (n.empty() || keywords().count(lowerA(n))) n = "MYPROG";
    bool fr = d.get(13).on;
    int k = d.get(11).sel;
    wstring title = widen(n) + L".CBL";
    for (auto& w : wins)
        if (upper(w->title) == title) title = L"";
    Win* w = newWin(Kind::Edit, title.empty() ? noName() : title);
    w->d.lang = fr ? Lang::Free : Lang::Cob;
    w->d.setText(fromTemplate(kTemplates[k], n, fr));
    w->d.mod = true;
    w->d.savedAt = -1;
    for (int i = 0; i < w->d.lines(); i++)
        if (w->line(i).find("MAIN-PARA.") != string::npos) {
            w->to({std::min(i + 1, w->d.lines() - 1), 0}, false);
            w->to({w->cur.l, (int)std::min(w->line(w->cur.l).size(), w->line(w->cur.l).find_first_not_of(' '))}, false);
            break;
        }
    w->top = 0;
    w->show();
}
// comment lines out, or bring them back
static void toggleComment(Win& w) {
    if (w.d.ro || !isCob(w.d.lang)) return;
    bool sel = w.hasSel();
    Pos a = sel ? w.a() : w.cur, b = sel ? w.b() : w.cur;
    int last = sel && b.c == 0 && b.l > a.l ? b.l - 1 : b.l;
    bool fixed = w.d.lang == Lang::Cob, all = true, any = false;
    auto pad = [](const string& s) { return s.size() < 7 ? s + string(7 - s.size(), ' ') : s; };
    for (int i = a.l; i <= last; i++) {
        const string& s = w.line(i);
        size_t f = s.find_first_not_of(" \t");
        if (f == string::npos) continue;
        any = true;
        if (fixed ? !(s.size() > 6 && s[6] == '*' && s.find('\t') > 6) : s.compare(f, 2, "*>") != 0) all = false;
    }
    if (!any) return;
    Group g(w.d);
    for (int i = a.l; i <= last; i++) {
        const string& s = w.line(i);
        size_t f = s.find_first_not_of(" \t");
        if (f == string::npos) continue;
        if (fixed) {
            if (s.find('\t') < 7) {
                string x;
                for (char c : s) {
                    if (c == '\t')
                        x += string(8 - x.size() % 8, ' ');
                    else
                        x += c;
                }
                w.d.replace({i, 0}, {i, (int)s.size()}, x, w.cur);
            }
            string x = pad(w.line(i));
            if (x.size() != w.line(i).size()) w.d.replace({i, 0}, {i, (int)w.line(i).size()}, x, w.cur);
            w.d.replace({i, 6}, {i, 7}, all ? " " : "*", w.cur);
        } else if (all)
            w.d.replace({i, (int)f}, {i, (int)f + (s.compare(f, 3, "*> ") == 0 ? 3 : 2)}, "", w.cur);
        else
            w.d.replace({i, (int)f}, {i, (int)f}, "*> ", w.cur);
    }
    w.cur = w.d.clamp(w.cur);
    w.anc = w.d.clamp(w.anc);
    if (!sel && w.cur.l + 1 < w.d.lines()) w.to({w.cur.l + 1, w.cur.c}, false);
    w.show();
}

static bool isCalled(const Doc& d) { // does the file start with a program that gets parameters?
    for (const string& l : d.ln) {
        vector<Tk> t = tokens(d.lang, l);
        for (size_t k = 0; k + 1 < t.size(); k++)
            if (t[k].s == "PROCEDURE" && t[k + 1].s == "DIVISION") return k + 2 < t.size() && t[k + 2].s == "USING";
    }
    return false;
}
static bool hasProgram(const Doc& d) {
    for (const string& l : d.ln)
        for (const Tk& t : tokens(d.lang, l))
            if (t.s == "PROGRAM-ID") return true;
    return false;
}

// ----------------------------------------------------- compiling and running --
static wstring gLastMain, gRunSrc, gLastErrPath;
static string gLastErr;
static Pos gLastErrPos;
static wstring gLastOpts;
static HANDLE gRunJob, gRunProc;
static HWND gRunWnd;
static string gOutput;

static bool running() {
    if (!gRunProc) return false;
    if (WaitForSingleObject(gRunProc, 0) == WAIT_TIMEOUT) return true;
    CloseHandle(gRunProc);
    gRunProc = nullptr;
    if (gRunJob) CloseHandle(gRunJob);
    gRunJob = nullptr;
    gRunWnd = nullptr;
    return false;
}
static void stopProgram() {
    if (running()) {
        TerminateJobObject(gRunJob, 1);
        WaitForSingleObject(gRunProc, 3000);
        running();
    }
    gRunning = false;
}
static void showOutput() {
    Win* w = nullptr;
    for (auto& q : wins)
        if (q->kind == Kind::Output) w = q.get();
    if (w)
        raise(w);
    else
        w = newWin(Kind::Output, L"Compiler output");
    string s = gOutput.empty() ? "Nothing has been compiled yet." : gOutput;
    w->d.setText(s);
    w->cur = w->d.end();
    w->sel = false;
    w->show();
}
static void gotoError(const wstring& path, int line, int col, const string& msg) {
    for (auto& w : wins) {
        w->err.clear();
        w->errLine = -1;
    }
    gLastErrPath = path;
    gLastErr = msg;
    gLastErrPos = {line - 1, col};
    Win* w = openFile(path, true);
    if (!w) {
        message(L"Error", widen(msg) + L"\n" + path + L", line " + num(line), false, true);
        return;
    }
    w->to({line - 1, col}, false);
    w->centre();
    if (w->cur.l == w->top && w->top > 0) {
        w->top--;
    }
    w->err = widen(msg);
    w->errLine = w->cur.l;
}
struct Mistake {
    wstring path;
    int line, col;
    string msg;
};
static vector<Mistake> gErrs;
static size_t gErrAt = 0;
static void showErr(size_t i) {
    if (gErrs.empty()) {
        message(L"Information", L"There is no error to show.");
        return;
    }
    gErrAt = i;
    Mistake m = gErrs[i];
    gotoError(m.path, m.line, m.col, m.msg);
    if (gErrs.size() > 1)
        gStatus = L"Error " + num((long long)i + 1) + L" of " + num((long long)gErrs.size()) +
                  L". F8 goes to the next one, Shift+F8 back.";
}
// "NAME.CBL(12): Error: message." + source line + caret line, perhaps a remark in parentheses
static bool parseError(const string& out, const wstring& dir) {
    size_t a = 0;
    vector<string> l;
    while (a <= out.size()) {
        size_t b = out.find('\n', a);
        if (b == string::npos) b = out.size();
        string s = out.substr(a, b - a);
        if (!s.empty() && s.back() == '\r') s.pop_back();
        l.push_back(s);
        a = b + 1;
    }
    gErrs.clear();
    auto full = [&](const string& n) {
        wstring f = widen(n);
        if (f.find(L':') == wstring::npos && !f.empty() && f[0] != L'\\' && f[0] != L'/') f = dir + f;
        return fullPath(f);
    };
    for (size_t i = 0; i < l.size(); i++) {
        size_t e = l[i].find("): Error: ");
        if (e == string::npos || e == 0) continue;
        size_t p = l[i].rfind('(', e);
        if (p == string::npos || p == 0 || !isdigit((unsigned char)l[i][p + 1])) continue;
        Mistake m{full(l[i].substr(0, p)), atoi(l[i].c_str() + p + 1), 0, l[i].substr(e + 3)};
        if (i + 2 < l.size() && !l[i + 2].empty() && l[i + 2].back() == '^') m.col = (int)l[i + 2].size() - 1;
        if (i + 3 < l.size() && l[i + 3].compare(0, 6, "(Line ") == 0)
            m.msg += " Line " + std::to_string(atoi(l[i + 3].c_str() + 6)) + " goes past column 72!";
        gErrs.push_back(m);
    }
    if (gErrs.empty())
        for (const string& s : l) { // an ml64 error: NAME.asm(123) : error A2070: ...
            size_t e = s.find(") : error A");
            if (e == string::npos) continue;
            size_t p = s.rfind('(', e);
            if (p == string::npos) continue;
            gErrs.push_back({full(s.substr(0, p)), atoi(s.c_str() + p + 1), 0, s.substr(e + 4)});
        }
    if (gErrs.empty()) return false;
    showErr(0);
    return true;
}
static wstring target() { // the program to compile
    if (!cfg.primary.empty()) {
        if (fileExists(cfg.primary)) return cfg.primary;
        message(L"Error", L"The primary file " + cfg.primary + L" does not exist.", false, true);
        return L"";
    }
    Win* w = nullptr;
    for (size_t i = wins.size(); i-- > 0;)
        if (wins[i]->kind == Kind::Edit && isCob(wins[i]->d.lang)) {
            w = wins[i].get();
            break;
        }
    if (!w) {
        message(L"Error", L"Open a COBOL program first.", false, true);
        return L"";
    }
    if (w->d.path.empty() && !saveAs(w)) return L"";
    if (!fileExists(w->d.path) && !saveWin(w)) return L"";
    bool copy = extOf(w->d.path) == L".CPY" || !hasProgram(w->d);
    if (copy || isCalled(w->d)) {
        if (!gLastMain.empty() && fileExists(gLastMain)) return gLastMain;
        message(L"Compile",
                nameOf(w->d.path) + (copy ? L" is a copy file" : L" is a program that others call") +
                    L". Compile a program that uses it, or choose that program with Compile | Primary file.",
                false, true);
        return L"";
    }
    return w->d.path;
}
static bool saveSources() {
    for (size_t i = 0; i < wins.size(); i++) {
        Win* w = wins[i].get();
        if (w->kind == Kind::Edit && w->d.mod && !w->d.path.empty() && !saveWin(w)) return false;
    }
    return true;
}
static wstring options() {
    wstring o;
    if (!cfg.checks) o += L" -N";
    if (cfg.format) o += cfg.format == 1 ? L" -fixed" : L" -free";
    if (cfg.keepAsm) o += L" -S";
    vector<wstring> d = sourceDirs(L"");
    for (size_t i = 1; i < d.size(); i++) {
        wstring q = d[i];
        for (wchar_t& c : q)
            if (c == L'\\') c = L'/';
        o += L" \"-I" + q + L"\"";
    }
    return o;
}
struct Job {
    std::thread th;
    HANDLE job = nullptr;
    std::mutex m;
    string out;
    wstring stage;
    DWORD code = 1;
    bool done = false, started = false, tools = true, cancel = false;
};

static bool compile(const wstring& src, bool quiet, bool asmOnly) {
    wstring cob = findCompiler();
    if (cob.empty()) {
        message(L"Error",
                L"COB64.exe was not found. Put it in the same folder as the IDE, or set its location in Options | Directories.",
                false, true);
        return false;
    }
    if (!saveSources()) return false;
    if (!asmOnly && running()) {
        if (gRunning && message(L"Compile", L"The program is still running. Stop it?", true, false, false) != idYes) return false;
        stopProgram();
    }
    for (auto& w : wins) {
        w->err.clear();
        w->errLine = -1;
    }
    wstring dir = dirOf(src), opts = options(), cmd = quote(cob) + (asmOnly ? L" -A" : L"") + opts + L" " + quote(nameOf(src));
    Job j;
    j.job = CreateJobObjectW(nullptr, nullptr);
    j.stage = L"Compiling";
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(j.job, JobObjectExtendedLimitInformation, &li, sizeof li);
    j.th = std::thread([&] {
        if (!asmOnly) {
            {
                std::lock_guard<std::mutex> g(j.m);
                if (!gEnvDone) j.stage = L"Finding the Microsoft tools";
            }
            for (;;) {
                {
                    std::lock_guard<std::mutex> g(gEnvLock);
                    if (gEnvDone) break;
                }
                {
                    std::lock_guard<std::mutex> g(j.m);
                    if (j.cancel) break;
                }
                Sleep(20);
            }
            std::lock_guard<std::mutex> g(j.m);
            j.tools = gEnvOK;
            j.stage = L"Compiling";
        }
        bool go;
        {
            std::lock_guard<std::mutex> g(j.m);
            go = j.tools && !j.cancel;
        }
        if (go) {
            string out;
            DWORD code = 1;
            const wchar_t* env = !asmOnly && !gEnv.empty() ? gEnv.c_str() : nullptr;
            bool ok = capture(cmd, dir, env, j.job, out, code, [&](const string& s) {
                if (s.find(" lines -> ") != string::npos) {
                    {
                        std::lock_guard<std::mutex> g(j.m);
                        j.stage = L"Assembling and linking";
                    }
                    PostMessageW(gWnd, WM_APP + 2, 0, 0);
                }
            });
            std::lock_guard<std::mutex> g(j.m);
            j.started = ok;
            j.out = out;
            j.code = code;
        }
        {
            std::lock_guard<std::mutex> g(j.m);
            j.done = true;
        }
        PostMessageW(gWnd, WM_APP + 1, 0, 0);
    });
    wstring result;
    Attr col = 0x70;
    {
        int w = 56, h = 9, x = (W - w) / 2, y = (H - h) / 2;
        Layer l([&] {
            gCurX = -1;
            shadow(x, y, w, h);
            fill(x, y, w, h, L' ', 0x70);
            frame(x, y, w, h, 0x7F, true);
            wstring t = asmOnly ? L" Generating assembly " : L" Compiling ";
            text(x + (w - (int)t.size()) / 2, y, t, 0x7F);
            wstring n = nameOf(src);
            if (n.size() > 36) n = n.substr(0, 36);
            text(x + 4, y + 2, L"Main file:  " + n, 0x70);
            wstring s;
            {
                std::lock_guard<std::mutex> g(j.m);
                s = j.stage;
            }
            if (result.empty()) {
                text(x + 4, y + 4, s + L"...", 0x70);
                text(x + 4, y + 6, L"Esc cancels", 0x78);
            } else {
                text(x + 4, y + 4, result, col);
                text(x + 4, y + 6, L"Press any key", 0xF0);
            }
        });
        for (;;) {
            Ev e = getEvent();
            {
                std::lock_guard<std::mutex> g(j.m);
                if (j.done) break;
            }
            if (e.t == E::Key && e.vk == VK_ESCAPE) {
                {
                    std::lock_guard<std::mutex> g(j.m);
                    j.cancel = true;
                }
                TerminateJobObject(j.job, 1);
            }
            if (e.t == E::RunMsg || e.t == E::Drop) gPending.push_back(e);
        }
        j.th.join();
        CloseHandle(j.job);
        bool ok = j.started && j.code == 0 && !j.cancel;
        if (ok && !quiet) {
            size_t p = j.out.find(" lines -> "), q = p;
            while (q != string::npos && q > 0 && isdigit((unsigned char)j.out[q - 1])) q--;
            result = L"Compile successful: " + (p == string::npos ? L"" : widen(j.out.substr(q, p - q)) + L" lines");
            gDirty = true;
            for (;;) {
                Ev e = getEvent();
                if (e.t == E::Key && e.vk != VK_MENU && e.vk != VK_CONTROL && e.vk != VK_SHIFT) {
                    gSwallow = true;
                    break;
                }
                if (e.t == E::Down) break;
                if (e.t == E::Close) {
                    gQ.push_back(e);
                    break;
                }
                if (e.t == E::RunMsg || e.t == E::Drop) gPending.push_back(e);
            }
        }
    }
    gOutput = j.out;
    for (size_t p = 0; (p = gOutput.find('\r', p)) != string::npos;) gOutput.erase(p, 1);
    if (j.cancel) {
        gStatus = L"Cancelled";
        return false;
    }
    if (!j.tools) {
        message(
            L"Error",
            L"ml64.exe and link.exe were not found. Install Visual Studio or its Build Tools with \"Desktop development with "
            L"C++\", or set the location of vcvars64.bat in Options | Directories.\nView assembly (Shift+F9) works without them.",
            false, true);
        return false;
    }
    if (!j.started) {
        message(L"Error", L"Could not start " + cob, false, true);
        return false;
    }
    if (!asmOnly) gLastMain = src;
    if (j.code == 0) {
        if (!asmOnly) gLastOpts = opts;
        return true;
    }
    if (j.out.find("Unknown option ") != string::npos) {
        message(L"Error", L"This COB64.exe is an older version. Rebuild it from the COB64.cpp that came with the IDE.", false,
                true);
        return false;
    }
    if (!parseError(gOutput, dir)) {
        showOutput();
        message(L"Error", L"The program was not built. The compiler output window shows why.", false, true);
    }
    return false;
}
static bool upToDate(const wstring& src) {
    wstring exe = noExt(src) + L".exe";
    unsigned long long t = fileTime(exe);
    if (!t || gLastOpts != options() || !samePath(gLastMain, src)) return false;
    for (auto& w : wins)
        if (w->kind == Kind::Edit && w->d.mod) return false;
    vector<wstring> dirs = sourceDirs(src);
    for (const wstring& d : dirs)
        for (const wchar_t* m : {L"*.cbl", L"*.cob", L"*.cpy"}) {
            WIN32_FIND_DATAW f;
            HANDLE h = FindFirstFileW((d + m).c_str(), &f);
            if (h == INVALID_HANDLE_VALUE) continue;
            bool newer = false;
            do {
                unsigned long long q =
                    ((unsigned long long)f.ftLastWriteTime.dwHighDateTime << 32) | f.ftLastWriteTime.dwLowDateTime;
                if (q > t) newer = true;
            } while (FindNextFileW(h, &f));
            FindClose(h);
            if (newer) return false;
        }
    return fileTime(src) <= t && fileTime(findCompiler()) <= t; // a new compiler counts as a change
}
static void runProgram() {
    wstring src = target();
    if (src.empty()) return;
    if (!saveSources()) return;
    if (!upToDate(src)) {
        if (!compile(src, true, false)) return;
    } else if (running()) {
        if (gRunning && message(L"Run", L"The program is still running. Stop it?", true, false, false) != idYes) return;
        stopProgram();
    }
    gRunSrc = src;
    wstring exe = noExt(src) + L".exe";
    wstring cmd = quote(gExe) + L" --run " + num((long long)(intptr_t)gWnd) + (cfg.pauseRun ? L" 1 " : L" 0 ") + quote(exe) +
                  (cfg.params.empty() ? L"" : L" " + cfg.params);
    gRunJob = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(gRunJob, JobObjectExtendedLimitInformation, &li, sizeof li);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    vector<wchar_t> c(cmd.begin(), cmd.end());
    c.push_back(0);
    if (!CreateProcessW(nullptr, c.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, dirOf(src).c_str(), &si, &pi)) {
        CloseHandle(gRunJob);
        gRunJob = nullptr;
        message(L"Error", L"Could not start the program.", false, true);
        return;
    }
    AssignProcessToJobObject(gRunJob, pi.hProcess);
    AllowSetForegroundWindow(pi.dwProcessId);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    gRunProc = pi.hProcess;
    gRunning = true;
}
// The IDE starts itself a second time with --run to own the program's console window.
static void tellIde(HWND h, DWORD what, const string& s) {
    COPYDATASTRUCT cd;
    cd.dwData = what;
    cd.cbData = (DWORD)s.size();
    cd.lpData = (void*)s.data();
    DWORD_PTR r;
    SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, &r);
}
static BOOL WINAPI ignoreBreak(DWORD t) { return t == CTRL_C_EVENT || t == CTRL_BREAK_EVENT; }
static int runner(const wchar_t* p) {
    HWND ide = (HWND)(intptr_t)_wtoi64(p);
    while (*p && *p != L' ') p++;
    while (*p == L' ') p++;
    bool pause = *p == L'1';
    while (*p && *p != L' ') p++;
    while (*p == L' ') p++;
    wstring cmd = p;
    FreeConsole();
    AllocConsole();
    SetConsoleCtrlHandler(ignoreBreak, TRUE);
    wstring exe = cmd.substr(1, cmd.find(L'"', 1) - 1);
    SetConsoleTitleW(nameOf(exe).c_str());
    tellIde(ide, 1, std::to_string((long long)(intptr_t)GetConsoleWindow()));
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE}; // give the program the console, whatever the IDE was started with
    HANDLE out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0,
                             nullptr),
           in = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0,
                            nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = si.hStdError = out;
    PROCESS_INFORMATION pi{};
    vector<wchar_t> c(cmd.begin(), cmd.end());
    c.push_back(0);
    DWORD code = 1;
    SetForegroundWindow(GetConsoleWindow());
    if (CreateProcessW(exe.c_str(), c.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    string found;
    CONSOLE_SCREEN_BUFFER_INFO bi{};
    if (code && GetConsoleScreenBufferInfo(out, &bi))
        for (int r = bi.dwCursorPosition.Y; r >= 0 && r > bi.dwCursorPosition.Y - 5 && found.empty();
             r--) { // look for the run-time error message
            vector<char> b((size_t)bi.dwSize.X * 2 + 1);
            DWORD n = 0;
            COORD at{0, (SHORT)r};
            ReadConsoleOutputCharacterA(out, b.data(), (DWORD)bi.dwSize.X * 2, at, &n);
            string s(b.data(), n);
            size_t q = s.find("COBOL run-time error");
            if (q != string::npos) {
                found = s.substr(q);
                while (!found.empty() && (unsigned char)found.back() <= 32) found.pop_back();
                break;
            }
            q = s.find("Runtime error ");
            if (q != string::npos) found = s.substr(q, s.find('.', q) - q);
        }
    tellIde(ide, 2, std::to_string(code) + "|" + found);
    if (pause) {
        DWORD n;
        SetConsoleTextAttribute(out, 7);
        GetConsoleScreenBufferInfo(out, &bi);
        string m = bi.dwCursorPosition.X ? "\r\n\r\n" : "\r\n";
        m += "Program ended, exit code " + std::to_string(code) + ". Press any key to return to the IDE.";
        WriteFile(out, m.data(), (DWORD)m.size(), &n, nullptr);
        SetConsoleMode(in, 0);
        FlushConsoleInputBuffer(in);
        for (;;) {
            INPUT_RECORD r;
            if (!ReadConsoleInputW(in, &r, 1, &n)) break;
            if (r.EventType == KEY_EVENT && r.Event.KeyEvent.bKeyDown) {
                WORD v = r.Event.KeyEvent.wVirtualKeyCode;
                if (v != VK_SHIFT && v != VK_CONTROL && v != VK_MENU && v != VK_CAPITAL) break;
            }
        }
    }
    SetForegroundWindow(ide);
    return 0;
}
static void onRunMsg(const Ev& e) {
    if (e.vk == 1) {
        gRunWnd = (HWND)(intptr_t)_wtoi64(e.s.c_str());
        return;
    }
    gRunning = false;
    string s = narrow(e.s);
    size_t b = s.find('|');
    unsigned long code = strtoul(s.c_str(), nullptr, 10);
    string m = b == string::npos ? "" : s.substr(b + 1);
    gStatus = L"Program ended, exit code " + num(code);
    if (m.empty()) return;
    if (m.compare(0, 20, "COBOL run-time error") != 0) {
        int n = atoi(m.c_str() + std::min<size_t>(14, m.size()));
        gLastErr = m + ": " + runErrText(n) + ".";
        gStatus = widen(gLastErr);
        return;
    }
    // COBOL run-time error at line 12[ of NAME.CBL]: message
    string rest = m.substr(20);
    int line = 0;
    wstring path = gRunSrc;
    if (rest.compare(0, 9, " at line ") == 0) {
        char* q;
        line = (int)strtol(rest.c_str() + 9, &q, 10);
        rest = q;
    }
    size_t c = rest.find(": ");
    if (rest.compare(0, 4, " of ") == 0 && c != string::npos) {
        wstring n = widen(rest.substr(4, c - 4));
        path.clear();
        for (auto& w : wins)
            if (_wcsicmp(nameOf(w->d.path).c_str(), n.c_str()) == 0) path = w->d.path;
        if (path.empty())
            for (auto& d : sourceDirs(gRunSrc))
                if (path.empty() && fileExists(d + n)) path = d + n;
    }
    string msg = "Run-time error: " + (c == string::npos ? rest : rest.substr(c + 2));
    gStatus = widen(msg);
    if (!line || path.empty()) return;
    Win* w = openFile(path, true);
    int col = 0;
    if (w && line <= w->d.lines()) {
        vector<Tk> t = tokens(w->d.lang, w->line(line - 1));
        if (!t.empty()) col = (int)t[0].c;
    }
    gErrs = {{path, line, col, msg}};
    showErr(0);
}
static void viewAsm() {
    Win* ed = editor();
    wstring src = target();
    if (src.empty()) return;
    wstring af = noExt(src) + L".asm";
    if (!saveSources()) return;
    int line = ed && isCob(ed->d.lang) ? ed->cur.l + 1 : 1;
    bool unit = ed && !samePath(ed->d.path, src) && isCob(ed->d.lang);
    string uname = unit ? narrow(upper(nameOf(ed->d.path))) + " " : "";
    bool had = fileExists(af);
    if (!compile(src, true, true)) return;
    Win* w = nullptr;
    for (auto& q : wins)
        if (q->kind == Kind::Asm) w = q.get();
    if (w)
        raise(w);
    else
        w = newWin(Kind::Asm, nameOf(af));
    if (!w->d.load(af)) {
        message(L"Error", L"Cannot read " + af, false, true);
        return;
    }
    if (!had && !cfg.keepAsm) DeleteFileW(af.c_str());
    w->title = nameOf(af);
    int best = -1, bl = 1 << 30;
    for (int i = 0; i < w->d.lines(); i++) {
        const string& s = w->line(i);
        if (s.compare(0, 2, "; ") != 0) continue;
        const char* p = s.c_str() + 2;
        if (unit) {
            if (_strnicmp(p, uname.c_str(), uname.size()) != 0) continue;
            p += uname.size();
        }
        if (!isdigit((unsigned char)*p)) continue;
        char* q;
        long n = strtol(p, &q, 10);
        if (*q != ':' || n < line || n >= bl) continue;
        bl = (int)n;
        best = i;
    }
    w->sel = false;
    w->left = 0;
    w->errLine = -1;
    w->to({best < 0 ? 0 : best, 0}, false);
    w->top = std::max(0, w->cur.l - 2);
    if (best >= 0) w->errLine = best;
}

// --------------------------------------------------------- find and replace --
static struct {
    wstring what, with;
    bool cs = false, word = false, back = false, top = false, prompt = true, rep = false;
} gFind;
static bool matchAt(const string& s, size_t i, const string& p, bool cs, bool word) {
    if (i + p.size() > s.size()) return false;
    for (size_t k = 0; k < p.size(); k++)
        if (cs ? s[i + k] != p[k] : tolower((unsigned char)s[i + k]) != tolower((unsigned char)p[k])) return false;
    return !word || ((i == 0 || !isWord(s[i - 1])) && (i + p.size() == s.size() || !isWord(s[i + p.size()])));
}
static bool findNext(const Win& w, Pos from, const string& p, bool back, Pos& hit) {
    if (p.empty()) return false;
    if (!back) {
        for (int l = from.l; l < w.d.lines(); l++) {
            const string& s = w.line(l);
            for (size_t i = l == from.l ? (size_t)from.c : 0; i + p.size() <= s.size(); i++)
                if (matchAt(s, i, p, gFind.cs, gFind.word)) {
                    hit = {l, (int)i};
                    return true;
                }
        }
    } else
        for (int l = from.l; l >= 0; l--) {
            const string& s = w.line(l);
            for (int i = l == from.l ? from.c - 1 : (int)s.size() - 1; i >= 0; i--)
                if (matchAt(s, (size_t)i, p, gFind.cs, gFind.word)) {
                    hit = {l, i};
                    return true;
                }
        }
    return false;
}
static void notFound() { message(L"Information", L"Search string not found."); }
static void selectHit(Win& w, Pos h, size_t n) {
    w.to(h, false);
    Pos e{h.l, h.c + (int)n};
    if (gFind.back) {
        w.anc = e;
        w.cur = h;
    } else {
        w.anc = h;
        w.cur = e;
    }
    w.sel = true;
    w.show();
    if (w.cur.l >= w.top + w.vh() - 2) w.top = std::max(0, w.cur.l - w.vh() / 2);
}
static void doFind(Win& w, bool first) {
    string p = toCp(gFind.what);
    Pos from = first && gFind.top ? (gFind.back ? w.d.end() : Pos()) : w.hasSel() ? (gFind.back ? w.a() : w.b()) : w.cur;
    Pos h;
    if (findNext(w, from, p, gFind.back, h))
        selectHit(w, h, p.size());
    else
        notFound();
}
static void doReplace(Win& w, bool all) {
    if (w.d.ro) {
        MessageBeep(MB_OK);
        return;
    }
    string p = toCp(gFind.what), r = toCp(gFind.with);
    if (p.empty()) return;
    bool back = gFind.back;
    if (all) gFind.back = false;
    Pos from = gFind.top || all ? Pos() : w.hasSel() ? w.a() : w.cur, h;
    int n = 0;
    if (gFind.top && gFind.back) from = w.d.end();
    Group g(w.d);
    bool prompt = gFind.prompt && !all, one = !gFind.prompt && !all;
    while (findNext(w, from, p, gFind.back, h)) {
        int ans = idYes;
        if (prompt) {
            selectHit(w, h, p.size());
            Dialog d(L"Replace", 50, 7);
            d.label(3, 2, L"Replace this occurrence?");
            d.def = idYes;
            d.button(3, 4, L"~Y~es", idYes);
            d.button(14, 4, L"~N~o", idNo);
            d.button(25, 4, L"~A~ll", idAll);
            d.button(36, 4, L"Cancel", idCancel);
            d.h = 7;
            ans = d.exec();
            if (ans == idCancel) break;
            if (ans == idAll) {
                prompt = false;
                ans = idYes;
            }
        }
        if (ans == idYes) {
            Pos c = w.cur;
            Pos e = w.d.replace(h, {h.l, h.c + (int)p.size()}, r, c);
            n++;
            w.sel = false;
            w.cur = gFind.back ? h : e;
            from = w.cur;
            if (one) break;
        } else
            from = gFind.back ? h : Pos{h.l, h.c + (int)p.size()};
    }
    gFind.back = back;
    w.sel = false;
    w.to(w.cur, false);
    if (n == 0)
        notFound();
    else
        gStatus = num(n) + (n == 1 ? L" occurrence replaced" : L" occurrences replaced");
}
static void findDialog(Win& w, bool rep) {
    Dialog d(rep ? L"Replace" : L"Find", 60, rep ? 15 : 12);
    wstring init = gFind.what;
    if (w.hasSel() && w.a().l == w.b().l)
        init = fromCp(w.d.get(w.a(), w.b()));
    else if (string q = w.wordAt(); !q.empty())
        init = fromCp(q);
    int y = 3;
    d.input(3, y, 54, L"~T~ext to find", init, 10);
    if (rep) {
        y += 3;
        d.input(3, y, 54, L"~N~ew text", gFind.with, 11);
    }
    y += 2;
    d.check(3, y, L"~C~ase sensitive", gFind.cs, 12);
    d.check(3, y + 1, L"~W~hole words only", gFind.word, 13);
    d.check(31, y, L"~B~ackward", gFind.back, 14);
    d.check(31, y + 1, L"~E~ntire file", rep ? gFind.top : false, 15);
    if (rep) d.check(3, y + 2, L"~P~rompt on replace", gFind.prompt, 16);
    int by = d.h - 3;
    if (rep) {
        d.button(8, by, L"O~K~", idOK);
        d.button(22, by, L"Change ~a~ll", idAll, 14);
        d.button(40, by, L"Cancel", idCancel);
    } else {
        d.button(16, by, L"O~K~", idOK);
        d.button(32, by, L"Cancel", idCancel);
    }
    int r = d.exec();
    if (r == idCancel) return;
    gFind.what = d.get(10).v;
    gFind.cs = d.get(12).on;
    gFind.word = d.get(13).on;
    gFind.back = d.get(14).on;
    gFind.top = d.get(15).on;
    gFind.rep = rep;
    if (rep) {
        gFind.with = d.get(11).v;
        gFind.prompt = d.get(16).on;
        doReplace(w, r == idAll);
    } else
        doFind(w, true);
}

// ----------------------------------------------------------- editor commands --
static std::map<int, std::pair<wstring, Pos>> gMarks;
static bool fixedDoc(const Win& w) { return w.kind == Kind::Edit && w.d.lang == Lang::Cob; }
static size_t textStart(const Win& w, const string& s) {
    if (!fixedDoc(w)) return 0;
    size_t t = s.find('\t');
    return t != string::npos && t < 7 ? t + 1 : std::min<size_t>(7, s.size());
} // behind the sequence number and the indicator
static void indentBlock(Win& w, bool in) {
    if (w.d.ro) return;
    if (!w.hasSel()) w.anc = w.cur;
    Group g(w.d);
    Pos a = w.a(), b = w.b();
    int last = b.c == 0 && b.l > a.l ? b.l - 1 : b.l, n = cfg.tabSize;
    for (int l = a.l; l <= last; l++) {
        const string& s = w.line(l);
        size_t z = textStart(w, s);
        if (fixedDoc(w) && s.size() <= z) continue;
        int o = (int)z;
        if (in) {
            if (!s.empty()) w.d.replace({l, o}, {l, o}, string((size_t)n, ' '), w.cur);
        } else {
            int k = 0;
            while (k < n && z + (size_t)k < s.size() && s[z + (size_t)k] == ' ') k++;
            if (k == 0 && z < s.size() && s[z] == '\t') k = 1;
            if (k) w.d.replace({l, o}, {l, o + k}, "", w.cur);
        }
    }
    w.sel = true;
    w.anc = {a.l, 0};
    w.cur = last + 1 < w.d.lines() ? Pos{last + 1, 0} : Pos{last, (int)w.line(last).size()};
    w.show();
}
static void newLine(Win& w) {
    string ind;
    if (cfg.autoIndent && !w.hasSel()) {
        const string& s = w.line(w.cur.l);
        size_t k = 0;
        if (fixedDoc(w) && s.find_first_of("0123456789*/") < 7) {
            k = textStart(w, s);
            bool note = s.size() > 6 && (s[6] == '*' || s[6] == '/');
            while (!note && k < s.size() && s[k] == ' ') k++;
            if ((int)k <= w.cur.c) ind = string(k, ' ');
        } // below a numbered line or a comment
        else {
            while (k < s.size() && k < (size_t)w.cur.c && (s[k] == ' ' || s[k] == '\t')) k++;
            ind = s.substr(0, k);
        }
    }
    Group g(w.d);
    w.insert("\n" + ind);
}
static void backspace(Win& w) {
    if (w.hasSel()) {
        w.del(w.a(), w.b());
        return;
    }
    Pos c = w.cur;
    if (c.c == 0) {
        if (c.l) w.del({c.l - 1, (int)w.line(c.l - 1).size()}, c);
        return;
    }
    const string& s = w.line(c.l);
    size_t f = s.find_first_not_of(' ');
    int to = c.c - 1;
    if (cfg.autoIndent && c.c > 1 && (f == string::npos || (int)f >= c.c)) { // back to an earlier indent level
        to = 0;
        for (int l = c.l - 1; l >= 0; l--) {
            size_t k = w.line(l).find_first_not_of(" \t");
            if (k != string::npos && (int)k < c.c) {
                to = (int)k;
                break;
            }
        }
    }
    w.del({c.l, to}, c);
}
static void typeChar(Win& w, wchar_t ch) {
    string s = toCp(wstring(1, ch));
    if (s.empty()) return;
    if (w.block && !w.hasSel() && w.cur.c < (int)w.line(w.cur.l).size() && !w.d.ro) {
        Pos q{w.cur.l, w.cur.c + 1};
        w.cur = w.d.replace(w.cur, q, s, w.cur);
        w.want = -1;
        w.show();
        return;
    }
    w.insert(s);
}
static void matchBracket(Win& w) {
    const string& s = w.line(w.cur.l);
    if (w.cur.c >= (int)s.size()) return;
    char c = s[(size_t)w.cur.c];
    const char* p = "()[]{}";
    const char* f = strchr(p, c);
    if (!c || !f) {
        MessageBeep(MB_OK);
        return;
    }
    int k = (int)(f - p), dir = k % 2 ? -1 : 1;
    char o = p[k ^ 1];
    int depth = 0;
    Pos q = w.cur;
    for (;;) {
        const string& t = w.line(q.l);
        if (q.c >= 0 && q.c < (int)t.size()) {
            char x = t[(size_t)q.c];
            if (x == c)
                depth++;
            else if (x == o && --depth == 0) {
                w.to(q, false);
                return;
            }
        }
        q.c += dir;
        if (q.c < 0) {
            if (--q.l < 0) break;
            q.c = (int)w.line(q.l).size() - 1;
        } else if (q.c >= (int)t.size()) {
            if (++q.l >= w.d.lines()) break;
            q.c = 0;
        }
    }
    MessageBeep(MB_OK);
}
static void deleteLine(Win& w) {
    Pos a{w.cur.l, 0}, b = w.cur.l + 1 < w.d.lines() ? Pos{w.cur.l + 1, 0} : Pos{w.cur.l, (int)w.line(w.cur.l).size()};
    if (a == b) {
        if (a.l) w.del({a.l - 1, (int)w.line(a.l - 1).size()}, a);
    } else {
        w.d.brk = true;
        w.del(a, b);
    }
}
static void exec(int cmd);
static int prefixKey(const wchar_t* hint) {
    gStatus = hint;
    gDirty = true;
    for (;;) {
        Ev e = getEvent();
        if (e.t == E::Key && e.vk != VK_CONTROL && e.vk != VK_SHIFT && e.vk != VK_MENU) {
            gStatus.clear();
            gSwallow = true;
            return e.vk;
        }
        if (e.t == E::Down || e.t == E::Close) {
            gQ.push_front(e);
            gStatus.clear();
            return 0;
        }
        if (e.t == E::RunMsg || e.t == E::Drop) gPending.push_back(e);
    }
}
static Pos gBlockStart{-1, 0};
static bool editKey(Win& w, const Ev& e) {
    bool s = e.shift, c = e.ctrl;
    int pg = std::max(1, w.vh() - 1);
    if (e.alt) {
        if (e.vk == VK_BACK) {
            exec(s ? cRedo : cUndo);
            return true;
        }
        return false;
    }
    switch (e.vk) {
    case VK_LEFT:
        if (c)
            w.to(w.prevWord(w.cur), s);
        else if (w.hasSel() && !s)
            w.to(w.a(), false);
        else
            w.to(w.cur.c ? Pos{w.cur.l, w.cur.c - 1} : w.cur.l ? Pos{w.cur.l - 1, (int)w.line(w.cur.l - 1).size()} : w.cur, s);
        return true;
    case VK_RIGHT:
        if (c)
            w.to(w.nextWord(w.cur), s);
        else if (w.hasSel() && !s)
            w.to(w.b(), false);
        else
            w.to(w.cur.c < (int)w.line(w.cur.l).size() ? Pos{w.cur.l, w.cur.c + 1}
                 : w.cur.l + 1 < w.d.lines()           ? Pos{w.cur.l + 1, 0}
                                                       : w.cur,
                 s);
        return true;
    case VK_UP:
        if (c) {
            if (w.top > 0) {
                w.top--;
                if (w.cur.l >= w.top + w.vh()) w.vert(-1, s);
            }
        } else
            w.vert(-1, s);
        return true;
    case VK_DOWN:
        if (c) {
            if (w.top + 1 < w.d.lines()) {
                w.top++;
                if (w.cur.l < w.top) w.vert(1, s);
            }
        } else
            w.vert(1, s);
        return true;
    case VK_PRIOR:
        if (c)
            w.to({0, 0}, s);
        else {
            w.top = std::max(0, w.top - pg);
            w.vert(-pg, s);
        }
        return true;
    case VK_NEXT:
        if (c)
            w.to(w.d.end(), s);
        else {
            w.top = std::min(std::max(0, w.d.lines() - 1), w.top + pg);
            w.vert(pg, s);
        }
        return true;
    case VK_HOME:
        if (c)
            w.to({w.top, 0}, s);
        else {
            size_t f = w.line(w.cur.l).find_first_not_of(" \t");
            int k = f == string::npos ? 0 : (int)f;
            w.to({w.cur.l, w.cur.c == 0 ? k : 0}, s);
        }
        return true;
    case VK_END:
        if (c)
            w.to({std::min(w.top + w.vh(), w.d.lines()) - 1, 0}, s);
        else
            w.to({w.cur.l, (int)w.line(w.cur.l).size()}, s);
        return true;
    case VK_INSERT:
        if (s)
            exec(cPaste);
        else if (c)
            exec(cCopy);
        else
            w.block = !w.block;
        return true;
    case VK_DELETE:
        if (s) {
            exec(cCut);
            return true;
        }
        if (w.hasSel()) {
            w.del(w.a(), w.b());
            return true;
        }
        if (c) return true;
        if (w.cur.c < (int)w.line(w.cur.l).size())
            w.del(w.cur, {w.cur.l, w.cur.c + 1});
        else if (w.cur.l + 1 < w.d.lines())
            w.del(w.cur, {w.cur.l + 1, 0});
        return true;
    case VK_BACK:
        if (c && !w.hasSel())
            w.del(w.prevWord(w.cur), w.cur);
        else
            backspace(w);
        return true;
    case VK_RETURN:
        if (w.kind != Kind::Edit) return true;
        if (c) return true;
        newLine(w);
        return true;
    case VK_TAB:
        if (c) return false;
        if (w.hasSel() && w.a().l != w.b().l) {
            indentBlock(w, !s);
            return true;
        }
        if (s) {
            size_t f = w.line(w.cur.l).find_first_not_of(' ');
            size_t z = f == string::npos ? w.line(w.cur.l).size() : f;
            if (fixedDoc(w)) z = z > 7 ? z - 7 : 0;
            int n = (int)std::min(z, (size_t)cfg.tabSize);
            if (n) {
                Pos k = w.cur;
                w.del({w.cur.l, 0}, {w.cur.l, n});
                w.to({k.l, std::max(0, k.c - n)}, false);
            }
            return true;
        }
        {
            int v = w.vcol(w.cur.l, w.cur.c);
            Group g(w.d);
            w.insert(string((size_t)(!fixedDoc(w) ? cfg.tabSize - v % cfg.tabSize
                                     : v < 7      ? 7 - v
                                                  : cfg.tabSize - (v - 7) % cfg.tabSize),
                            ' '));
        }
        return true;
    default: break;
    }
    if (!c || e.vk < 'A') {
        if (!c || (e.vk != VK_OEM_4)) return false;
    }
    if (cfg.classicKeys) {
        Ev k;
        k.t = E::Key;
        k.shift = s;
        switch (e.vk) {
        case 'E': k.vk = VK_UP; break;
        case 'X': k.vk = VK_DOWN; break;
        case 'S': k.vk = VK_LEFT; break;
        case 'D': k.vk = VK_RIGHT; break;
        case 'R': k.vk = VK_PRIOR; break;
        case 'C': k.vk = VK_NEXT; break;
        case 'A':
            k.vk = VK_LEFT;
            k.ctrl = true;
            break;
        case 'F':
            k.vk = VK_RIGHT;
            k.ctrl = true;
            break;
        case 'W':
            k.vk = VK_UP;
            k.ctrl = true;
            break;
        case 'Z':
            if (!s) {
                k.vk = VK_DOWN;
                k.ctrl = true;
            }
            break;
        case 'V': k.vk = VK_INSERT; break;
        case 'G': k.vk = VK_DELETE; break;
        case 'H': k.vk = VK_BACK; break;
        default: break;
        }
        if (k.vk) {
            k.shift = false;
            return editKey(w, k);
        }
    }
    switch (e.vk) {
    case 'X': exec(cCut); return true;
    case 'C': exec(cCopy); return true;
    case 'V': exec(cPaste); return true;
    case 'A': exec(cSelAll); return true;
    case 'S': exec(cSave); return true;
    case 'Z': exec(s ? cRedo : cUndo); return true;
    case 'F': exec(cFind); return true;
    case 'H': exec(cReplace); return true;
    case 'G': exec(cGoto); return true;
    case 'L': exec(cAgain); return true;
    case 'O': exec(cOpen); return true;
    case 'Y': deleteLine(w); return true;
    case VK_OEM_2:
    case VK_DIVIDE: exec(cComment); return true;
    case 'N': {
        Pos k = w.cur;
        Group g(w.d);
        w.sel = false;
        w.insert("\n");
        w.to(k, false);
        return true;
    }
    case 'T':
        if (w.cur.c >= (int)w.line(w.cur.l).size()) {
            if (w.cur.l + 1 < w.d.lines()) w.del(w.cur, {w.cur.l + 1, 0});
        } else
            w.del(w.cur, w.nextWord(w.cur));
        return true;
    case 'K': {
        int k = prefixKey(L"^K  B start of block  K end  Y delete  H hide  S save  0-9 set marker");
        if (k == 'B')
            gBlockStart = w.cur;
        else if (k == 'K') {
            if (gBlockStart.l >= 0) {
                w.anc = w.d.clamp(gBlockStart);
                w.sel = true;
            }
        } else if (k == 'Y')
            exec(cClear);
        else if (k == 'H')
            w.sel = false;
        else if (k == 'S')
            exec(cSave);
        else if (k == 'I') {
            if (w.hasSel()) indentBlock(w, true);
        } else if (k == 'U') {
            if (w.hasSel()) indentBlock(w, false);
        } else if (k >= '0' && k <= '9')
            gMarks[k] = {w.d.path.empty() ? w.title : w.d.path, w.cur};
        return true;
    }
    case 'Q': {
        int k =
            prefixKey(L"^Q  F find  A replace  Y delete to end of line  R start  C end  [ matching bracket  0-9 go to marker");
        if (k == 'F')
            exec(cFind);
        else if (k == 'A')
            exec(cReplace);
        else if (k == 'Y')
            w.del(w.cur, {w.cur.l, (int)w.line(w.cur.l).size()});
        else if (k == 'R')
            w.to({0, 0}, false);
        else if (k == 'C')
            w.to(w.d.end(), false);
        else if (k == 'S')
            w.to({w.cur.l, 0}, false);
        else if (k == 'D')
            w.to({w.cur.l, (int)w.line(w.cur.l).size()}, false);
        else if (k == VK_OEM_4 || k == VK_OEM_6)
            matchBracket(w);
        else if (k >= '0' && k <= '9' && gMarks.count(k)) {
            auto m = gMarks[k];
            for (auto& q : wins)
                if (q->d.path == m.first || q->title == m.first) {
                    Win* t = q.get();
                    raise(t);
                    t->to(m.second, false);
                    break;
                }
        }
        return true;
    }
    default: return false;
    }
}

// ------------------------------------------------------------ small dialogs --
static void windowList() {
    if (wins.empty()) return;
    Dialog d(L"Window list", 64, 18);
    Ctl& l = d.add(Ctl::List, 3, 2, 58, 12, L"", 11);
    for (size_t i = wins.size(); i-- > 0;) {
        Win* w = wins[i].get();
        l.items.push_back(num(w->no) + L"  " + w->title + (w->d.mod ? L" *" : L""));
    }
    d.button(14, 15, L"O~K~", idOK);
    d.button(27, 15, L"~D~elete", idNo);
    d.button(40, 15, L"Cancel", idCancel);
    int r = d.exec();
    Win* w = wins[wins.size() - 1 - (size_t)d.get(11).sel].get();
    if (r == idOK)
        raise(w);
    else if (r == idNo)
        closeWin(w);
}
static void asciiChart() {
    static int sel = 219;
    Win* ed = editor();
    auto draw = [&] {
        int w = 38, h = 13, x = (W - w) / 2, y = (H - h) / 2;
        gCurX = -1;
        shadow(x, y, w, h);
        fill(x, y, w, h, L' ', 0x70);
        frame(x, y, w, h, 0x7F, true);
        text(x + 12, y, L" ASCII chart ", 0x7F);
        for (int i = 0; i < 256; i++)
            put(x + 3 + i % 32, y + 2 + i / 32, i ? cp437((unsigned char)i) : L' ', i == sel ? 0x2F : 0x1F);
        wchar_t b[80];
        swprintf(b, 80, L"#%d   $%02X", sel, sel);
        text(x + 3, y + 10, b, 0x70);
        text(x + 3, y + 11, ed ? L"Enter inserts it, Esc closes" : L"Esc closes", 0x78);
    };
    Layer l(draw);
    for (;;) {
        Ev e = getEvent();
        int x = (W - 38) / 2 + 3, y = (H - 13) / 2 + 2;
        if (e.t == E::Key) {
            if (e.vk == VK_ESCAPE) return;
            if (e.vk == VK_LEFT) sel = (sel + 255) % 256;
            if (e.vk == VK_RIGHT) sel = (sel + 1) % 256;
            if (e.vk == VK_UP) sel = (sel + 224) % 256;
            if (e.vk == VK_DOWN) sel = (sel + 32) % 256;
            if (e.vk == VK_RETURN && ed) {
                if (sel >= 32 && sel != 127)
                    ed->insert(string(1, (char)sel));
                else {
                    char b[8];
                    snprintf(b, 8, "X\"%02X\"", sel);
                    ed->insert(b);
                }
                return;
            }
        } else if (e.t == E::Char)
            sel = (unsigned char)toCp(wstring(1, e.ch)).c_str()[0];
        else if (e.t == E::Down || e.t == E::Dbl) {
            if (e.x >= x && e.x < x + 32 && e.y >= y && e.y < y + 8) {
                sel = (e.y - y) * 32 + e.x - x;
                if (e.t == E::Dbl && ed) {
                    Ev k;
                    k.t = E::Key;
                    k.vk = VK_RETURN;
                    gQ.push_back(k);
                }
            } else
                return;
        } else if (e.t == E::Close) {
            gQ.push_back(e);
            return;
        } else if (e.t == E::RunMsg || e.t == E::Drop)
            gPending.push_back(e);
    }
}
static void saveSettings();
static void optCompiler() {
    Dialog d(L"Compiler options", 62, 14);
    d.label(3, 2, L"Source format");
    d.add(Ctl::Radio, 3, 3, 26, 1, L"~L~ook at the source", 10).on = cfg.format == 0;
    d.add(Ctl::Radio, 3, 4, 26, 1, L"Fi~x~ed (columns 8-72)", 11).on = cfg.format == 1;
    d.add(Ctl::Radio, 3, 5, 26, 1, L"~F~ree", 12).on = cfg.format == 2;
    d.check(3, 7, L"~C~heck subscripts and positions while running", cfg.checks, 13);
    d.check(3, 8, L"~K~eep the .ASM file", cfg.keepAsm, 14);
    d.button(18, 11, L"O~K~", idOK);
    d.button(32, 11, L"Cancel", idCancel);
    d.def = idOK;
    if (d.exec() != idOK) return;
    cfg.format = d.get(11).on ? 1 : d.get(12).on ? 2 : 0;
    cfg.checks = d.get(13).on;
    cfg.keepAsm = d.get(14).on;
    for (auto& w : wins)
        if (w->kind == Kind::Edit) {
            w->d.newLang();
            w->d.restate(0);
        }
    saveSettings();
}
static void optDirs() {
    Dialog d(L"Directories", 72, 17);
    d.input(3, 3, 66, L"~C~opy files and called programs (folders, separated by ;)", cfg.unitDirs, 10);
    d.input(3, 6, 66, L"COB~6~4.exe (empty: same folder as the IDE, then PATH)", cfg.compiler, 11);
    d.input(3, 9, 66, L"~v~cvars64.bat (empty: find Visual Studio automatically)", cfg.vcvars, 12);
    wstring s = !gEnvDone ? L"Looking for the Microsoft tools..."
                : gEnvOK  ? L"ml64 and link: found"
                          : L"ml64 and link: NOT FOUND";
    d.label(3, 11, s);
    wstring t = findCompiler();
    if (t.size() > 54) t = L"..." + t.substr(t.size() - 51);
    d.label(3, 12, L"COB64: " + (t.empty() ? L"NOT FOUND" : plain(t)));
    d.button(23, 14, L"O~K~", idOK);
    d.button(37, 14, L"Cancel", idCancel);
    if (d.exec() != idOK) return;
    cfg.unitDirs = trim(d.get(10).v);
    cfg.compiler = trim(d.get(11).v);
    wstring v = trim(d.get(12).v);
    if (v != cfg.vcvars || !gEnvOK) {
        cfg.vcvars = v;
        startToolSearch();
    }
    saveSettings();
}
static void resizeScreen();
static void optEnv() {
    Dialog d(L"Environment", 62, 16);
    d.check(3, 2, L"~A~uto-indent", cfg.autoIndent, 10);
    d.check(3, 3, L"~P~ause when a program ends", cfg.pauseRun, 11);
    d.check(3, 4, L"~R~eopen files at start", cfg.restoreFiles, 12);
    d.check(3, 5, L"~W~ordStar keys", cfg.classicKeys, 13);
    d.input(3, 9, 8, L"~T~ab size", num(cfg.tabSize), 14);
    d.input(22, 9, 8, L"~F~ont size", num(cfg.fontPt), 15);
    d.label(33, 9, L"(also Ctrl+mouse wheel)");
    d.button(18, 13, L"O~K~", idOK);
    d.button(32, 13, L"Cancel", idCancel);
    if (d.exec() != idOK) return;
    cfg.autoIndent = d.get(10).on;
    cfg.pauseRun = d.get(11).on;
    cfg.restoreFiles = d.get(12).on;
    cfg.classicKeys = d.get(13).on;
    int t = _wtoi(d.get(14).v.c_str()), f = _wtoi(d.get(15).v.c_str());
    if (t >= 1 && t <= 16) cfg.tabSize = t;
    if (f >= 6 && f <= 40 && f != cfg.fontPt) {
        cfg.fontPt = f;
        makeFont();
        resizeScreen();
    }
    saveSettings();
}
static void info() {
    wstring src = target();
    if (src.empty()) return;
    auto size = [](const wstring& p) {
        WIN32_FILE_ATTRIBUTE_DATA a;
        return GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) ? num(a.nFileSizeLow) + L" bytes"
                                                                          : wstring(L"not built");
    };
    Win* w = findWin(src);
    wstring s = L"Program:  " + src + L"\n";
    if (w) s += L"Source:   " + num(w->d.lines()) + L" lines\n";
    s += L"Assembly: " + size(noExt(src) + L".asm") + L"\nProgram:  " + size(noExt(src) + L".exe") + L"\n\nCompiler: " +
         (findCompiler().empty() ? L"COB64.exe not found" : findCompiler());
    message(L"Information", s);
}
static void moveWin(Win& w) {
    if (w.zoom) zoomWin(w);
    int x = w.x, y = w.y, ww = w.w, hh = w.h;
    gStatus = L"Arrows move, Shift+arrows resize, Enter accepts, Esc cancels";
    for (;;) {
        Ev e = getEvent();
        if (e.t == E::Close || e.t == E::Down) {
            gQ.push_front(e);
            break;
        }
        if (e.t != E::Key) continue;
        if (e.vk == VK_RETURN) break;
        if (e.vk == VK_ESCAPE) {
            w.x = x;
            w.y = y;
            w.w = ww;
            w.h = hh;
            break;
        }
        int dx = e.vk == VK_LEFT ? -1 : e.vk == VK_RIGHT, dy = e.vk == VK_UP ? -1 : e.vk == VK_DOWN;
        if (e.shift) {
            w.w += dx;
            w.h += dy;
        } else {
            w.x += dx;
            w.y += dy;
        }
        fit(w);
        w.show();
    }
    gStatus.clear();
}
static void tile(bool cascade) {
    int n = (int)wins.size();
    if (!n) return;
    if (cascade) {
        for (int i = 0; i < n; i++) {
            Win& w = *wins[(size_t)i];
            w.zoom = false;
            int o = i % std::max(1, H - 10);
            w.x = o;
            w.y = 1 + o;
            w.w = W - o;
            w.h = H - 2 - o;
            fit(w);
            w.show();
        }
        return;
    }
    int cols = 1;
    while ((cols + 1) * (cols + 1) <= n) cols++;
    int k = 0;
    for (int c = 0; c < cols; c++) {
        int rows = n / cols + (c >= cols - n % cols ? 1 : 0), x0 = W * c / cols, x1 = W * (c + 1) / cols;
        for (int r = 0; r < rows; r++) {
            Win& w = *wins[(size_t)(n - 1 - k++)];
            w.zoom = false;
            int y0 = (H - 2) * r / rows, y1 = (H - 2) * (r + 1) / rows;
            w.x = x0;
            w.y = 1 + y0;
            w.w = x1 - x0;
            w.h = y1 - y0;
            fit(w);
            w.show();
        }
    }
}
static bool gQuit = false;
static void exec(int cmd) {
    Win* w = active();
    Win* ed = editor();
    if (cmd >= cRecent0 && cmd < cRecent0 + 6) {
        size_t k = (size_t)(cmd - cRecent0);
        if (k < cfg.recent.size()) {
            wstring p = cfg.recent[k];
            openFile(p);
        }
        return;
    }
    switch (cmd) {
    case cNew: {
        Win* n = newWin(Kind::Edit, noName());
        (void)n;
        break;
    }
    case cOpen: {
        wstring p;
        if (fileDialog(L"Open a file", L"~O~pen", kSources, p)) openFile(p);
        break;
    }
    case cSave:
        if (ed) {
            if (saveWin(ed) && gStatus.empty()) gStatus = ed->title + L" saved";
        }
        break;
    case cSaveAs:
        if (ed) saveAs(ed);
        break;
    case cSaveAll:
        for (size_t i = 0; i < wins.size(); i++)
            if (wins[i]->kind == Kind::Edit && wins[i]->d.mod && !saveWin(wins[i].get())) break;
        break;
    case cChDir: {
        wstring d = gDir;
        if (ask(L"Change directory", L"~D~irectory", d, 60)) {
            d = fullPath(d);
            if (dirExists(d)) {
                if (d.back() != L'\\') d += L'\\';
                gDir = d;
                SetCurrentDirectoryW(d.c_str());
            } else
                message(L"Error", L"Directory not found.", false, true);
        }
        break;
    }
    case cShell: {
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        wstring c = envVar(L"ComSpec");
        if (c.empty()) c = L"cmd.exe";
        vector<wchar_t> b(c.begin(), c.end());
        b.push_back(0);
        wstring env;
        {
            std::lock_guard<std::mutex> g(gEnvLock);
            if (gEnvDone) env = gEnv;
        }
        if (CreateProcessW(nullptr, b.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT,
                           env.empty() ? nullptr : (void*)env.c_str(), gDir.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        break;
    }
    case cExit: {
        saveSettings();
        while (true) {
            Win* m = nullptr;
            for (auto& q : wins)
                if (q->kind == Kind::Edit && q->d.mod) m = q.get();
            if (!m) break;
            raise(m);
            int r = message(L"Information", m->title + L" has been modified. Save?", true);
            if (r == idCancel || (r == idYes && !saveWin(m))) return;
            if (r == idNo) m->d.mod = false;
        }
        if (running() && gRunning &&
            message(L"Exit", L"Your program is still running. Stop it and exit?", true, false, false) != idYes)
            return;
        stopProgram();
        gQuit = true;
        break;
    }
    case cUndo:
        if (ed) {
            Pos c = ed->cur;
            if (ed->d.undo(c)) {
                ed->sel = false;
                ed->cur = c;
                ed->want = -1;
                ed->show();
            } else
                MessageBeep(MB_OK);
        }
        break;
    case cRedo:
        if (ed) {
            Pos c = ed->cur;
            if (ed->d.redo(c)) {
                ed->sel = false;
                ed->cur = c;
                ed->want = -1;
                ed->show();
            } else
                MessageBeep(MB_OK);
        }
        break;
    case cCut:
        if (ed && ed->hasSel()) {
            setClip(ed->d.get(ed->a(), ed->b()));
            ed->d.brk = true;
            ed->del(ed->a(), ed->b());
        }
        break;
    case cCopy:
        if (w && w->hasSel()) setClip(w->d.get(w->a(), w->b()));
        break;
    case cPaste:
        if (ed) {
            string s = getClip();
            if (!s.empty()) {
                Group g(ed->d);
                ed->insert(s);
            }
        }
        break;
    case cClear:
        if (ed && ed->hasSel()) {
            ed->d.brk = true;
            ed->del(ed->a(), ed->b());
        }
        break;
    case cSelAll:
        if (w) {
            w->anc = {0, 0};
            w->cur = w->d.end();
            w->sel = true;
            w->show();
        }
        break;
    case cFind:
        if (w) findDialog(*w, false);
        break;
    case cReplace:
        if (ed) findDialog(*ed, true);
        break;
    case cAgain:
        if (w) {
            if (gFind.what.empty())
                findDialog(*w, false);
            else if (gFind.rep && ed) {
                bool t = gFind.top;
                gFind.top = false;
                doReplace(*ed, false);
                gFind.top = t;
            } else
                doFind(*w, false);
        }
        break;
    case cGoto:
        if (w) {
            wstring s = num(w->cur.l + 1);
            if (ask(L"Go to line number", L"~E~nter new line number", s, 30)) {
                int n = _wtoi(s.c_str());
                if (n > 0) {
                    w->to({n - 1, 0}, false);
                    w->centre();
                }
            }
        }
        break;
    case cProcs:
        if (w) outlineDialog(*w);
        break;
    case cDef:
        if (w) gotoDefinition(*w);
        break;
    case cComment:
        if (ed) toggleComment(*ed);
        break;
    case cNewProg: newFromTemplate(); break;
    case cNextErr: showErr(gErrs.empty() ? 0 : (gErrAt + 1) % gErrs.size()); break;
    case cPrevErr: showErr(gErrs.empty() ? 0 : (gErrAt + gErrs.size() - 1) % gErrs.size()); break;
    case cLastErr:
        if (gLastErrPath.empty())
            message(L"Information", L"There is no error to show.");
        else
            gotoError(gLastErrPath, gLastErrPos.l + 1, gLastErrPos.c, gLastErr);
        break;
    case cRun: runProgram(); break;
    case cStop:
        if (running()) {
            stopProgram();
            gStatus = L"Program stopped";
        }
        break;
    case cParams:
        if (ask(L"Program parameters", L"~P~arameters", cfg.params, 60)) saveSettings();
        break;
    case cCompile: {
        wstring s = target();
        if (!s.empty()) compile(s, false, false);
        break;
    }
    case cMake: {
        wstring s = target();
        if (s.empty() || !saveSources()) break;
        if (upToDate(s))
            gStatus = nameOf(noExt(s)) + L".exe is up to date";
        else
            compile(s, false, false);
        break;
    }
    case cPrimary: {
        wstring p;
        if (fileDialog(L"Primary file", L"~O~K", cfg.primary.empty() ? kSources : cfg.primary, p)) {
            if (fileExists(p)) {
                cfg.primary = p;
                gStatus = L"Primary file: " + nameOf(p);
                buildMenus();
                saveSettings();
            } else
                message(L"Error", L"File not found.", false, true);
        }
        break;
    }
    case cClrPrimary:
        cfg.primary.clear();
        buildMenus();
        gStatus = L"Primary file cleared";
        saveSettings();
        break;
    case cAsm: viewAsm(); break;
    case cInfo: info(); break;
    case cUser:
        if (running() && gRunWnd) {
            ShowWindow(gRunWnd, SW_RESTORE);
            SetForegroundWindow(gRunWnd);
        } else
            gStatus = L"No program window is open";
        break;
    case cOutput: showOutput(); break;
    case cAscii: asciiChart(); break;
    case cOptComp: optCompiler(); break;
    case cOptDir: optDirs(); break;
    case cOptEnv: optEnv(); break;
    case cTile: tile(false); break;
    case cCascade: tile(true); break;
    case cCloseAll:
        while (!wins.empty() && closeWin(active())) {
        }
        break;
    case cMove:
        if (w) moveWin(*w);
        break;
    case cZoom:
        if (w) zoomWin(*w);
        break;
    case cNext:
        if (wins.size() > 1) {
            auto p = std::move(wins.back());
            wins.pop_back();
            wins.insert(wins.begin(), std::move(p));
        }
        break;
    case cPrev:
        if (wins.size() > 1) {
            auto p = std::move(wins.front());
            wins.erase(wins.begin());
            wins.push_back(std::move(p));
        }
        break;
    case cClose:
        if (w) closeWin(w);
        break;
    case cList: windowList(); break;
    case cHelp: showHelp(L"Contents", kContents); break;
    case cKeys: showHelp(L"Keyboard", kKeysText); break;
    case cIndex: helpIndex(); break;
    case cTopic: {
        string q = w ? w->wordAt() : "";
        if (!topicFor(q)) helpIndex();
        break;
    }
    case cAbout:
        message(L"About", wstring(kTitle) + L"\n\nVersion:  " + kVersion + L"\nCreated:  " + kCreated + L"\nAuthor:   " +
                              kAuthor + L"\n\nA Turbo Pascal style environment for the COB64 compiler.");
        break;
    case cMenu: {
        int c = menuLoop(0, false);
        if (c) exec(c);
        break;
    }
    default: break;
    }
}

// ------------------------------------------------------------------- mouse --
static void mouseDown(const Ev& e) {
    if (e.y == 0) {
        for (size_t i = 0; i < gMenus.size(); i++)
            if (e.x >= gMenus[i].x - 1 && e.x <= gMenus[i].x + hotLen(gMenus[i].t)) {
                int c = menuLoop((int)i, true);
                if (c) exec(c);
                return;
            }
        return;
    }
    if (e.y == H - 1) {
        int c = hintAt(e.x);
        if (c) exec(c);
        return;
    }
    Win* w = nullptr;
    for (size_t i = wins.size(); i-- > 0;) {
        Win* q = wins[i].get();
        if (e.x >= q->x && e.x < q->x + q->w && e.y >= q->y && e.y < q->y + q->h) {
            w = q;
            break;
        }
    }
    if (!w) return;
    bool was = w == active();
    raise(w);
    gDirty = true;
    int mx = e.x - w->x, my = e.y - w->y;
    auto track = [&](const std::function<void(const Ev&)>& f) {
        for (;;) {
            Ev m = getEvent();
            if (m.t == E::Up) return;
            if (m.t == E::Close) {
                gQ.push_back(m);
                return;
            }
            if (m.t == E::Move)
                f(m);
            else if (m.t == E::RunMsg || m.t == E::Drop)
                gPending.push_back(m);
        }
    };
    if (my == 0) {
        if (mx >= 2 && mx <= 4) {
            if (was && e.t == E::Down) closeWin(w);
            return;
        }
        if ((was && mx >= w->w - 5 && mx <= w->w - 3) || e.t == E::Dbl) {
            zoomWin(*w);
            return;
        }
        if (w->zoom) return;
        track([&](const Ev& m) {
            w->x = m.x - mx;
            w->y = m.y;
            fit(*w);
        });
        return;
    }
    if (my == w->h - 1 && mx == w->w - 1) {
        if (!w->zoom)
            track([&](const Ev& m) {
                w->w = m.x - w->x + 1;
                w->h = m.y - w->y + 1;
                fit(*w);
                w->show();
            });
        return;
    }
    if (mx == w->w - 1) {
        int bh = w->h - 2, pg = std::max(1, w->vh() - 1);
        if (my == 1) {
            Ev k;
            k.t = E::Key;
            k.vk = VK_UP;
            k.ctrl = true;
            editKey(*w, k);
        } else if (my == bh) {
            Ev k;
            k.t = E::Key;
            k.vk = VK_DOWN;
            k.ctrl = true;
            editKey(*w, k);
        } else {
            auto go = [&](int yy) {
                int p = std::max(0, std::min(yy - w->y - 2, bh - 3));
                w->to({bh > 3 ? (int)((long long)p * (w->d.lines() - 1) / (bh - 3)) : 0, 0}, false);
                w->centre();
            };
            int p = w->d.lines() > 1 ? (int)((long long)w->cur.l * (bh - 3) / (w->d.lines() - 1)) : 0;
            if (my - 2 == p)
                track([&](const Ev& m) { go(m.y); });
            else {
                Ev k;
                k.t = E::Key;
                k.vk = my - 2 < p ? VK_PRIOR : VK_NEXT;
                (void)pg;
                editKey(*w, k);
            }
        }
        return;
    }
    if (my == w->h - 1) {
        if (mx >= 20 && mx < w->w - 2) {
            int bw = w->w - 22, p = mx - 20;
            w->left = std::max(0, p == 0 ? w->left - 1 : p == bw - 1 ? w->left + 1 : (p - 1) * 200 / std::max(1, bw - 3));
        }
        return;
    }
    if (mx == 0) return;
    auto at = [&](const Ev& m) {
        int l = std::max(0, std::min(w->top + m.y - w->y - 1, w->d.lines() - 1));
        return Pos{l, w->idx(l, std::max(0, w->left + m.x - w->x - 1))};
    };
    w->err.clear();
    w->errLine = -1;
    if (e.t == E::Dbl) {
        Pos p = at(e);
        const string& s = w->line(p.l);
        int i = p.c, j = p.c;
        while (i > 0 && isWord(s[(size_t)i - 1])) i--;
        while (j < (int)s.size() && isWord(s[(size_t)j])) j++;
        w->to({p.l, i}, false);
        w->anc = {p.l, i};
        w->cur = {p.l, j};
        w->sel = i != j;
        return;
    }
    if (e.shift) {
        w->to(at(e), true);
    } else {
        w->to(at(e), false);
        w->anc = w->cur;
    }
    bool first = !e.shift;
    track([&](const Ev& m) {
        Pos p = at(m);
        if (first) {
            if (p == w->cur) return;
            w->anc = w->cur;
            w->sel = true;
            first = false;
        }
        if (m.y <= w->y && w->top > 0) p.l = std::max(0, w->top - 1);
        if (m.y >= w->y + w->h - 1) p.l = std::min(w->d.lines() - 1, w->top + w->vh());
        w->to(p, true);
    });
}

// ---------------------------------------------------------------- settings --
static wstring iniPath() {
    wstring d = envVar(L"APPDATA");
    if (d.empty()) return dirOf(gExe) + L"COBIDE.INI";
    d += L"\\COBIDE";
    CreateDirectoryW(d.c_str(), nullptr);
    return d + L"\\COBIDE.INI";
}
static void saveSettings() {
    wstring s;
    auto put1 = [&](const wchar_t* k, const wstring& v) { s += wstring(k) + L"=" + v + L"\r\n"; };
    put1(L"checks", num(cfg.checks));
    put1(L"format", num(cfg.format));
    put1(L"keepasm", num(cfg.keepAsm));
    put1(L"indent", num(cfg.autoIndent));
    put1(L"pause", num(cfg.pauseRun));
    put1(L"wordstar", num(cfg.classicKeys));
    put1(L"reopen", num(cfg.restoreFiles));
    put1(L"tab", num(cfg.tabSize));
    put1(L"font", num(cfg.fontPt));
    put1(L"unitdirs", cfg.unitDirs);
    put1(L"compiler", cfg.compiler);
    put1(L"vcvars", cfg.vcvars);
    put1(L"params", cfg.params);
    put1(L"primary", cfg.primary);
    put1(L"dir", gDir);
    WINDOWPLACEMENT wp{};
    wp.length = sizeof wp;
    if (GetWindowPlacement(gWnd, &wp)) {
        RECT r = wp.rcNormalPosition;
        put1(L"window", num(r.left) + L"," + num(r.top) + L"," + num(r.right) + L"," + num(r.bottom) + L"," +
                            num(wp.showCmd == SW_SHOWMAXIMIZED));
    }
    for (size_t i = cfg.recent.size(); i-- > 0;) put1(L"recent", cfg.recent[i]);
    for (auto& w : wins)
        if (w->kind == Kind::Edit && !w->d.path.empty()) {
            const RECT r = w->zoom ? w->back : RECT{w->x, w->y, w->w, w->h};
            put1(L"file", num(w->zoom) + L"," + num(r.left) + L"," + num(r.top) + L"," + num(r.right) + L"," + num(r.bottom) +
                              L"," + num(w->cur.l) + L"," + num(w->cur.c) + L"," + num(w->top) + L"|" + w->d.path);
        }
    writeFile(iniPath(), narrow(s, CP_UTF8));
}
static vector<wstring> gReopen;
static wstring gPlace;
static void loadSettings() {
    string t;
    if (!readFile(iniPath(), t)) return;
    wstring s = widen(t, CP_UTF8);
    size_t a = 0;
    while (a < s.size()) {
        size_t b = s.find(L'\n', a);
        if (b == wstring::npos) b = s.size();
        wstring l = trim(s.substr(a, b - a));
        a = b + 1;
        size_t q = l.find(L'=');
        if (q == wstring::npos) continue;
        wstring k = l.substr(0, q), v = l.substr(q + 1);
        int n = _wtoi(v.c_str());
        if (k == L"checks")
            cfg.checks = n != 0;
        else if (k == L"format")
            cfg.format = n == 1 || n == 2 ? n : 0;
        else if (k == L"keepasm")
            cfg.keepAsm = n != 0;
        else if (k == L"indent")
            cfg.autoIndent = n != 0;
        else if (k == L"pause")
            cfg.pauseRun = n != 0;
        else if (k == L"wordstar")
            cfg.classicKeys = n != 0;
        else if (k == L"reopen")
            cfg.restoreFiles = n != 0;
        else if (k == L"tab")
            cfg.tabSize = std::max(1, std::min(n, 16));
        else if (k == L"font")
            cfg.fontPt = std::max(6, std::min(n, 40));
        if (k == L"unitdirs")
            cfg.unitDirs = v;
        else if (k == L"compiler")
            cfg.compiler = v;
        else if (k == L"vcvars")
            cfg.vcvars = v;
        else if (k == L"params")
            cfg.params = v;
        else if (k == L"primary")
            cfg.primary = v;
        else if (k == L"dir") {
            if (dirExists(v)) gDir = v;
        } else if (k == L"window")
            gPlace = v;
        else if (k == L"recent")
            cfg.recent.insert(cfg.recent.begin(), v);
        else if (k == L"file")
            gReopen.push_back(v);
    }
}
static void reopenFiles() {
    for (const wstring& v : gReopen) {
        size_t b = v.find(L'|');
        if (b == wstring::npos) continue;
        int n[8] = {};
        const wchar_t* p = v.c_str();
        for (int i = 0; i < 8; i++) {
            n[i] = _wtoi(p);
            p = wcschr(p, L',');
            if (!p) break;
            p++;
        }
        vector<wstring> keep = cfg.recent;
        Win* w = openFile(v.substr(b + 1), true);
        cfg.recent = keep;
        if (!w) continue;
        w->zoom = n[0] != 0;
        if (w->zoom)
            w->back = {n[1], n[2], n[3], n[4]};
        else {
            w->x = n[1];
            w->y = n[2];
            w->w = n[3];
            w->h = n[4];
        }
        fit(*w);
        w->to({n[5], n[6]}, false);
        w->top = std::max(0, std::min(n[7], w->d.lines() - 1));
        w->show();
    }
    buildMenus();
}
static void checkOutside() { // files changed by another program
    for (size_t i = 0; i < wins.size(); i++) {
        Win* w = wins[i].get();
        if (w->kind != Kind::Edit || w->d.path.empty() || !w->d.mtime) continue;
        unsigned long long t = fileTime(w->d.path);
        if (!t || t == w->d.mtime) continue;
        w->d.mtime = t;
        if (message(L"File changed",
                    w->title + L" was changed by another program. Reload it?" +
                        (w->d.mod ? L" Your own changes to it will be lost." : L""),
                    true, false, false) == idYes) {
            Pos c = w->cur;
            w->d.load(w->d.path);
            w->sel = false;
            w->to(c, false);
        } else
            w->d.mod = true;
    }
}

// -------------------------------------------------------------- main window --
static void resizeScreen() {
    RECT r;
    GetClientRect(gWnd, &r);
    W = std::max(76, (int)(r.right / gCw));
    H = std::max(24, (int)(r.bottom / gCh));
    gBuf.assign((size_t)(W * H), Cell{L' ', 0x07});
    for (auto& w : wins) {
        fit(*w);
        w->show();
    }
    gDirty = true;
}
static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    static int lx = -1, ly = -1;
    auto mouse = [&](E t) {
        Ev e = mkEv(t);
        int px = GET_X_LPARAM(lp), py = GET_Y_LPARAM(lp);
        e.x = px < 0 ? -1 : px / gCw;
        e.y = py < 0 ? -1 : py / gCh;
        lx = e.x;
        ly = e.y;
        gQ.push_back(e);
    };
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (!gBuf.empty()) paint(dc, ps.rcPaint);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED && gFont) resizeScreen();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* i = (MINMAXINFO*)lp;
        RECT r{0, 0, 76 * gCw, 24 * gCh};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        i->ptMinTrackSize = {r.right - r.left, r.bottom - r.top};
        return 0;
    }
    case 0x02E0: {
        if (!gWnd) return 0;
        gDpi = HIWORD(wp);
        makeFont();
        RECT* r = (RECT*)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        resizeScreen();
        return 0;
    } // WM_DPICHANGED
    case WM_TIMER:
        gBlink = !gBlink;
        cursorRect(gCurX, gCurY);
        if (gRunning && !running()) {
            gRunning = false;
            gDirty = true;
        }
        return 0;
    case WM_SETFOCUS:
        gBlink = true;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_KILLFOCUS: InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_ACTIVATEAPP:
        if (wp) gQ.push_back(mkEv(E::Active));
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        if (wp == VK_CONTROL || wp == VK_SHIFT || wp == VK_MENU) return 0;
        if (m == WM_SYSKEYDOWN && (wp == VK_SPACE)) break;
        Ev e = mkEv(E::Key);
        e.vk = (int)wp;
        gBlink = true;
        if (m == WM_SYSKEYDOWN && wp == VK_F4) {
            e.t = E::Close;
        }
        if (e.ctrl && e.alt && ((wp >= 'A' && wp <= 'Z') || (wp >= '0' && wp <= '9') || wp >= VK_OEM_1)) return 0; // AltGr
        gQ.push_back(e);
        return 0;
    }
    case WM_SYSKEYUP: return 0;
    case WM_SYSCHAR:
        if (wp == VK_SPACE) break;
        return 0;
    case WM_CHAR: {
        wchar_t c = (wchar_t)wp;
        if (c >= 0xD800 && c <= 0xDFFF) return 0;
        if (c < 32 || c == 127) return 0;
        Ev e = mkEv(E::Char);
        e.ch = c;
        gQ.push_back(e);
        return 0;
    }
    case WM_LBUTTONDOWN:
        SetCapture(h);
        mouse(E::Down);
        return 0;
    case WM_LBUTTONDBLCLK:
        SetCapture(h);
        mouse(E::Dbl);
        return 0;
    case WM_LBUTTONUP:
        ReleaseCapture();
        mouse(E::Up);
        return 0;
    case WM_MOUSEMOVE:
        if ((wp & MK_LBUTTON) && (GET_X_LPARAM(lp) / gCw != lx || GET_Y_LPARAM(lp) / gCh != ly)) mouse(E::Move);
        return 0;
    case WM_MOUSEWHEEL: {
        Ev e = mkEv(E::Wheel);
        e.d = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1;
        gQ.push_back(e);
        return 0;
    }
    case WM_DROPFILES: {
        HDROP d = (HDROP)wp;
        UINT n = DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; i++) {
            wchar_t b[2048];
            if (DragQueryFileW(d, i, b, 2048)) {
                Ev e;
                e.t = E::Drop;
                e.s = b;
                gQ.push_back(e);
            }
        }
        DragFinish(d);
        return 0;
    }
    case WM_COPYDATA: {
        const COPYDATASTRUCT* c = (const COPYDATASTRUCT*)lp;
        if (c->dwData != 1 && c->dwData != 2) return 0;
        Ev e;
        e.t = E::RunMsg;
        e.vk = (int)c->dwData;
        e.s = widen(string((const char*)c->lpData, c->cbData));
        gQ.push_back(e);
        PostMessageW(h, WM_NULL, 0, 0);
        return 1;
    }
    case WM_APP + 1: {
        Ev e;
        e.t = E::Build;
        gQ.push_back(e);
        return 0;
    }
    case WM_APP + 2: gDirty = true; return 0;
    case WM_QUERYENDSESSION: // logging off: ask about unsaved files first
        for (auto& w : wins)
            if (w->kind == Kind::Edit && w->d.mod) {
                Ev e;
                e.t = E::Close;
                gQ.push_back(e);
                SetForegroundWindow(h);
                return FALSE;
            }
        saveSettings();
        return TRUE;
    case WM_CLOSE: {
        Ev e;
        e.t = E::Close;
        gQ.push_back(e);
        return 0;
    }
    default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}
static void handle(const Ev& e) {
    Win* w = active();
    switch (e.t) {
    case E::Key: {
        if (w && w->errLine >= 0 && w->kind == Kind::Edit) {
            w->err.clear();
            w->errLine = -1;
        }
        gStatus.clear();
        if (e.vk == VK_F10) {
            exec(cMenu);
            return;
        }
        if (e.alt && !e.ctrl) {
            if (e.vk == 'X') {
                exec(cExit);
                return;
            }
            if (e.vk == '0') {
                exec(cList);
                return;
            }
            if (e.vk >= '1' && e.vk <= '9') {
                for (auto& q : wins)
                    if (q->no == e.vk - '0') {
                        raise(q.get());
                        return;
                    }
                return;
            }
            for (size_t i = 0; i < gMenus.size(); i++)
                if (hotKey(gMenus[i].t) == e.vk) {
                    int c = menuLoop((int)i, true);
                    if (c) exec(c);
                    return;
                }
        }
        int c = 0;
        bool a = e.alt, k = e.ctrl, s = e.shift;
        switch (e.vk) {
        case VK_F1: c = k ? cTopic : s ? cIndex : cHelp; break;
        case VK_F2: c = k ? cStop : cSave; break;
        case VK_F3: c = a ? cClose : k ? cNone : cOpen; break;
        case VK_F5: c = a ? cUser : k ? cMove : cZoom; break;
        case VK_F6: c = s ? cPrev : cNext; break;
        case VK_F9: c = a ? cCompile : k ? cRun : s ? cAsm : cMake; break;
        case VK_F4:
            if (k) c = cClose;
            break;
        case VK_F8: c = s ? cPrevErr : cNextErr; break;
        case VK_F11: c = cProcs; break;
        case VK_F12: c = cDef; break;
        case VK_TAB:
            if (k) c = s ? cPrev : cNext;
            break;
        default: break;
        }
        if (c) {
            exec(c);
            return;
        }
        if (w && e.vk == VK_ESCAPE) {
            if (w->kind == Kind::Help)
                closeWin(w);
            else
                w->sel = false;
            return;
        }
        if (w)
            editKey(*w, e);
        else if (k && (e.vk == 'O' || e.vk == 'N'))
            exec(e.vk == 'O' ? cOpen : cNew);
        return;
    }
    case E::Char:
        if (w) {
            if (w->kind == Kind::Edit) typeChar(*w, e.ch);
        }
        return;
    case E::Down:
    case E::Dbl:
        gStatus.clear();
        mouseDown(e);
        return;
    case E::Wheel:
        if (e.ctrl) {
            int f = std::max(6, std::min(40, cfg.fontPt + e.d));
            if (f != cfg.fontPt) {
                cfg.fontPt = f;
                makeFont();
                resizeScreen();
            }
        } else if (w) {
            w->top = std::max(0, std::min(w->top - e.d * 3, std::max(0, w->d.lines() - 1)));
        }
        return;
    case E::Close: exec(cExit); return;
    case E::RunMsg: onRunMsg(e); return;
    case E::Drop: openFile(e.s); return;
    case E::Active: checkOutside(); return;
    default: return;
    }
}
int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    {
        wchar_t b[2048];
        GetModuleFileNameW(nullptr, b, 2048);
        gExe = b;
    }
    const wchar_t* cl = GetCommandLineW();
    if (const wchar_t* r = wcsstr(cl, L" --run ")) return runner(r + 7);
    {
        wchar_t b[2048];
        GetCurrentDirectoryW(2048, b);
        gDir = b;
        if (gDir.back() != L'\\') gDir += L'\\';
    }
    wstring startDir = gDir;
    if (HMODULE u = GetModuleHandleW(L"user32.dll")) {
        typedef BOOL(WINAPI * Fn)(HANDLE);
        Fn f = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(u, "SetProcessDpiAwarenessContext")));
        if (!f || !f((HANDLE)-4)) SetProcessDPIAware();
    }
    loadSettings();
    buildMenus();
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"COBIDE64";
    RegisterClassW(&wc);
    {
        HDC dc = GetDC(nullptr);
        gDpi = GetDeviceCaps(dc, LOGPIXELSY);
        ReleaseDC(nullptr, dc);
    }
    gWnd = CreateWindowW(L"COBIDE64", kTitle, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 900, 640, nullptr, nullptr, inst,
                         nullptr);
    if (HMODULE u = GetModuleHandleW(L"user32.dll")) {
        typedef UINT(WINAPI * Fn)(HWND);
        Fn f = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(u, "GetDpiForWindow")));
        if (f)
            if (UINT q = f(gWnd)) gDpi = (int)q;
    }
    makeFont();
    RECT r{0, 0, 100 * gCw, 34 * gCh};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(gWnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    if (!gPlace.empty()) {
        WINDOWPLACEMENT wp{};
        wp.length = sizeof wp;
        int mx = 0;
        RECT& q = wp.rcNormalPosition;
        if (swscanf(gPlace.c_str(), L"%ld,%ld,%ld,%ld,%d", &q.left, &q.top, &q.right, &q.bottom, &mx) == 5 &&
            q.right - q.left > 200 && MonitorFromRect(&q, MONITOR_DEFAULTTONULL)) {
            wp.showCmd = SW_HIDE;
            SetWindowPlacement(gWnd, &wp);
            if (mx) show = SW_SHOWMAXIMIZED;
        }
    }
    ShowWindow(gWnd, show);
    DragAcceptFiles(gWnd, TRUE);
    SetTimer(gWnd, 1, 530, nullptr);
    resizeScreen();
    gLayers.push_back(drawDesktop);
    startToolSearch();
    int n = 0;
    LPWSTR* av = CommandLineToArgvW(cl, &n);
    bool any = false;
    if (cfg.restoreFiles && n <= 1) reopenFiles();
    for (int i = 1; i < n; i++) {
        wstring p = av[i];
        if (extOf(p).empty()) p += L".CBL";
        if (p.size() < 2 || (p[1] != L':' && p[0] != L'\\')) p = startDir + p;
        any = openFile(p) || any;
    }
    LocalFree(av);
    if (wins.empty()) {
        newWin(Kind::Edit, noName());
    }
    while (!gQuit) {
        if (!gPending.empty()) {
            Ev e = gPending.front();
            gPending.erase(gPending.begin());
            handle(e);
            gDirty = true;
            continue;
        }
        handle(getEvent(true));
    }
    saveSettings();
    if (gEnvThread.joinable()) gEnvThread.detach();
    ShowWindow(gWnd, SW_HIDE);
    ExitProcess(0);
}
