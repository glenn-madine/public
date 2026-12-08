// AwkIDE.cpp -- main window of AwkIDE, an IDE for awk programs that runs
// mawk.exe (or gawk.exe / awk.exe).
//
//   +--------------------------+------------------+
//   | Program (editor)         | Input            |
//   |                          +------------------+
//   |                          | Output           |
//   +--------------------------+------------------+
//   | Messages (run log, errors: double-click)    |
//   +---------------------------------------------+
//
// The panes are separated by splitters dragged with the mouse; their
// positions, the window placement, the run options and the editor settings
// are kept in %USERPROFILE%\AwkIDE_Storage\AwkIDE.ini.

#include "AwkIDE.h"
#include "AwkLex.h"

#include <shlobj.h>
#include <windowsx.h>

#include <algorithm>

namespace {

const wchar_t kMainClass[] = L"AwkIDE.Main";
const size_t kMaxOutputChars = 8000000;
const size_t kMaxMessages = 20000;

// ------------------------------------------------------------------ state

HWND g_hwnd = nullptr;
HWND g_editor = nullptr, g_gutter = nullptr, g_input = nullptr, g_output = nullptr;
HWND g_msgList = nullptr, g_toolbar = nullptr, g_status = nullptr;
HWND g_lastFocus = nullptr;
HMENU g_mruMenu = nullptr;
HFONT g_uiFont = nullptr, g_uiBold = nullptr;
int g_uiFontH = 16;

std::wstring g_filePath;  // empty: untitled
bool g_dirty = false;
bool g_loading = false;   // setting the editor's text: not a user edit
bool g_crlf = true;       // line endings to save the program with

// Layout, computed by Layout() and used for painting and splitter dragging.
RECT g_rcProgHdr, g_rcInputHdr, g_rcOutputHdr, g_rcMsgHdr;
RECT g_rcSplitV, g_rcSplitH, g_rcSplitMsg, g_rcInputArea;
int g_workTop = 0, g_workBottom = 0, g_workWidth = 0, g_upperBottom = 0;
int g_drag = 0;  // 1 vertical splitter, 2 input/output, 3 messages

// Messages pane
enum MsgKind { MK_INFO, MK_RUN, MK_OK, MK_ERROR, MK_WARN, MK_STDERR };
struct MsgItem {
    std::wstring text;
    int line;  // program line to jump to, or -1
    MsgKind kind;
};
std::vector<MsgItem> g_msgs;
int g_msgWidest = 0;

// Current run
bool g_running = false;
bool g_auxRun = false;       // --version / --help: no program, no error jumping
std::string g_carry[2];      // bytes of an incomplete UTF-8 character
bool g_pendingCR[2] = {false, false};
std::wstring g_errLine;      // stderr text not yet ended by a newline
size_t g_outChars = 0;
bool g_outTruncated = false;
int g_firstErrorLine = -1;
std::wstring g_outStatus = L"";
std::wstring g_interpName;   // e.g. "mawk": its own messages start "mawk:"

// Find / Replace
UINT g_findMsg = 0;
HWND g_findDlg = nullptr;
FINDREPLACEW g_fr;
wchar_t g_findWhat[256] = L"";
wchar_t g_replWith[256] = L"";
bool g_matchCase = false, g_wholeWord = false;

// Insert menu.  "\n" starts a new line at the current indentation, "\t" is
// one indent unit, "\x01" is where the caret ends up.
struct Snippet {
    const wchar_t* label;  // nullptr: a separator
    const wchar_t* text;
};
const Snippet kSnippets[] = {
    {L"&BEGIN block", L"BEGIN {\n\t\x01\n}\n"},
    {L"&END block", L"END {\n\t\x01\n}\n"},
    {L"&Rule (pattern and action)", L"/\x01/ {\n\t\n}\n"},
    {L"BEGINFILE block", L"BEGINFILE {\n\t\x01\n}\n"},
    {L"ENDFILE block", L"ENDFILE {\n\t\x01\n}\n"},
    {nullptr, nullptr},
    {L"&function", L"function \x01name(arg,    local) {\n\treturn\n}\n"},
    {L"&if ... else", L"if (\x01) {\n\t\n} else {\n\t\n}"},
    {L"f&or (i = 1; i <= n; i++)", L"for (i = 1; i <= \x01; i++) {\n\t\n}"},
    {L"for (&key in array)", L"for (key in \x01) {\n\t\n}"},
    {L"&while", L"while (\x01) {\n\t\n}"},
    {L"&do ... while", L"do {\n\t\x01\n} while ()"},
    {L"&switch", L"switch (\x01) {\ncase 1:\n\tbreak\ndefault:\n\tbreak\n}"},
    {nullptr, nullptr},
    {L"&printf", L"printf \"%s\\n\", \x01"},
    {L"Read a file with &getline", L"while ((getline line < \x01) > 0) {\n\t\n}\nclose()"},
    {L"Read a &command's output", L"cmd = \"\x01\"\nwhile ((cmd | getline line) > 0) {\n\t\n}\nclose(cmd)"},
    {L"&split into an array", L"n = split(\x01, parts, \",\")\nfor (i = 1; i <= n; i++) {\n\t\n}"},
    {nullptr, nullptr},
    {L"Sum a c&olumn", L"{ sum += $\x01 }\nEND { print sum }\n"},
    {L"Count by &key", L"{ count[$\x01]++ }\nEND {\n\tfor (k in count)\n\t\tprint k, count[k]\n}\n"},
    {L"CSV fields with &FPAT", L"BEGIN { FPAT = \"([^,]*)|(\\\"[^\\\"]+\\\")\" }\n"},
};
const int kSnippetCount = (int)(sizeof kSnippets / sizeof kSnippets[0]);

const wchar_t kSampleProgram[] =
    L"# A first program: count the people in each city, and their average age.\n"
    L"# Press F5 to run it on the text in the Input pane.\n"
    L"\n"
    L"{\n"
    L"    count[$3]++\n"
    L"    age[$3] += $2\n"
    L"}\n"
    L"\n"
    L"END {\n"
    L"    for (city in count)\n"
    L"        printf \"%-4s %d people, average age %.1f\\n\", city, count[city], age[city] / count[city]\n"
    L"}\n";

const wchar_t kSampleInput[] =
    L"alice 30 NY\n"
    L"bob 25 LA\n"
    L"carol 35 NY\n"
    L"dave 40 SF\n"
    L"erin 28 LA\n";

// ------------------------------------------------------------------ helpers

std::wstring DlgText(HWND d, int id) {
    HWND c = GetDlgItem(d, id);
    const int n = GetWindowTextLengthW(c);
    std::wstring s((size_t)n + 1, L'\0');
    GetWindowTextW(c, &s[0], n + 1);
    s.resize((size_t)n);
    return s;
}

std::wstring ToCRLF(const std::wstring& lf) {
    std::wstring r;
    for (wchar_t c : ToLF(lf)) {
        if (c == L'\n') r.push_back(L'\r');
        r.push_back(c);
    }
    return r;
}

std::vector<std::wstring> NonBlankLines(const std::wstring& s) {
    std::vector<std::wstring> out;
    for (const std::wstring& ln : SplitLines(s)) {
        std::wstring t = Trim(ln);
        if (!t.empty()) out.push_back(t);
    }
    return out;
}

std::wstring FormatDuration(ULONGLONG ms) {
    wchar_t buf[64];
    if (ms < 1000)
        swprintf(buf, 64, L"%llu ms", ms);
    else
        swprintf(buf, 64, L"%.2f s", (double)ms / 1000.0);
    return buf;
}

std::wstring FormatExitCode(DWORD code) {
    wchar_t buf[32];
    if (code >= 0xC0000000u)  // an exception code such as 0xC0000005
        swprintf(buf, 32, L"0x%08lX", (unsigned long)code);
    else
        swprintf(buf, 32, L"%lu", (unsigned long)code);
    return buf;
}

std::wstring TimeStamp() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t buf[32];
    swprintf(buf, 32, L"[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
    return buf;
}

HWND FocusedPane() {
    HWND f = GetFocus();
    if (f == g_input || f == g_output || f == g_editor) return f;
    return g_editor;
}

std::wstring DisplayName() { return g_filePath.empty() ? std::wstring(L"Untitled") : FileNamePart(g_filePath); }

// ------------------------------------------------------------------ fonts

void CreateUiFonts() {
    if (g_uiFont) DeleteObject(g_uiFont);
    if (g_uiBold) DeleteObject(g_uiBold);
    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof ncm;
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, g_dpi);
    g_uiFont = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW bold = ncm.lfMessageFont;
    bold.lfWeight = FW_SEMIBOLD;
    g_uiBold = CreateFontIndirectW(&bold);
    HDC dc = GetDC(nullptr);
    HGDIOBJ old = SelectObject(dc, g_uiFont);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    g_uiFontH = tm.tmHeight;
    SelectObject(dc, old);
    ReleaseDC(nullptr, dc);
}

void ApplyUiFonts() {
    if (g_toolbar) {
        SendMessageW(g_toolbar, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        SendMessageW(g_toolbar, TB_AUTOSIZE, 0, 0);
    }
    if (g_status) SendMessageW(g_status, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    if (g_msgList) {
        SendMessageW(g_msgList, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        SendMessageW(g_msgList, LB_SETITEMHEIGHT, 0, g_uiFontH + DpiScale(4));
    }
}

// ------------------------------------------------------------------ messages pane

void AddMessage(MsgKind kind, const std::wstring& text, int line = -1) {
    if (!g_msgList || g_msgs.size() >= kMaxMessages) return;
    std::wstring t = (kind == MK_RUN || kind == MK_OK) ? TimeStamp() + text : text;
    g_msgs.push_back(MsgItem{t, line, kind});
    const int idx = (int)SendMessageW(g_msgList, LB_ADDSTRING, 0, (LPARAM)t.c_str());
    if (idx < 0) return;
    SendMessageW(g_msgList, LB_SETITEMDATA, idx, (LPARAM)(g_msgs.size() - 1));
    HDC dc = GetDC(g_msgList);
    HGDIOBJ old = SelectObject(dc, g_uiFont);
    RECT r = {0, 0, 0, 0};
    DrawTextW(dc, t.c_str(), (int)t.size(), &r, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX | DT_EXPANDTABS);
    SelectObject(dc, old);
    ReleaseDC(g_msgList, dc);
    if (r.right + DpiScale(16) > g_msgWidest) {
        g_msgWidest = r.right + DpiScale(16);
        SendMessageW(g_msgList, LB_SETHORIZONTALEXTENT, g_msgWidest, 0);
    }
    SendMessageW(g_msgList, LB_SETTOPINDEX, idx, 0);
}

void ClearMessages() {
    SendMessageW(g_msgList, LB_RESETCONTENT, 0, 0);
    g_msgs.clear();
    g_msgWidest = 0;
    SendMessageW(g_msgList, LB_SETHORIZONTALEXTENT, 0, 0);
}

COLORREF KindColor(MsgKind k) {
    switch (k) {
        case MK_RUN: return RGB(40, 70, 140);
        case MK_OK: return RGB(0, 120, 60);
        case MK_ERROR: return RGB(190, 0, 0);
        case MK_WARN: return RGB(170, 95, 0);
        case MK_STDERR: return RGB(60, 60, 60);
        default: return RGB(90, 90, 90);
    }
}

void CopyMessages(bool all) {
    std::wstring text;
    if (all) {
        for (const MsgItem& m : g_msgs) text += m.text + L"\r\n";
    } else {
        const int sel = (int)SendMessageW(g_msgList, LB_GETCURSEL, 0, 0);
        if (sel < 0) return;
        const size_t i = (size_t)SendMessageW(g_msgList, LB_GETITEMDATA, sel, 0);
        if (i < g_msgs.size()) text = g_msgs[i].text;
    }
    if (text.empty() || !OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* p = GlobalLock(h)) {
            memcpy(p, text.c_str(), bytes);
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        } else {
            GlobalFree(h);
        }
    }
    CloseClipboard();
}

void JumpToMessage(int row) {
    if (row < 0) return;
    const size_t i = (size_t)SendMessageW(g_msgList, LB_GETITEMDATA, row, 0);
    if (i < g_msgs.size() && g_msgs[i].line > 0) EditorGoToLine(g_msgs[i].line);
}

// ------------------------------------------------------------------ title, status, headers

std::wstring InputSummary() {
    std::wstring s;
    switch (g_set.inputMode) {
        case 1: {
            const std::vector<std::wstring> f = NonBlankLines(g_set.files);
            if (f.empty())
                s = L"from files (none listed: see Run Options)";
            else if (f.size() == 1)
                s = L"from " + FileNamePart(f[0]) + L" (this pane is not used)";
            else
                s = L"from " + std::to_wstring(f.size()) + L" files (this pane is not used)";
            break;
        }
        case 2:
            s = L"none: standard input is empty (this pane is not used)";
            break;
        default:
            s = L"the text below is the program's input";
            break;
    }
    if (!g_set.fs.empty()) s += L"   \u00B7   -F " + g_set.fs;
    const size_t vars = NonBlankLines(g_set.vars).size();
    if (vars) s += L"   \u00B7   " + std::to_wstring(vars) + (vars == 1 ? L" variable" : L" variables");
    return s;
}

void UpdateTitle() {
    std::wstring t = DisplayName() + (g_dirty ? L" *" : L"") + L" - " + AWKIDE_NAME;
    SetWindowTextW(g_hwnd, t.c_str());
    InvalidateRect(g_hwnd, &g_rcProgHdr, FALSE);
}

void SetDirty(bool d) {
    if (g_dirty == d) return;
    g_dirty = d;
    UpdateTitle();
}

void UpdateCaretStatus() {
    int col = 1;
    const int ln = EditorCaretLine(&col);
    const std::wstring s = L"Ln " + std::to_wstring(ln) + L", Col " + std::to_wstring(col);
    SendMessageW(g_status, SB_SETTEXTW, 0, (LPARAM)s.c_str());
}

void UpdateInterpreterStatus() {
    const std::wstring exe = ResolveInterpreter(g_set.interpreter);
    const std::wstring s = exe.empty() ? std::wstring(L"No interpreter found (Tools > Settings)") : exe;
    SendMessageW(g_status, SB_SETTEXTW, 1, (LPARAM)s.c_str());
}

void UpdateFormatStatus() {
    const std::wstring s = std::wstring(L"UTF-8  \u00B7  ") + (g_crlf ? L"CRLF" : L"LF");
    SendMessageW(g_status, SB_SETTEXTW, 3, (LPARAM)s.c_str());
}

void UpdateRunUi() {
    SendMessageW(g_toolbar, TB_ENABLEBUTTON, IDM_RUN, MAKELONG(!g_running, 0));
    SendMessageW(g_toolbar, TB_ENABLEBUTTON, IDM_STOP, MAKELONG(g_running, 0));
    const std::wstring s = g_running ? std::wstring(L"Running...") : (g_outStatus.empty() ? L"Ready" : g_outStatus);
    SendMessageW(g_status, SB_SETTEXTW, 2, (LPARAM)s.c_str());
    InvalidateRect(g_hwnd, &g_rcOutputHdr, FALSE);
}

void UpdateInputLook() {
    // A greyed Input pane shows that its text is not what the program reads.
    SendMessageW(g_input, EM_SETBKGNDCOLOR, 0, g_set.inputMode == 0 ? GetSysColor(COLOR_WINDOW) : RGB(236, 236, 236));
    InvalidateRect(g_hwnd, &g_rcInputHdr, FALSE);
}

void PaintHeader(HDC dc, const RECT& r, const std::wstring& title, const std::wstring& detail) {
    HBRUSH bg = CreateSolidBrush(RGB(231, 235, 242));
    FillRect(dc, &r, bg);
    DeleteObject(bg);
    RECT line = {r.left, r.bottom - 1, r.right, r.bottom};
    HBRUSH lb = CreateSolidBrush(RGB(205, 211, 222));
    FillRect(dc, &line, lb);
    DeleteObject(lb);
    SetBkMode(dc, TRANSPARENT);
    RECT tr = r;
    tr.left += DpiScale(8);
    tr.right -= DpiScale(6);
    HGDIOBJ old = SelectObject(dc, g_uiBold);
    SetTextColor(dc, RGB(30, 45, 70));
    RECT measure = tr;
    DrawTextW(dc, title.c_str(), (int)title.size(), &measure, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextW(dc, title.c_str(), (int)title.size(), &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    if (!detail.empty()) {
        SelectObject(dc, g_uiFont);
        SetTextColor(dc, RGB(85, 92, 105));
        tr.left = measure.right + DpiScale(12);
        DrawTextW(dc, detail.c_str(), (int)detail.size(), &tr,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectObject(dc, old);
}

void PaintMain(HWND h) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    // Splitter gaps (the children cover everything else).
    HBRUSH face = GetSysColorBrush(COLOR_BTNFACE);
    FillRect(dc, &g_rcSplitV, face);
    FillRect(dc, &g_rcSplitH, face);
    FillRect(dc, &g_rcSplitMsg, face);
    PaintHeader(dc, g_rcProgHdr, L"Program", DisplayName() + (g_dirty ? L"   (modified)" : L""));
    PaintHeader(dc, g_rcInputHdr, L"Input", InputSummary());
    PaintHeader(dc, g_rcOutputHdr, L"Output", g_running ? std::wstring(L"running...") : g_outStatus);
    PaintHeader(dc, g_rcMsgHdr, L"Messages", L"double-click an error to go to its line");
    EndPaint(h, &ps);
}

// ------------------------------------------------------------------ layout

int Clamp(int v, int lo, int hi) {
    if (hi < lo) hi = lo;
    return v < lo ? lo : (v > hi ? hi : v);
}

void Layout() {
    if (!g_editor) return;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    RECT tb = {0, 0, 0, 0}, sb = {0, 0, 0, 0};
    GetWindowRect(g_toolbar, &tb);
    GetWindowRect(g_status, &sb);
    const int top = tb.bottom - tb.top;
    const int bottom = rc.bottom - (sb.bottom - sb.top);
    const int W = rc.right;
    const int H = std::max(0, bottom - top);
    const int gap = DpiScale(5);
    const int hdr = g_uiFontH + DpiScale(8);
    const int minPane = hdr + DpiScale(40);

    const int msgH = Clamp(H * g_set.splitMsg / 1000, minPane, H - 2 * minPane - gap);
    const int upperBottom = bottom - msgH - gap;
    const int leftW = Clamp(W * g_set.splitV / 1000, DpiScale(220), W - DpiScale(180) - gap);
    const int rx = leftW + gap;
    const int rightH = std::max(0, upperBottom - top);
    const int inputH = Clamp(rightH * g_set.splitH / 1000, minPane, rightH - minPane - gap);

    g_workTop = top;
    g_workBottom = bottom;
    g_workWidth = W;
    g_upperBottom = upperBottom;

    g_rcProgHdr = {0, top, leftW, top + hdr};
    g_rcSplitV = {leftW, top, rx, upperBottom};
    g_rcInputHdr = {rx, top, W, top + hdr};
    g_rcInputArea = {rx, top, W, top + inputH};
    g_rcSplitH = {rx, top + inputH, W, top + inputH + gap};
    g_rcOutputHdr = {rx, top + inputH + gap, W, top + inputH + gap + hdr};
    g_rcSplitMsg = {0, upperBottom, W, upperBottom + gap};
    g_rcMsgHdr = {0, upperBottom + gap, W, upperBottom + gap + hdr};

    const int gw = GutterWidth();
    HDWP dw = BeginDeferWindowPos(6);
    auto place = [&dw](HWND h, int x, int y, int w, int hh) {
        if (dw) dw = DeferWindowPos(dw, h, nullptr, x, y, std::max(0, w), std::max(0, hh), SWP_NOZORDER | SWP_NOACTIVATE);
    };
    place(g_gutter, 0, top + hdr, gw, upperBottom - top - hdr);
    place(g_editor, gw, top + hdr, leftW - gw, upperBottom - top - hdr);
    place(g_input, rx, top + hdr, W - rx, inputH - hdr);
    place(g_output, rx, g_rcOutputHdr.bottom, W - rx, upperBottom - g_rcOutputHdr.bottom);
    place(g_msgList, 0, g_rcMsgHdr.bottom, W, bottom - g_rcMsgHdr.bottom);
    if (dw) EndDeferWindowPos(dw);
    InvalidateRect(g_hwnd, nullptr, FALSE);
    RefreshGutter();
}

void LayoutStatusParts() {
    int parts[4];
    parts[0] = DpiScale(130);
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    const int rest = std::max<int>(rc.right - parts[0], DpiScale(300));
    parts[1] = parts[0] + rest * 55 / 100;
    parts[2] = parts[1] + rest * 30 / 100;
    parts[3] = -1;
    SendMessageW(g_status, SB_SETPARTS, 4, (LPARAM)parts);
}

// ------------------------------------------------------------------ files

void RebuildMruMenu() {
    while (GetMenuItemCount(g_mruMenu) > 0) DeleteMenu(g_mruMenu, 0, MF_BYPOSITION);
    if (g_set.mru.empty()) {
        AppendMenuW(g_mruMenu, MF_STRING | MF_GRAYED, IDM_MRU_FIRST, L"(none)");
        return;
    }
    for (size_t i = 0; i < g_set.mru.size() && i <= (size_t)(IDM_MRU_LAST - IDM_MRU_FIRST); ++i) {
        std::wstring label = L"&" + std::to_wstring((i + 1) % 10) + L"  ";
        for (wchar_t c : g_set.mru[i]) {
            if (c == L'&') label += L"&";
            label.push_back(c);
        }
        AppendMenuW(g_mruMenu, MF_STRING, IDM_MRU_FIRST + (UINT)i, label.c_str());
    }
}

void AddMru(const std::wstring& path) {
    std::vector<std::wstring>& m = g_set.mru;
    m.erase(std::remove_if(m.begin(), m.end(), [&](const std::wstring& p) { return EqualsNoCase(p, path); }), m.end());
    m.insert(m.begin(), path);
    if (m.size() > (size_t)(IDM_MRU_LAST - IDM_MRU_FIRST + 1)) m.resize((size_t)(IDM_MRU_LAST - IDM_MRU_FIRST + 1));
    RebuildMruMenu();
}

const wchar_t kAwkFilter[] = L"awk programs (*.awk)\0*.awk\0Text files (*.txt)\0*.txt\0All files (*.*)\0*.*\0";
const wchar_t kTextFilter[] = L"Text files (*.txt;*.csv;*.log)\0*.txt;*.csv;*.log\0All files (*.*)\0*.*\0";

bool AskOpenPath(const wchar_t* filter, const wchar_t* title, std::wstring& path) {
    wchar_t buf[MAX_PATH * 4] = L"";
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = (DWORD)(sizeof buf / sizeof buf[0]);
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return false;
    path = buf;
    return true;
}

bool AskSavePath(const wchar_t* filter, const wchar_t* defExt, const std::wstring& suggested, std::wstring& path) {
    wchar_t buf[MAX_PATH * 4];
    lstrcpynW(buf, suggested.c_str(), (int)(sizeof buf / sizeof buf[0]));
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = (DWORD)(sizeof buf / sizeof buf[0]);
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_HIDEREADONLY;
    if (!GetSaveFileNameW(&ofn)) return false;
    path = buf;
    return true;
}

bool SaveProgram(bool saveAs) {
    std::wstring path = g_filePath;
    if (saveAs || path.empty()) {
        if (!AskSavePath(kAwkFilter, L"awk", g_filePath.empty() ? L"program.awk" : g_filePath, path)) return false;
    }
    std::wstring err;
    if (!WriteTextFile(path, GetPaneText(g_editor), g_crlf, err)) {
        MessageBoxW(g_hwnd, (L"Couldn't save " + path + L":\n" + err).c_str(), AWKIDE_NAME, MB_ICONERROR);
        return false;
    }
    g_filePath = path;
    g_set.lastFile = path;
    AddMru(path);
    SetDirty(false);
    UpdateTitle();
    return true;
}

// True when it is fine to replace the current program.
bool ConfirmDiscard() {
    if (!g_dirty) return true;
    const std::wstring q = L"Save the changes to " + DisplayName() + L"?";
    switch (MessageBoxW(g_hwnd, q.c_str(), AWKIDE_NAME, MB_YESNOCANCEL | MB_ICONQUESTION)) {
        case IDYES: return SaveProgram(false);
        case IDNO: return true;
        default: return false;
    }
}

void LoadProgramText(const std::wstring& text) {
    g_loading = true;
    SetPaneText(g_editor, text);
    g_loading = false;
    SetDirty(false);
    UpdateTitle();
    UpdateCaretStatus();
    Layout();  // the gutter may need more digits
}

bool OpenProgram(const std::wstring& path) {
    std::wstring text, err;
    bool hadCrlf = false;
    if (!ReadTextFile(path, text, &hadCrlf, err)) {
        MessageBoxW(g_hwnd, (L"Couldn't open " + path + L":\n" + err).c_str(), AWKIDE_NAME, MB_ICONERROR);
        return false;
    }
    g_filePath = path;
    // Keep the file's own line endings; a file without any gets CRLF.
    g_crlf = hadCrlf || text.find(L'\n') == std::wstring::npos;
    LoadProgramText(text);
    g_set.lastFile = path;
    AddMru(path);
    UpdateFormatStatus();
    SetFocus(g_editor);
    return true;
}

void NewProgram() {
    if (!ConfirmDiscard()) return;
    g_filePath.clear();
    g_set.lastFile.clear();  // next time, start with this empty program
    g_crlf = true;
    LoadProgramText(L"");
    UpdateFormatStatus();
    SetFocus(g_editor);
}

void LoadInputFile(const std::wstring& path) {
    std::wstring text, err;
    if (!ReadTextFile(path, text, nullptr, err)) {
        MessageBoxW(g_hwnd, (L"Couldn't open " + path + L":\n" + err).c_str(), AWKIDE_NAME, MB_ICONERROR);
        return;
    }
    SetPaneText(g_input, text);
    if (g_set.inputMode != 0) {
        g_set.inputMode = 0;
        AddMessage(MK_INFO, L"Input source changed to the Input pane.");
        UpdateInputLook();
    }
    AddMessage(MK_INFO, L"Loaded " + path + L" into the Input pane.");
}

void SavePaneAs(HWND pane, const wchar_t* suggested) {
    std::wstring path;
    if (!AskSavePath(kTextFilter, L"txt", suggested, path)) return;
    std::wstring err;
    if (!WriteTextFile(path, GetPaneText(pane), true, err))
        MessageBoxW(g_hwnd, (L"Couldn't save " + path + L":\n" + err).c_str(), AWKIDE_NAME, MB_ICONERROR);
}

// ------------------------------------------------------------------ running

// Turns a chunk of the child's output bytes into text: UTF-8 when it is valid
// UTF-8, else the ANSI code page; CRLF and lone CR become LF.  A character or
// a CRLF split between chunks is carried over to the next one.
std::wstring DecodeChunk(int which, const std::string& bytes, bool final) {
    std::string& carry = g_carry[which];
    carry += bytes;
    size_t cut = carry.size();
    if (!final) {
        // Keep back an incomplete multi-byte sequence at the end.
        size_t i = carry.size();
        int cont = 0;
        while (i > 0 && cont < 3 && ((unsigned char)carry[i - 1] & 0xC0) == 0x80) {
            --i;
            ++cont;
        }
        if (i > 0) {
            const unsigned char lead = (unsigned char)carry[i - 1];
            const int need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
            if (need > 1 && cont + 1 < need) cut = i - 1;
        }
    }
    const std::string part = carry.substr(0, cut);
    carry.erase(0, cut);
    std::wstring text;
    if (!part.empty()) {
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, part.data(), (int)part.size(), nullptr, 0) > 0) {
            text = Utf8ToWide(part);
        } else {
            const int n = MultiByteToWideChar(CP_ACP, 0, part.data(), (int)part.size(), nullptr, 0);
            text.assign((size_t)n, L'\0');
            if (n > 0) MultiByteToWideChar(CP_ACP, 0, part.data(), (int)part.size(), &text[0], n);
        }
    }
    std::wstring out;
    out.reserve(text.size() + 1);
    size_t i = 0;
    if (g_pendingCR[which]) {
        g_pendingCR[which] = false;
        if (!text.empty() && text[0] == L'\n') ++i;
        out.push_back(L'\n');
    }
    for (; i < text.size(); ++i) {
        if (text[i] != L'\r') {
            out.push_back(text[i]);
        } else if (i + 1 < text.size()) {
            if (text[i + 1] == L'\n') ++i;
            out.push_back(L'\n');
        } else if (final) {
            out.push_back(L'\n');
        } else {
            g_pendingCR[which] = true;  // decided by the next chunk
        }
    }
    return out;
}

void AppendOutput(const std::wstring& text) {
    if (text.empty() || g_outTruncated) return;
    if (g_outChars + text.size() > kMaxOutputChars) {
        AppendPaneText(g_output, text.substr(0, kMaxOutputChars - g_outChars));
        g_outChars = kMaxOutputChars;
        g_outTruncated = true;
        return;
    }
    g_outChars += text.size();
    AppendPaneText(g_output, text);
}

void AddStderrLine(const std::wstring& raw) {
    std::wstring line = raw;
    if (!line.empty() && line.back() == L'\r') line.pop_back();
    if (Trim(line).empty()) return;
    const int ln = g_auxRun ? -1 : awklex::errorLine(line);
    std::wstring low = line;
    CharLowerBuffW(&low[0], (DWORD)low.size());
    // The interpreter's own messages start with its name ("mawk: ...");
    // anything else on stderr is the program's (print > "/dev/stderr").
    const bool fromInterpreter = !g_interpName.empty() && StartsWithNoCase(line, g_interpName + L":");
    MsgKind kind = MK_STDERR;
    if (low.find(L"warning") != std::wstring::npos)
        kind = MK_WARN;
    else if (fromInterpreter || ln > 0 || low.find(L"error") != std::wstring::npos ||
             low.find(L"fatal") != std::wstring::npos)
        kind = MK_ERROR;
    if (ln > 0 && kind == MK_ERROR && g_firstErrorLine < 0) g_firstErrorLine = ln;
    AddMessage(kind, ln > 0 ? L"Line " + std::to_wstring(ln) + L":  " + line : line, ln);
}

void AppendStderr(const std::wstring& text) {
    g_errLine += text;
    size_t start = 0;
    for (;;) {
        const size_t nl = g_errLine.find(L'\n', start);
        if (nl == std::wstring::npos) break;
        AddStderrLine(g_errLine.substr(start, nl - start));
        start = nl + 1;
    }
    g_errLine.erase(0, start);
}

void DrainRun() {
    RunAcknowledge();
    std::string bytes;
    if (RunTake(0, bytes)) AppendOutput(DecodeChunk(0, bytes, false));
    if (RunTake(1, bytes)) AppendStderr(DecodeChunk(1, bytes, false));
}

void ClearOutput() {
    SetPaneText(g_output, L"");
    g_outChars = 0;
    g_outTruncated = false;
}

void BeginRunState(bool aux) {
    g_auxRun = aux;
    g_carry[0].clear();
    g_carry[1].clear();
    g_pendingCR[0] = g_pendingCR[1] = false;
    g_errLine.clear();
    g_firstErrorLine = -1;
    if (g_set.clearOutput || aux) ClearOutput();
    g_outTruncated = false;
    g_outChars = (size_t)PaneTextLength(g_output);
}

bool StartChild(const std::wstring& exe, const std::wstring& cmd, const std::wstring& workDir, bool aux) {
    BeginRunState(aux);
    g_interpName = FileNamePart(exe);
    if (g_interpName.size() > 4 && EqualsNoCase(g_interpName.substr(g_interpName.size() - 4), L".exe"))
        g_interpName.resize(g_interpName.size() - 4);
    AddMessage(MK_RUN, L"Running: " + cmd);
    RunSpec spec{exe, cmd, workDir};
    std::wstring err;
    if (!RunStart(g_hwnd, spec, err)) {
        AddMessage(MK_ERROR, err);
        return false;
    }
    g_running = true;
    g_outStatus.clear();
    UpdateRunUi();
    return true;
}

std::wstring RequireInterpreter() {
    const std::wstring exe = ResolveInterpreter(g_set.interpreter);
    if (exe.empty()) {
        MessageBoxW(g_hwnd,
                    L"AwkIDE couldn't find an awk interpreter.\n\n"
                    L"Put mawk.exe in the same folder as AwkIDE.exe, add it to the PATH, or choose it in "
                    L"Tools > Settings.",
                    AWKIDE_NAME, MB_ICONWARNING);
        AddMessage(MK_ERROR, L"No awk interpreter found. Choose one in Tools > Settings.");
    }
    return exe;
}

void RunProgram() {
    if (g_running || RunActive()) return;
    const std::wstring exe = RequireInterpreter();
    if (exe.empty()) return;
    if (g_set.saveBeforeRun && g_dirty && !g_filePath.empty() && !SaveProgram(false)) return;

    // The editor's text is run (saved or not) from a copy in the storage
    // folder, so line numbers in messages match the editor.  The copy keeps
    // the program's file name, ending in .awk.
    const std::wstring runDir = StorageDir() + L"\\run";
    CreateDirectoryW(runDir.c_str(), nullptr);
    std::wstring progName = g_filePath.empty() ? L"untitled.awk" : FileNamePart(g_filePath);
    if (progName.size() < 4 || !EqualsNoCase(progName.substr(progName.size() - 4), L".awk")) progName += L".awk";
    const std::wstring progPath = runDir + L"\\" + progName;
    std::wstring err;
    if (!WriteTextFile(progPath, GetPaneText(g_editor), false, err)) {
        AddMessage(MK_ERROR, L"Couldn't write " + progPath + L": " + err);
        return;
    }

    std::wstring cmd = awklex::quoteArg(exe);
    if (!Trim(g_set.options).empty()) cmd += L" " + Trim(g_set.options);
    if (!g_set.fs.empty()) cmd += L" -F " + awklex::quoteArg(g_set.fs);
    for (const std::wstring& v : NonBlankLines(g_set.vars)) cmd += L" -v " + awklex::quoteArg(v);
    cmd += L" -f " + awklex::quoteArg(progPath);
    if (!Trim(g_set.operands).empty()) cmd += L" " + Trim(g_set.operands);
    if (g_set.inputMode == 0) {
        const std::wstring inPath = runDir + L"\\input.txt";
        if (!WriteTextFile(inPath, GetPaneText(g_input), false, err)) {
            AddMessage(MK_ERROR, L"Couldn't write " + inPath + L": " + err);
            return;
        }
        cmd += L" " + awklex::quoteArg(inPath);
    } else if (g_set.inputMode == 1) {
        const std::vector<std::wstring> files = NonBlankLines(g_set.files);
        if (files.empty()) AddMessage(MK_WARN, L"No input files are listed in Run Options; standard input is empty.");
        for (const std::wstring& f : files) cmd += L" " + awklex::quoteArg(f);
    }

    std::wstring workDir = Trim(g_set.workDir);
    if (workDir.empty()) workDir = g_filePath.empty() ? runDir : DirPart(g_filePath);
    if (!DirExists(workDir)) {
        AddMessage(MK_WARN, L"The working folder " + workDir + L" doesn't exist; using " + runDir + L".");
        workDir = runDir;
    }
    StartChild(exe, cmd, workDir, false);
}

void RunInterpreterOption(const wchar_t* option) {
    if (g_running || RunActive()) return;
    const std::wstring exe = RequireInterpreter();
    if (exe.empty()) return;
    StartChild(exe, awklex::quoteArg(exe) + L" " + option, StorageDir(), true);
}

void FinishRun(RunDone* d) {
    DrainRun();
    AppendOutput(DecodeChunk(0, std::string(), true));
    AppendStderr(DecodeChunk(1, std::string(), true));
    if (!g_errLine.empty()) {
        AddStderrLine(g_errLine);
        g_errLine.clear();
    }
    const std::wstring took = FormatDuration(d->elapsedMs);
    if (d->stopped) {
        AddMessage(MK_WARN, TimeStamp() + L"Stopped after " + took + L".");
        g_outStatus = L"stopped after " + took;
    } else {
        const std::wstring code = FormatExitCode(d->exitCode);
        AddMessage(d->exitCode == 0 ? MK_OK : MK_ERROR, L"Finished: exit code " + code + L" in " + took + L".");
        g_outStatus = L"exit code " + code + L", " + took;
    }
    if (g_outTruncated)
        AddMessage(MK_WARN, L"The output passed 8 million characters; the rest was not shown.");
    g_running = false;
    UpdateRunUi();
    if (!g_auxRun && !d->stopped && d->exitCode != 0 && g_set.autoJump && g_firstErrorLine > 0)
        EditorGoToLine(g_firstErrorLine);
    delete d;
}

// ------------------------------------------------------------------ dialogs

void EnableFileControls(HWND d) {
    const bool files = IsDlgButtonChecked(d, IDC_IN_FILES) == BST_CHECKED;
    EnableWindow(GetDlgItem(d, IDC_FILES), files);
    EnableWindow(GetDlgItem(d, IDC_ADDFILES), files);
}

void AddFilesToList(HWND d) {
    std::vector<wchar_t> buf(65536, L'\0');
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = d;
    ofn.lpstrFilter = kTextFilter;
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrTitle = L"Add Input Files";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_HIDEREADONLY | OFN_ALLOWMULTISELECT;
    if (!GetOpenFileNameW(&ofn)) return;
    // One file: its full path.  Several: the folder, then each name.
    std::vector<std::wstring> parts;
    for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) parts.push_back(p);
    std::vector<std::wstring> paths;
    if (parts.size() == 1)
        paths.push_back(parts[0]);
    else
        for (size_t i = 1; i < parts.size(); ++i) paths.push_back(parts[0] + L"\\" + parts[i]);
    std::wstring text = DlgText(d, IDC_FILES);
    for (const std::wstring& p : paths) {
        if (!text.empty() && text.back() != L'\n') text += L"\r\n";
        text += p + L"\r\n";
    }
    SetDlgItemTextW(d, IDC_FILES, text.c_str());
}

void BrowseFolder(HWND d, int editId) {
    BROWSEINFOW bi = {};
    bi.hwndOwner = d;
    bi.lpszTitle = L"Choose the folder the program runs in:";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return;
    wchar_t path[MAX_PATH] = L"";
    if (SHGetPathFromIDListW(pidl, path)) SetDlgItemTextW(d, editId, path);
    CoTaskMemFree(pidl);
}

INT_PTR CALLBACK RunOptionsProc(HWND d, UINT m, WPARAM w, LPARAM) {
    switch (m) {
        case WM_INITDIALOG:
            SetDlgItemTextW(d, IDC_FS, g_set.fs.c_str());
            SetDlgItemTextW(d, IDC_VARS, ToCRLF(g_set.vars).c_str());
            SetDlgItemTextW(d, IDC_OPTS, g_set.options.c_str());
            SetDlgItemTextW(d, IDC_OPERANDS, g_set.operands.c_str());
            SetDlgItemTextW(d, IDC_FILES, ToCRLF(g_set.files).c_str());
            SetDlgItemTextW(d, IDC_WORKDIR, g_set.workDir.c_str());
            CheckRadioButton(d, IDC_IN_PANE, IDC_IN_NONE, IDC_IN_PANE + g_set.inputMode);
            EnableFileControls(d);
            return TRUE;
        case WM_COMMAND:
            switch (LOWORD(w)) {
                case IDC_IN_PANE:
                case IDC_IN_FILES:
                case IDC_IN_NONE:
                    EnableFileControls(d);
                    return TRUE;
                case IDC_ADDFILES:
                    AddFilesToList(d);
                    return TRUE;
                case IDC_BROWSEDIR:
                    BrowseFolder(d, IDC_WORKDIR);
                    return TRUE;
                case IDOK:
                    g_set.fs = DlgText(d, IDC_FS);
                    g_set.vars = ToLF(DlgText(d, IDC_VARS));
                    g_set.options = Trim(DlgText(d, IDC_OPTS));
                    g_set.operands = Trim(DlgText(d, IDC_OPERANDS));
                    g_set.files = ToLF(DlgText(d, IDC_FILES));
                    g_set.workDir = Trim(DlgText(d, IDC_WORKDIR));
                    g_set.inputMode = IsDlgButtonChecked(d, IDC_IN_FILES) == BST_CHECKED   ? 1
                                      : IsDlgButtonChecked(d, IDC_IN_NONE) == BST_CHECKED ? 2
                                                                                           : 0;
                    EndDialog(d, IDOK);
                    return TRUE;
                case IDCANCEL:
                    EndDialog(d, IDCANCEL);
                    return TRUE;
                default:
                    break;
            }
            break;
        default:
            break;
    }
    return FALSE;
}

// Settings dialog: the font chosen so far (applied only on OK).
std::wstring s_dlgFace;
int s_dlgSize = 10;

void ShowDlgFont(HWND d) {
    const std::wstring s = s_dlgFace + L", " + std::to_wstring(s_dlgSize) + L" pt";
    SetDlgItemTextW(d, IDC_FONTNAME, s.c_str());
}

void ShowInterpreterInfo(HWND d) {
    const std::wstring text = DlgText(d, IDC_INTERP);
    const std::wstring found = ResolveInterpreter(text);
    std::wstring info;
    if (!found.empty())
        info = L"Will run: " + found;
    else if (Trim(text).empty())
        info = L"Not found. Put mawk.exe beside AwkIDE.exe or on the PATH, or browse to it.";
    else
        info = L"Not found: check the path.";
    SetDlgItemTextW(d, IDC_INTERPINFO, info.c_str());
}

INT_PTR CALLBACK SettingsProc(HWND d, UINT m, WPARAM w, LPARAM) {
    switch (m) {
        case WM_INITDIALOG:
            SetDlgItemTextW(d, IDC_INTERP, g_set.interpreter.c_str());
            ShowInterpreterInfo(d);
            s_dlgFace = g_set.fontFace;
            s_dlgSize = g_set.fontSize;
            ShowDlgFont(d);
            SetDlgItemInt(d, IDC_TABWIDTH, (UINT)g_set.tabWidth, FALSE);
            CheckDlgButton(d, IDC_USESPACES, g_set.useSpaces ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(d, IDC_CLEAROUT, g_set.clearOutput ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(d, IDC_SAVEBEFORE, g_set.saveBeforeRun ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(d, IDC_AUTOJUMP, g_set.autoJump ? BST_CHECKED : BST_UNCHECKED);
            return TRUE;
        case WM_COMMAND:
            switch (LOWORD(w)) {
                case IDC_INTERP:
                    if (HIWORD(w) == EN_CHANGE) ShowInterpreterInfo(d);
                    return TRUE;
                case IDC_DETECT: {
                    const std::wstring found = DetectInterpreter();
                    if (found.empty())
                        MessageBoxW(d, L"No mawk.exe, gawk.exe or awk.exe was found beside AwkIDE.exe or on the PATH.",
                                    AWKIDE_NAME, MB_ICONINFORMATION);
                    else
                        SetDlgItemTextW(d, IDC_INTERP, found.c_str());
                    return TRUE;
                }
                case IDC_BROWSEINTERP: {
                    wchar_t buf[MAX_PATH * 4] = L"";
                    OPENFILENAMEW ofn = {};
                    ofn.lStructSize = sizeof ofn;
                    ofn.hwndOwner = d;
                    ofn.lpstrFilter = L"Programs (*.exe)\0*.exe\0All files (*.*)\0*.*\0";
                    ofn.lpstrFile = buf;
                    ofn.nMaxFile = (DWORD)(sizeof buf / sizeof buf[0]);
                    ofn.lpstrTitle = L"Choose the awk interpreter";
                    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_HIDEREADONLY;
                    if (GetOpenFileNameW(&ofn)) SetDlgItemTextW(d, IDC_INTERP, buf);
                    return TRUE;
                }
                case IDC_CHOOSEFONT: {
                    LOGFONTW lf = {};
                    HDC dc = GetDC(d);
                    lf.lfHeight = -MulDiv(s_dlgSize, GetDeviceCaps(dc, LOGPIXELSY), 72);
                    ReleaseDC(d, dc);
                    lf.lfCharSet = DEFAULT_CHARSET;
                    lstrcpynW(lf.lfFaceName, s_dlgFace.c_str(), LF_FACESIZE);
                    CHOOSEFONTW cf = {};
                    cf.lStructSize = sizeof cf;
                    cf.hwndOwner = d;
                    cf.lpLogFont = &lf;
                    cf.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_NOVERTFONTS | CF_FIXEDPITCHONLY;
                    if (ChooseFontW(&cf)) {
                        s_dlgFace = lf.lfFaceName;
                        s_dlgSize = std::max(6, std::min(48, cf.iPointSize / 10));
                        ShowDlgFont(d);
                    }
                    return TRUE;
                }
                case IDOK: {
                    BOOL ok = FALSE;
                    const UINT tw = GetDlgItemInt(d, IDC_TABWIDTH, &ok, FALSE);
                    if (!ok || tw < 1 || tw > 16) {
                        MessageBoxW(d, L"The tab width must be a number from 1 to 16.", AWKIDE_NAME, MB_ICONWARNING);
                        SetFocus(GetDlgItem(d, IDC_TABWIDTH));
                        return TRUE;
                    }
                    g_set.interpreter = Trim(DlgText(d, IDC_INTERP));
                    g_set.fontFace = s_dlgFace;
                    g_set.fontSize = s_dlgSize;
                    g_set.tabWidth = (int)tw;
                    g_set.useSpaces = IsDlgButtonChecked(d, IDC_USESPACES) == BST_CHECKED;
                    g_set.clearOutput = IsDlgButtonChecked(d, IDC_CLEAROUT) == BST_CHECKED;
                    g_set.saveBeforeRun = IsDlgButtonChecked(d, IDC_SAVEBEFORE) == BST_CHECKED;
                    g_set.autoJump = IsDlgButtonChecked(d, IDC_AUTOJUMP) == BST_CHECKED;
                    EndDialog(d, IDOK);
                    return TRUE;
                }
                case IDCANCEL:
                    EndDialog(d, IDCANCEL);
                    return TRUE;
                default:
                    break;
            }
            break;
        default:
            break;
    }
    return FALSE;
}

INT_PTR CALLBACK GoToProc(HWND d, UINT m, WPARAM w, LPARAM) {
    switch (m) {
        case WM_INITDIALOG:
            SetDlgItemInt(d, IDC_LINE, (UINT)EditorCaretLine(nullptr), FALSE);
            SendDlgItemMessageW(d, IDC_LINE, EM_SETSEL, 0, -1);
            return TRUE;
        case WM_COMMAND:
            if (LOWORD(w) == IDOK) {
                BOOL ok = FALSE;
                const UINT n = GetDlgItemInt(d, IDC_LINE, &ok, FALSE);
                if (ok && n > 0) {
                    EndDialog(d, (INT_PTR)n);
                } else {
                    MessageBeep(MB_ICONWARNING);
                }
                return TRUE;
            }
            if (LOWORD(w) == IDCANCEL) {
                EndDialog(d, 0);
                return TRUE;
            }
            break;
        default:
            break;
    }
    return FALSE;
}

INT_PTR CALLBACK AboutProc(HWND d, UINT m, WPARAM w, LPARAM) {
    switch (m) {
        case WM_INITDIALOG: {
            std::wstring s = std::wstring(AWKIDE_NAME) + L" " + AWKIDE_VERSION + L"\r\n" +
                             L"An integrated development environment for awk programs.\r\n\r\n" +
                             L"Runs mawk.exe, gawk.exe or awk.exe.\r\nAuthor: " + AWKIDE_AUTHOR +
                             L"\r\nBuilt: " + Utf8ToWide(__DATE__) + L"\r\n\r\nSettings folder:\r\n" + StorageDir();
            SetDlgItemTextW(d, IDC_ABOUTTEXT, s.c_str());
            return TRUE;
        }
        case WM_COMMAND:
            if (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL) {
                EndDialog(d, 0);
                return TRUE;
            }
            break;
        default:
            break;
    }
    return FALSE;
}

// ------------------------------------------------------------------ find / replace

void OpenFind(bool replace) {
    if (g_findDlg) {
        DestroyWindow(g_findDlg);
        g_findDlg = nullptr;
    }
    const std::wstring word = EditorWordAtCaret();
    if (!word.empty() && word.find(L'\r') == std::wstring::npos) lstrcpynW(g_findWhat, word.c_str(), 256);
    ZeroMemory(&g_fr, sizeof g_fr);
    g_fr.lStructSize = sizeof g_fr;
    g_fr.hwndOwner = g_hwnd;
    g_fr.lpstrFindWhat = g_findWhat;
    g_fr.wFindWhatLen = 256;
    g_fr.lpstrReplaceWith = g_replWith;
    g_fr.wReplaceWithLen = 256;
    g_fr.Flags = FR_DOWN | (g_matchCase ? FR_MATCHCASE : 0) | (g_wholeWord ? FR_WHOLEWORD : 0);
    g_findDlg = replace ? ReplaceTextW(&g_fr) : FindTextW(&g_fr);
}

void NotFound() {
    const std::wstring s = L"Cannot find \"" + std::wstring(g_findWhat) + L"\".";
    MessageBoxW(g_findDlg ? g_findDlg : g_hwnd, s.c_str(), AWKIDE_NAME, MB_ICONINFORMATION);
}

void OnFindMessage(const FINDREPLACEW* fr) {
    if (fr->Flags & FR_DIALOGTERM) {
        g_findDlg = nullptr;
        return;
    }
    g_matchCase = (fr->Flags & FR_MATCHCASE) != 0;
    g_wholeWord = (fr->Flags & FR_WHOLEWORD) != 0;
    // The Replace dialog has no direction buttons: it always searches down.
    const bool down = (fr->Flags & FR_DOWN) != 0 || (fr->Flags & (FR_REPLACE | FR_REPLACEALL)) != 0;
    if (fr->Flags & FR_FINDNEXT) {
        if (!EditorFind(g_findWhat, down, g_matchCase, g_wholeWord)) NotFound();
    } else if (fr->Flags & FR_REPLACE) {
        EditorReplaceSelection(g_findWhat, g_replWith, g_matchCase);
        if (!EditorFind(g_findWhat, true, g_matchCase, g_wholeWord)) NotFound();
    } else if (fr->Flags & FR_REPLACEALL) {
        const int n = EditorReplaceAll(g_findWhat, g_replWith, g_matchCase, g_wholeWord);
        const std::wstring s = std::to_wstring(n) + (n == 1 ? L" replacement made." : L" replacements made.");
        MessageBoxW(g_findDlg ? g_findDlg : g_hwnd, s.c_str(), AWKIDE_NAME, MB_ICONINFORMATION);
    }
}

void FindNext() {
    if (!g_findWhat[0]) {
        OpenFind(false);
        return;
    }
    if (!EditorFind(g_findWhat, true, g_matchCase, g_wholeWord)) NotFound();
}

// ------------------------------------------------------------------ menus

void BuildDynamicMenus(HWND h) {
    HMENU bar = GetMenu(h);
    // Insert menu, after Edit.
    HMENU insert = CreatePopupMenu();
    for (int i = 0; i < kSnippetCount && IDM_SNIPPET_FIRST + i <= IDM_SNIPPET_LAST; ++i) {
        if (kSnippets[i].label)
            AppendMenuW(insert, MF_STRING, IDM_SNIPPET_FIRST + (UINT)i, kSnippets[i].label);
        else
            AppendMenuW(insert, MF_SEPARATOR, 0, nullptr);
    }
    InsertMenuW(bar, 2, MF_BYPOSITION | MF_POPUP | MF_STRING, (UINT_PTR)insert, L"&Insert");
    // Recent Files, just above Exit in the File menu.
    g_mruMenu = CreatePopupMenu();
    HMENU file = GetSubMenu(bar, 0);
    InsertMenuW(file, IDM_EXIT, MF_BYCOMMAND | MF_POPUP | MF_STRING, (UINT_PTR)g_mruMenu, L"Recent &Files");
    InsertMenuW(file, IDM_EXIT, MF_BYCOMMAND | MF_SEPARATOR, 0, nullptr);
    RebuildMruMenu();
    DrawMenuBar(h);
}

void UpdateMenus(HMENU m) {
    const HWND t = FocusedPane();
    const bool editable = !(GetWindowLongW(t, GWL_STYLE) & ES_READONLY);
    CHARRANGE sel = {0, 0};
    SendMessageW(t, EM_EXGETSEL, 0, (LPARAM)&sel);
    const bool hasSel = sel.cpMax > sel.cpMin;
    auto enable = [m](UINT id, bool on) { EnableMenuItem(m, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED)); };
    enable(IDM_UNDO, editable && SendMessageW(t, EM_CANUNDO, 0, 0));
    enable(IDM_REDO, editable && SendMessageW(t, EM_CANREDO, 0, 0));
    enable(IDM_CUT, editable && hasSel);
    enable(IDM_COPY, hasSel);
    enable(IDM_PASTE, editable && IsClipboardFormatAvailable(CF_UNICODETEXT));
    enable(IDM_RUN, !g_running);
    enable(IDM_STOP, g_running);
    enable(IDM_INTERPVERSION, !g_running);
    enable(IDM_INTERPHELP, !g_running);
    enable(IDM_SAVEOUTPUT, PaneTextLength(g_output) > 0);
}

void ShowContextMenu(HWND src, LPARAM l) {
    POINT pt = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    if (pt.x == -1 && pt.y == -1) {  // from the keyboard: at the caret
        GetCaretPos(&pt);
        ClientToScreen(src, &pt);
    }
    HMENU m = CreatePopupMenu();
    if (src == g_msgList) {
        AppendMenuW(m, MF_STRING, IDM_MSGCOPY, L"&Copy");
        AppendMenuW(m, MF_STRING, IDM_MSGCOPYALL, L"Copy &All");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, IDM_CLEARMESSAGES, L"C&lear");
    } else {
        SetFocus(src);
        AppendMenuW(m, MF_STRING, IDM_UNDO, L"&Undo");
        if (src == g_editor) AppendMenuW(m, MF_STRING, IDM_REDO, L"&Redo");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, IDM_CUT, L"Cu&t");
        AppendMenuW(m, MF_STRING, IDM_COPY, L"&Copy");
        AppendMenuW(m, MF_STRING, IDM_PASTE, L"&Paste");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, IDM_SELECTALL, L"Select &All");
        if (src == g_editor) {
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(m, MF_STRING, IDM_COMMENT, L"Toggle &Comment\tCtrl+/");
            const std::wstring word = EditorWordAtCaret();
            const std::wstring label = word.empty() ? std::wstring(L"awk &Reference\tF1")
                                                    : L"&Reference for \"" + word + L"\"\tF1";
            AppendMenuW(m, MF_STRING, IDM_REFERENCE, label.c_str());
        } else if (src == g_output) {
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(m, MF_STRING, IDM_CLEAROUTPUT, L"C&lear Output");
        }
        UpdateMenus(m);
    }
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(m);
}

// ------------------------------------------------------------------ commands

void ApplySettingsChange() {
    ApplyEditorSettings(g_editor);
    ApplyPaneFont(g_input);
    ApplyPaneFont(g_output);
    UpdateEditorFonts();
    Layout();
    UpdateInterpreterStatus();
    SaveSettings();
}

void OnCommand(HWND h, int id, int code, HWND ctl) {
    if (ctl == g_editor && id == IDC_EDITOR) {
        if (code == EN_CHANGE) {
            if (!g_loading) SetDirty(true);
            ScheduleHighlight(h);
            static int lastGutter = 0;
            const int gw = GutterWidth();
            if (gw != lastGutter) {
                lastGutter = gw;
                Layout();
            }
            RefreshGutter();
        } else if (code == EN_UPDATE || code == EN_VSCROLL) {
            RefreshGutter();
            if (FirstVisibleLineChanged()) ScheduleHighlight(h);
        }
        return;
    }
    if (ctl == g_msgList) {
        if (code == LBN_DBLCLK) JumpToMessage((int)SendMessageW(g_msgList, LB_GETCURSEL, 0, 0));
        return;
    }
    if (ctl == g_input || ctl == g_output) return;

    if (id >= IDM_SNIPPET_FIRST && id < IDM_SNIPPET_FIRST + kSnippetCount) {
        EditorInsertSnippet(kSnippets[id - IDM_SNIPPET_FIRST].text);
        return;
    }
    if (id >= IDM_MRU_FIRST && id <= IDM_MRU_LAST) {
        const size_t i = (size_t)(id - IDM_MRU_FIRST);
        if (i >= g_set.mru.size()) return;
        const std::wstring path = g_set.mru[i];
        if (!FileExists(path)) {
            MessageBoxW(h, (path + L"\nno longer exists; it has been removed from the list.").c_str(), AWKIDE_NAME,
                        MB_ICONINFORMATION);
            g_set.mru.erase(g_set.mru.begin() + (std::ptrdiff_t)i);
            RebuildMruMenu();
            return;
        }
        if (ConfirmDiscard()) OpenProgram(path);
        return;
    }

    const HWND target = FocusedPane();
    switch (id) {
        case IDM_NEW: NewProgram(); break;
        case IDM_OPEN: {
            std::wstring path;
            if (ConfirmDiscard() && AskOpenPath(kAwkFilter, L"Open awk Program", path)) OpenProgram(path);
            break;
        }
        case IDM_SAVE: SaveProgram(false); break;
        case IDM_SAVEAS: SaveProgram(true); break;
        case IDM_OPENINPUT: {
            std::wstring path;
            if (AskOpenPath(kTextFilter, L"Load a File into the Input Pane", path)) LoadInputFile(path);
            break;
        }
        case IDM_SAVEINPUT: SavePaneAs(g_input, L"input.txt"); break;
        case IDM_SAVEOUTPUT: SavePaneAs(g_output, L"output.txt"); break;
        case IDM_EXIT: SendMessageW(h, WM_CLOSE, 0, 0); break;

        case IDM_UNDO: SendMessageW(target, EM_UNDO, 0, 0); break;
        case IDM_REDO: SendMessageW(target, EM_REDO, 0, 0); break;
        case IDM_CUT: SendMessageW(target, WM_CUT, 0, 0); break;
        case IDM_COPY: SendMessageW(target, WM_COPY, 0, 0); break;
        case IDM_PASTE:
            if (target == g_editor)
                PastePlainText(g_editor);
            else
                SendMessageW(target, WM_PASTE, 0, 0);
            break;
        case IDM_SELECTALL: SendMessageW(target, EM_SETSEL, 0, -1); break;
        case IDM_FIND: OpenFind(false); break;
        case IDM_FINDNEXT: FindNext(); break;
        case IDM_REPLACE: OpenFind(true); break;
        case IDM_GOTO: {
            const INT_PTR line = DialogBoxW(g_hInst, MAKEINTRESOURCEW(IDD_GOTO), h, GoToProc);
            if (line > 0) EditorGoToLine((int)line);
            break;
        }
        case IDM_COMMENT: EditorToggleComment(); break;

        case IDM_RUN: RunProgram(); break;
        case IDM_STOP:
            if (g_running) RunStop();
            break;
        case IDM_RUNOPTS:
            if (DialogBoxW(g_hInst, MAKEINTRESOURCEW(IDD_RUNOPTS), h, RunOptionsProc) == IDOK) {
                UpdateInputLook();
                SaveSettings();
            }
            break;
        case IDM_CLEAROUTPUT:
            ClearOutput();
            g_outStatus.clear();
            UpdateRunUi();
            break;
        case IDM_CLEARMESSAGES: ClearMessages(); break;
        case IDM_INTERPVERSION: RunInterpreterOption(L"--version"); break;
        case IDM_INTERPHELP: RunInterpreterOption(L"--help"); break;

        case IDM_SETTINGS:
            if (DialogBoxW(g_hInst, MAKEINTRESOURCEW(IDD_SETTINGS), h, SettingsProc) == IDOK) ApplySettingsChange();
            break;
        case IDM_STORAGE: ShellExecuteW(h, L"open", StorageDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
        case IDM_FOCUSEDITOR: SetFocus(g_editor); break;
        case IDM_FOCUSINPUT: SetFocus(g_input); break;
        case IDM_FOCUSOUTPUT: SetFocus(g_output); break;

        case IDM_REFERENCE: ShowReference(h, GetFocus() == g_editor ? EditorWordAtCaret() : std::wstring()); break;
        case IDM_ABOUT: DialogBoxW(g_hInst, MAKEINTRESOURCEW(IDD_ABOUT), h, AboutProc); break;

        case IDM_MSGCOPY: CopyMessages(false); break;
        case IDM_MSGCOPYALL: CopyMessages(true); break;
        default: break;
    }
}

// ------------------------------------------------------------------ creation

void CreateToolbar(HWND h) {
    g_toolbar = CreateWindowExW(0, TOOLBARCLASSNAMEW, nullptr,
                                WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_LIST | CCS_TOP | CCS_NODIVIDER, 0, 0,
                                0, 0, h, (HMENU)(INT_PTR)IDC_TOOLBAR, g_hInst, nullptr);
    SendMessageW(g_toolbar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(g_toolbar, TB_SETBITMAPSIZE, 0, MAKELPARAM(0, 0));  // text-only buttons
    struct B {
        int id;
        const wchar_t* text;
    };
    const B buttons[] = {{IDM_NEW, L"New"},         {IDM_OPEN, L"Open"},
                         {IDM_SAVE, L"Save"},       {0, nullptr},
                         {IDM_RUN, L"\u25B6  Run"}, {IDM_STOP, L"\u25A0  Stop"},
                         {IDM_RUNOPTS, L"Run Options"}, {0, nullptr},
                         {IDM_FIND, L"Find"},       {IDM_REFERENCE, L"Reference"}};
    std::vector<TBBUTTON> tb;
    for (const B& b : buttons) {
        TBBUTTON t = {};
        if (!b.text) {
            t.fsStyle = BTNS_SEP;
        } else {
            t.iBitmap = I_IMAGENONE;
            t.idCommand = b.id;
            t.fsState = TBSTATE_ENABLED;
            t.fsStyle = BTNS_BUTTON | BTNS_AUTOSIZE;
            t.iString = (INT_PTR)b.text;
        }
        tb.push_back(t);
    }
    SendMessageW(g_toolbar, TB_ADDBUTTONSW, tb.size(), (LPARAM)tb.data());
    SendMessageW(g_toolbar, TB_AUTOSIZE, 0, 0);
}

void CreateChildren(HWND h) {
    CreateUiFonts();
    CreateToolbar(h);
    g_status = CreateWindowExW(0, STATUSCLASSNAMEW, nullptr, WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, 0, 0, 0, 0, h,
                               (HMENU)(INT_PTR)IDC_STATUS, g_hInst, nullptr);
    g_editor = CreateCodeEditor(h, IDC_EDITOR);
    g_gutter = CreateGutter(h, g_editor);
    g_input = CreateTextPane(h, IDC_INPUT, false);
    g_output = CreateTextPane(h, IDC_OUTPUT, true);
    g_msgList = CreateWindowExW(0, L"LISTBOX", nullptr,
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP | LBS_NOTIFY |
                                    LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT,
                                0, 0, 0, 0, h, (HMENU)(INT_PTR)IDC_MESSAGES, g_hInst, nullptr);
    ApplyUiFonts();
    BuildDynamicMenus(h);
    DragAcceptFiles(h, TRUE);
    g_findMsg = RegisterWindowMessageW(FINDMSGSTRINGW);
}

void SaveWindowState(HWND h) {
    WINDOWPLACEMENT wp = {};
    wp.length = sizeof wp;
    if (GetWindowPlacement(h, &wp)) {
        g_set.winX = wp.rcNormalPosition.left;
        g_set.winY = wp.rcNormalPosition.top;
        g_set.winW = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
        g_set.winH = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
        g_set.maximized = (wp.showCmd == SW_SHOWMAXIMIZED) || IsZoomed(h);
    }
}

LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == g_findMsg && g_findMsg != 0) {
        OnFindMessage(reinterpret_cast<const FINDREPLACEW*>(l));
        return 0;
    }
    switch (m) {
        case WM_CREATE:
            g_hwnd = h;
            g_dpi = GetDpiForWindow(h);
            CreateChildren(h);
            return 0;

        case WM_SIZE:
            SendMessageW(g_toolbar, TB_AUTOSIZE, 0, 0);
            SendMessageW(g_status, WM_SIZE, 0, 0);
            LayoutStatusParts();
            Layout();
            return 0;

        case WM_GETMINMAXINFO: {
            MINMAXINFO* mmi = reinterpret_cast<MINMAXINFO*>(l);
            mmi->ptMinTrackSize.x = DpiScale(640);
            mmi->ptMinTrackSize.y = DpiScale(440);
            return 0;
        }

        case WM_DPICHANGED: {
            g_dpi = HIWORD(w);
            const RECT* r = reinterpret_cast<const RECT*>(l);
            CreateUiFonts();
            ApplyUiFonts();
            UpdateEditorFonts();
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            LayoutStatusParts();
            Layout();
            return 0;
        }

        case WM_PAINT:
            PaintMain(h);
            return 0;

        case WM_ERASEBKGND:
            return 1;  // every pixel is painted by PaintMain or a child

        case WM_SETCURSOR:
            if ((HWND)w == h && LOWORD(l) == HTCLIENT) {
                POINT p;
                GetCursorPos(&p);
                ScreenToClient(h, &p);
                if (PtInRect(&g_rcSplitV, p)) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
                if (PtInRect(&g_rcSplitH, p) || PtInRect(&g_rcSplitMsg, p)) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
                    return TRUE;
                }
            }
            break;

        case WM_LBUTTONDOWN: {
            POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            g_drag = PtInRect(&g_rcSplitV, p) ? 1 : PtInRect(&g_rcSplitH, p) ? 2 : PtInRect(&g_rcSplitMsg, p) ? 3 : 0;
            if (g_drag) SetCapture(h);
            return 0;
        }

        case WM_MOUSEMOVE:
            if (g_drag && GetCapture() == h) {
                const int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
                const int H = std::max(1, g_workBottom - g_workTop);
                if (g_drag == 1) {
                    g_set.splitV = Clamp(x * 1000 / std::max(1, g_workWidth), 100, 900);
                } else if (g_drag == 2) {
                    g_set.splitH = Clamp((y - g_workTop) * 1000 / std::max(1, g_upperBottom - g_workTop), 100, 900);
                } else {
                    g_set.splitMsg = Clamp((g_workBottom - y) * 1000 / H, 50, 700);
                }
                Layout();
                UpdateWindow(h);
            }
            return 0;

        case WM_LBUTTONUP:
            if (g_drag) {
                g_drag = 0;
                ReleaseCapture();
            }
            return 0;

        case WM_CAPTURECHANGED:
            g_drag = 0;
            return 0;

        case WM_COMMAND:
            OnCommand(h, LOWORD(w), HIWORD(w), (HWND)l);
            return 0;

        case WM_NOTIFY: {
            const NMHDR* nm = reinterpret_cast<const NMHDR*>(l);
            if (nm->hwndFrom == g_editor && nm->code == EN_SELCHANGE) {
                UpdateCaretStatus();
                RefreshGutter();
            }
            return 0;
        }

        case WM_INITMENUPOPUP:
            UpdateMenus((HMENU)w);
            return 0;

        case WM_CONTEXTMENU: {
            HWND src = (HWND)w;
            if (src == g_editor || src == g_input || src == g_output || src == g_msgList) {
                ShowContextMenu(src, l);
                return 0;
            }
            break;
        }

        case WM_MEASUREITEM: {
            MEASUREITEMSTRUCT* mi = reinterpret_cast<MEASUREITEMSTRUCT*>(l);
            if (mi->CtlID == IDC_MESSAGES) {
                mi->itemHeight = (UINT)(g_uiFontH + DpiScale(4));
                return TRUE;
            }
            break;
        }

        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT* di = reinterpret_cast<const DRAWITEMSTRUCT*>(l);
            if (di->CtlID != IDC_MESSAGES) break;
            if (di->itemID == (UINT)-1) return TRUE;
            const size_t i = (size_t)di->itemData;
            const bool selected = (di->itemState & ODS_SELECTED) != 0;
            FillRect(di->hDC, &di->rcItem, GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));
            if (i < g_msgs.size()) {
                HGDIOBJ old = SelectObject(di->hDC, g_uiFont);
                SetBkMode(di->hDC, TRANSPARENT);
                SetTextColor(di->hDC, selected ? GetSysColor(COLOR_HIGHLIGHTTEXT) : KindColor(g_msgs[i].kind));
                RECT r = di->rcItem;
                r.left += DpiScale(6);
                DrawTextW(di->hDC, g_msgs[i].text.c_str(), (int)g_msgs[i].text.size(), &r,
                          DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_EXPANDTABS);
                SelectObject(di->hDC, old);
            }
            if (di->itemState & ODS_FOCUS) DrawFocusRect(di->hDC, &di->rcItem);
            return TRUE;
        }

        case WM_DROPFILES: {
            HDROP drop = (HDROP)w;
            POINT pt = {0, 0};
            DragQueryPoint(drop, &pt);
            wchar_t path[MAX_PATH * 4] = L"";
            const bool got = DragQueryFileW(drop, 0, path, (UINT)(sizeof path / sizeof path[0])) > 0;
            DragFinish(drop);
            if (!got) return 0;
            SetForegroundWindow(h);
            // Dropped on the Input pane: the program's input.  Anywhere else:
            // a program to edit.
            if (PtInRect(&g_rcInputArea, pt))
                LoadInputFile(path);
            else if (ConfirmDiscard())
                OpenProgram(path);
            return 0;
        }

        case WM_APP_RUNDATA:
            DrainRun();
            return 0;

        case WM_APP_RUNDONE:
            FinishRun(reinterpret_cast<RunDone*>(l));
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(w) == WA_INACTIVE) {
                HWND f = GetFocus();
                if (f && IsChild(h, f)) g_lastFocus = f;
            } else {
                SetFocus(g_lastFocus && IsWindow(g_lastFocus) ? g_lastFocus : g_editor);
            }
            return 0;

        case WM_CLOSE:
            if (!ConfirmDiscard()) return 0;
            if (g_running) {
                RunStop();
                for (int i = 0; i < 40 && RunActive(); ++i) Sleep(50);
            }
            {
                std::wstring err;
                WriteTextFile(StorageDir() + L"\\input.txt", GetPaneText(g_input), false, err);
            }
            SaveWindowState(h);
            SaveSettings();
            DestroyWindow(h);
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
    g_hInst = hInst;
    OleInitialize(nullptr);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    if (!LoadLibraryW(L"Msftedit.dll")) {
        MessageBoxW(nullptr, L"The rich edit control (Msftedit.dll) could not be loaded.", AWKIDE_NAME, MB_ICONERROR);
        return 1;
    }

    const bool firstRun = !FileExists(StorageDir() + L"\\AwkIDE.ini");
    LoadSettings();
    g_dpi = GetDpiForSystem();

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = MainProc;
    wc.hInstance = hInst;
    wc.hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                 GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszMenuName = MAKEINTRESOURCEW(IDR_MAINMENU);
    wc.lpszClassName = kMainClass;
    RegisterClassExW(&wc);
    RegisterEditorClasses();
    RegisterReferenceClass();

    HWND h = CreateWindowExW(0, kMainClass, AWKIDE_NAME, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                             CW_USEDEFAULT, DpiScale(1280), DpiScale(820), nullptr, nullptr, hInst, nullptr);
    if (!h) return 1;
    // Restore the last size and position (SetWindowPlacement keeps it on a
    // monitor that still exists).
    if (g_set.winW > 200 && g_set.winH > 150 && g_set.winX != CW_USEDEFAULT) {
        WINDOWPLACEMENT wp = {};
        wp.length = sizeof wp;
        wp.showCmd = SW_HIDE;
        wp.rcNormalPosition = {g_set.winX, g_set.winY, g_set.winX + g_set.winW, g_set.winY + g_set.winH};
        SetWindowPlacement(h, &wp);
    }
    ShowWindow(h, g_set.maximized ? SW_SHOWMAXIMIZED : nShow);
    UpdateWindow(h);

    // Input pane: the text from last time, or a sample on the first run.
    {
        std::wstring text, err;
        if (firstRun)
            text = kSampleInput;
        else
            ReadTextFile(StorageDir() + L"\\input.txt", text, nullptr, err);
        SetPaneText(g_input, text);
    }
    UpdateInputLook();

    // Program: a file named on the command line, else the last file, else
    // (first run) a sample.
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1) {
        OpenProgram(argv[1]);
    } else if (!g_set.lastFile.empty() && FileExists(g_set.lastFile)) {
        OpenProgram(g_set.lastFile);
    } else if (firstRun) {
        LoadProgramText(kSampleProgram);
    } else {
        LoadProgramText(L"");
    }
    if (argv) LocalFree(argv);

    UpdateTitle();
    UpdateCaretStatus();
    UpdateInterpreterStatus();
    UpdateFormatStatus();
    UpdateRunUi();
    AddMessage(MK_INFO, std::wstring(AWKIDE_NAME) + L" " + AWKIDE_VERSION +
                            L".  F5 runs the program, Shift+F5 stops it, F6 sets the run options, F1 opens the "
                            L"awk reference.");
    const std::wstring exe = ResolveInterpreter(g_set.interpreter);
    if (exe.empty())
        AddMessage(MK_WARN, L"No awk interpreter found yet: put mawk.exe beside AwkIDE.exe, add it to the PATH, "
                            L"or choose one in Tools > Settings.");
    else
        AddMessage(MK_INFO, L"Interpreter: " + exe);
    SetFocus(g_editor);

    HACCEL accel = LoadAcceleratorsW(hInst, MAKEINTRESOURCEW(IDR_ACCEL));
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (g_findDlg && IsDialogMessageW(g_findDlg, &msg)) continue;
        if (TranslateAcceleratorW(h, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    OleUninitialize();
    return (int)msg.wParam;
}
