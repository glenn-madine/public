// Editor.cpp -- the program editor (a RichEdit control with awk syntax
// colouring, auto-indent and a line-number gutter) and the plain-text panes.
//
// Colouring is applied to the lines on screen only, shortly after an edit or
// a scroll.  awk tokens never span lines, so each line is coloured on its
// own (see AwkLex.h).  Formatting changes are kept out of the undo history
// through the Text Object Model's tomSuspend, so Ctrl+Z only undoes edits.

#include "AwkIDE.h"
#include "AwkLex.h"

#include <richole.h>
#include <tom.h>

namespace {

const IID kIID_ITextDocument = {0x8CC497C0, 0xA1DF, 0x11CE, {0x80, 0x98, 0x00, 0xAA, 0x00, 0x47, 0xBE, 0x5D}};
const long kTomSuspend = -9999995;
const long kTomResume = -9999994;
const UINT_PTR kHighlightTimer = 0x4157;
const wchar_t kGutterClass[] = L"AwkIDE.Gutter";

HWND g_ed = nullptr;               // the program editor
HWND g_gut = nullptr;              // its line-number gutter
ITextDocument* g_doc = nullptr;    // TOM interface of the editor
HFONT g_gutterFont = nullptr;
int g_gutterCharW = 8;
int g_lastFirstVisible = -1;       // for the colouring
int g_gutterFirstVisible = -1;     // for the gutter

struct Style {
    COLORREF color;
    bool bold;
};

Style StyleFor(awklex::Kind k) {
    switch (k) {
        case awklex::Keyword:  return {RGB(0, 0, 200), true};
        case awklex::Pattern:  return {RGB(128, 0, 128), true};
        case awklex::Builtin:  return {RGB(0, 110, 140), false};
        case awklex::Variable: return {RGB(150, 75, 0), false};
        case awklex::String:   return {RGB(163, 21, 21), false};
        case awklex::Regex:    return {RGB(128, 0, 170), false};
        case awklex::Number:   return {RGB(9, 120, 80), false};
        case awklex::Comment:  return {RGB(0, 128, 0), false};
        case awklex::Field:    return {RGB(190, 0, 100), true};
        default:               return {RGB(0, 0, 0), false};
    }
}

// Formatting the editor without disturbing the user: no change notices, no
// redraw until done, and nothing recorded in the undo history.
class QuietEdit {
public:
    explicit QuietEdit(HWND h) : h_(h) {
        mask_ = (DWORD)SendMessageW(h_, EM_SETEVENTMASK, 0, 0);
        SendMessageW(h_, WM_SETREDRAW, FALSE, 0);
        suspended_ = (h_ == g_ed && g_doc != nullptr);
        if (suspended_) g_doc->Undo(kTomSuspend, nullptr);
    }
    ~QuietEdit() {
        if (suspended_) g_doc->Undo(kTomResume, nullptr);
        SendMessageW(h_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(h_, nullptr, FALSE);
        SendMessageW(h_, EM_SETEVENTMASK, 0, (LPARAM)mask_);
    }
    QuietEdit(const QuietEdit&) = delete;
    QuietEdit& operator=(const QuietEdit&) = delete;

private:
    HWND h_;
    DWORD mask_ = 0;
    bool suspended_ = false;
};

// ---- small RichEdit wrappers
LONG LineIndex(HWND h, int line) { return (LONG)SendMessageW(h, EM_LINEINDEX, (WPARAM)line, 0); }
LONG LineLength(HWND h, LONG cp) { return (LONG)SendMessageW(h, EM_LINELENGTH, (WPARAM)cp, 0); }
int LineFromChar(HWND h, LONG cp) { return (int)SendMessageW(h, EM_EXLINEFROMCHAR, 0, (LPARAM)cp); }
int LineCount(HWND h) { return (int)SendMessageW(h, EM_GETLINECOUNT, 0, 0); }

CHARRANGE GetSel(HWND h) {
    CHARRANGE cr = {0, 0};
    SendMessageW(h, EM_EXGETSEL, 0, (LPARAM)&cr);
    return cr;
}

void SetSel(HWND h, LONG a, LONG b) {
    CHARRANGE cr = {a, b};
    SendMessageW(h, EM_EXSETSEL, 0, (LPARAM)&cr);
}

std::wstring GetRange(HWND h, LONG a, LONG b) {
    if (b <= a) return std::wstring();
    std::wstring buf((size_t)(b - a) + 1, L'\0');
    TEXTRANGEW tr;
    tr.chrg.cpMin = a;
    tr.chrg.cpMax = b;
    tr.lpstrText = &buf[0];
    LONG n = (LONG)SendMessageW(h, EM_GETTEXTRANGE, 0, (LPARAM)&tr);
    buf.resize(n > 0 ? (size_t)n : 0);
    return buf;
}

void ReplaceSel(HWND h, const std::wstring& text, bool undoable = true) {
    SendMessageW(h, EM_REPLACESEL, undoable ? TRUE : FALSE, (LPARAM)text.c_str());
}

std::wstring IndentUnit() { return g_set.useSpaces ? std::wstring((size_t)g_set.tabWidth, L' ') : std::wstring(L"\t"); }

std::wstring LeadingSpace(const std::wstring& s) {
    size_t i = 0;
    while (i < s.size() && (s[i] == L' ' || s[i] == L'\t')) ++i;
    return s.substr(0, i);
}

// Visual column (0-based) of position `n' in `line', expanding tabs.
int VisualColumn(const std::wstring& line, size_t n) {
    int col = 0;
    for (size_t i = 0; i < n && i < line.size(); ++i)
        col = (line[i] == L'\t') ? (col / g_set.tabWidth + 1) * g_set.tabWidth : col + 1;
    return col;
}

void SetFormat(HWND h, LONG a, LONG b, const Style& st) {
    if (b <= a) return;
    SetSel(h, a, b);
    CHARFORMAT2W cf = {};
    cf.cbSize = sizeof cf;
    cf.dwMask = CFM_COLOR | CFM_BOLD;
    cf.crTextColor = st.color;
    cf.dwEffects = st.bold ? CFE_BOLD : 0;
    SendMessageW(h, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
}

void HighlightLines(int first, int last) {
    if (!g_ed) return;
    const int count = LineCount(g_ed);
    if (first < 0) first = 0;
    if (last >= count) last = count - 1;
    if (last < first) return;

    const CHARRANGE sel = GetSel(g_ed);
    POINT scroll = {0, 0};
    SendMessageW(g_ed, EM_GETSCROLLPOS, 0, (LPARAM)&scroll);
    {
        QuietEdit quiet(g_ed);
        SendMessageW(g_ed, EM_HIDESELECTION, TRUE, 0);
        std::vector<awklex::Span> spans;
        const Style plain = StyleFor(awklex::Plain);
        for (int ln = first; ln <= last; ++ln) {
            const LONG start = LineIndex(g_ed, ln);
            if (start < 0) break;
            const LONG len = LineLength(g_ed, start);
            if (len <= 0) continue;
            const std::wstring text = GetRange(g_ed, start, start + len);
            awklex::lexLine(text.c_str(), (int)text.size(), spans);
            SetFormat(g_ed, start, start + len, plain);
            for (const awklex::Span& sp : spans)
                SetFormat(g_ed, start + sp.start, start + sp.start + sp.len, StyleFor(sp.kind));
        }
        SetSel(g_ed, sel.cpMin, sel.cpMax);
        SendMessageW(g_ed, EM_SETSCROLLPOS, 0, (LPARAM)&scroll);
        SendMessageW(g_ed, EM_HIDESELECTION, FALSE, 0);
    }
}

void CALLBACK HighlightTimerProc(HWND hwnd, UINT, UINT_PTR id, DWORD) {
    KillTimer(hwnd, id);
    HighlightVisible();
}

// Base character format: the editor font in black, everywhere and for new text.
void ApplyBaseFormat(HWND h) {
    CHARFORMAT2W cf = {};
    cf.cbSize = sizeof cf;
    cf.dwMask = CFM_FACE | CFM_SIZE | CFM_COLOR | CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_CHARSET;
    lstrcpynW(cf.szFaceName, g_set.fontFace.c_str(), LF_FACESIZE);
    cf.yHeight = g_set.fontSize * 20;
    cf.crTextColor = RGB(0, 0, 0);
    cf.dwEffects = 0;
    cf.bCharSet = DEFAULT_CHARSET;
    SendMessageW(h, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);
    SendMessageW(h, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);
}

// Width of one character of the editor font, in twips.
LONG CharWidthTwips() {
    HDC dc = GetDC(nullptr);
    const int dpiX = GetDeviceCaps(dc, LOGPIXELSX), dpiY = GetDeviceCaps(dc, LOGPIXELSY);
    HFONT f = CreateFontW(-MulDiv(g_set.fontSize, dpiY, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN,
                          g_set.fontFace.c_str());
    HGDIOBJ old = SelectObject(dc, f);
    SIZE sz = {0, 0};
    GetTextExtentPoint32W(dc, L"0000000000", 10, &sz);
    SelectObject(dc, old);
    DeleteObject(f);
    ReleaseDC(nullptr, dc);
    return (LONG)MulDiv(sz.cx, 1440, dpiX * 10);
}

void ApplyTabStops(HWND h) {
    PARAFORMAT2 pf = {};
    pf.cbSize = sizeof pf;
    pf.dwMask = PFM_TABSTOPS;
    pf.cTabCount = MAX_TAB_STOPS;
    const LONG step = CharWidthTwips() * g_set.tabWidth;
    for (int i = 0; i < MAX_TAB_STOPS; ++i) pf.rgxTabs[i] = step * (i + 1);
    const CHARRANGE sel = GetSel(h);
    SetSel(h, 0, -1);
    SendMessageW(h, EM_SETPARAFORMAT, 0, (LPARAM)&pf);
    SetSel(h, sel.cpMin, sel.cpMax);
}

void CreateGutterFont() {
    if (g_gutterFont) DeleteObject(g_gutterFont);
    g_gutterFont = CreateFontW(-MulDiv(g_set.fontSize, (int)g_dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               FIXED_PITCH | FF_MODERN, g_set.fontFace.c_str());
    HDC dc = GetDC(nullptr);
    HGDIOBJ old = SelectObject(dc, g_gutterFont);
    SIZE sz = {0, 0};
    GetTextExtentPoint32W(dc, L"0000000000", 10, &sz);
    SelectObject(dc, old);
    ReleaseDC(nullptr, dc);
    g_gutterCharW = sz.cx > 0 ? (sz.cx + 9) / 10 : 8;
}

// ---- keyboard handling for the editor

struct LineBlock {
    LONG start, end;  // from the start of the first line to the end of the last
    int first, last;
};

LineBlock SelectedLines() {
    const CHARRANGE sel = GetSel(g_ed);
    LineBlock b;
    b.first = LineFromChar(g_ed, sel.cpMin);
    b.last = LineFromChar(g_ed, sel.cpMax);
    // A selection that ends at the very start of a line does not include it.
    if (b.last > b.first && sel.cpMax == LineIndex(g_ed, b.last)) --b.last;
    b.start = LineIndex(g_ed, b.first);
    const LONG lastStart = LineIndex(g_ed, b.last);
    b.end = lastStart + LineLength(g_ed, lastStart);
    return b;
}

std::vector<std::wstring> SplitOnCR(const std::wstring& s) {
    std::vector<std::wstring> lines(1);
    for (wchar_t c : s) {
        if (c == L'\r' || c == L'\n')
            lines.emplace_back();
        else
            lines.back().push_back(c);
    }
    return lines;
}

void ReplaceBlock(const LineBlock& b, const std::vector<std::wstring>& lines) {
    std::wstring text;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i) text.push_back(L'\r');
        text += lines[i];
    }
    SetSel(g_ed, b.start, b.end);
    ReplaceSel(g_ed, text);
    SetSel(g_ed, b.start, b.start + (LONG)text.size());
}

std::wstring Outdented(const std::wstring& line) {
    if (!line.empty() && line[0] == L'\t') return line.substr(1);
    size_t n = 0;
    while (n < line.size() && n < (size_t)g_set.tabWidth && line[n] == L' ') ++n;
    return line.substr(n);
}

void HandleTab(bool shift) {
    const CHARRANGE sel = GetSel(g_ed);
    const int l1 = LineFromChar(g_ed, sel.cpMin), l2 = LineFromChar(g_ed, sel.cpMax);
    if (!shift && (l1 == l2 || sel.cpMin == sel.cpMax)) {
        // Insert one indent unit (spaces up to the next tab stop).
        if (g_set.useSpaces) {
            const LONG start = LineIndex(g_ed, l1);
            const std::wstring before = GetRange(g_ed, start, sel.cpMin);
            const int col = VisualColumn(before, before.size());
            ReplaceSel(g_ed, std::wstring((size_t)(g_set.tabWidth - col % g_set.tabWidth), L' '));
        } else {
            ReplaceSel(g_ed, L"\t");
        }
        return;
    }
    // Indent or outdent every selected line as one undo step.
    const LineBlock b = SelectedLines();
    std::vector<std::wstring> lines = SplitOnCR(GetRange(g_ed, b.start, b.end));
    const std::wstring unit = IndentUnit();
    for (std::wstring& ln : lines) {
        if (shift)
            ln = Outdented(ln);
        else if (!ln.empty())
            ln = unit + ln;
    }
    ReplaceBlock(b, lines);
}

void HandleEnter() {
    const CHARRANGE sel = GetSel(g_ed);
    const LONG start = LineIndex(g_ed, LineFromChar(g_ed, sel.cpMin));
    const std::wstring before = GetRange(g_ed, start, sel.cpMin);
    std::wstring indent = LeadingSpace(before);
    const std::wstring t = Trim(before);
    if (!t.empty() && t.back() == L'{') indent += IndentUnit();
    ReplaceSel(g_ed, L"\r" + indent);
}

void HandleCloseBrace() {
    const CHARRANGE sel = GetSel(g_ed);
    if (sel.cpMin == sel.cpMax) {
        const LONG start = LineIndex(g_ed, LineFromChar(g_ed, sel.cpMin));
        const std::wstring before = GetRange(g_ed, start, sel.cpMin);
        if (!before.empty() && LeadingSpace(before) == before) {
            // Only indentation before the brace: take one level off.
            SetSel(g_ed, start, sel.cpMin);
            ReplaceSel(g_ed, Outdented(before) + L"}");
            return;
        }
    }
    ReplaceSel(g_ed, L"}");
}

bool CtrlDown() { return GetKeyState(VK_CONTROL) < 0; }
bool ShiftDown() { return GetKeyState(VK_SHIFT) < 0; }
bool AltDown() { return GetKeyState(VK_MENU) < 0; }

void CheckScrolled() {
    const int first = (int)SendMessageW(g_ed, EM_GETFIRSTVISIBLELINE, 0, 0);
    if (first != g_gutterFirstVisible) {
        g_gutterFirstVisible = first;
        RefreshGutter();
    }
    if (first != g_lastFirstVisible) ScheduleHighlight(nullptr);
}

LRESULT CALLBACK EditorProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    switch (m) {
        case WM_KEYDOWN:
            if (w == VK_TAB && !CtrlDown() && !AltDown()) {
                HandleTab(ShiftDown());
                return 0;
            }
            if (w == VK_RETURN && !CtrlDown() && !AltDown()) {
                HandleEnter();
                return 0;
            }
            if ((w == 'V' && CtrlDown() && !AltDown()) || (w == VK_INSERT && ShiftDown() && !CtrlDown())) {
                PastePlainText(h);
                return 0;
            }
            break;
        case WM_CHAR:
            // Already handled on WM_KEYDOWN: Tab, Enter and Ctrl+V (0x16).
            if (w == L'\t' || w == L'\r' || w == L'\n' || w == 0x16) return 0;
            if (w == L'}') {
                HandleCloseBrace();
                return 0;
            }
            break;
        case WM_PASTE:
            PastePlainText(h);
            return 0;
        case WM_NCDESTROY:
            RemoveWindowSubclass(h, EditorProc, 1);
            if (g_doc) {
                g_doc->Release();
                g_doc = nullptr;
            }
            g_ed = nullptr;
            break;
        default:
            break;
    }
    LRESULT r = DefSubclassProc(h, m, w, l);
    switch (m) {  // anything that may have scrolled the view
        case WM_KEYDOWN:
        case WM_CHAR:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_VSCROLL:
        case WM_HSCROLL:
        case WM_LBUTTONDOWN:
        case WM_MOUSEMOVE:
        case WM_TIMER:
        case WM_SIZE:
            if (g_ed) CheckScrolled();
            break;
        default:
            break;
    }
    return r;
}

LRESULT CALLBACK GutterProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            HBRUSH bg = CreateSolidBrush(RGB(243, 244, 247));
            FillRect(dc, &rc, bg);
            DeleteObject(bg);
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(210, 214, 222));
            HGDIOBJ oldPen = SelectObject(dc, pen);
            MoveToEx(dc, rc.right - 1, rc.top, nullptr);
            LineTo(dc, rc.right - 1, rc.bottom);
            SelectObject(dc, oldPen);
            DeleteObject(pen);
            if (g_ed) {
                HGDIOBJ oldFont = SelectObject(dc, g_gutterFont);
                SetBkMode(dc, TRANSPARENT);
                const int count = LineCount(g_ed);
                const int caretLine = LineFromChar(g_ed, GetSel(g_ed).cpMax);
                TEXTMETRICW tm;
                GetTextMetricsW(dc, &tm);
                for (int ln = (int)SendMessageW(g_ed, EM_GETFIRSTVISIBLELINE, 0, 0); ln < count; ++ln) {
                    const LONG cp = LineIndex(g_ed, ln);
                    if (cp < 0) break;
                    POINTL pt = {0, 0};
                    SendMessageW(g_ed, EM_POSFROMCHAR, (WPARAM)&pt, (LPARAM)cp);
                    if (pt.y > rc.bottom) break;
                    if (pt.y + tm.tmHeight < rc.top) continue;
                    SetTextColor(dc, ln == caretLine ? RGB(30, 30, 30) : RGB(140, 146, 158));
                    const std::wstring num = std::to_wstring(ln + 1);
                    RECT r = {rc.left, pt.y, rc.right - DpiScale(7), pt.y + tm.tmHeight};
                    DrawTextW(dc, num.c_str(), (int)num.size(), &r, DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
                }
                SelectObject(dc, oldFont);
            }
            EndPaint(h, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN:
            // Clicking a line number selects that line.
            if (g_ed) {
                POINTL pt = {1, (LONG)(short)HIWORD(l)};
                const LONG cp = (LONG)SendMessageW(g_ed, EM_CHARFROMPOS, 0, (LPARAM)&pt);
                EditorGoToLine(LineFromChar(g_ed, cp) + 1);
            }
            return 0;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        default:
            break;
    }
    return DefWindowProcW(h, m, w, l);
}

void CommonRichEditSetup(HWND h) {
    SendMessageW(h, EM_EXLIMITTEXT, 0, 0x7FFFFFFE);
    SendMessageW(h, EM_SETTARGETDEVICE, 0, 1);  // no word wrap
    LRESULT lang = SendMessageW(h, EM_GETLANGOPTIONS, 0, 0);
    lang &= ~(IMF_AUTOFONT | IMF_AUTOFONTSIZEADJUST | IMF_AUTOKEYBOARD | IMF_DUALFONT);
    SendMessageW(h, EM_SETLANGOPTIONS, 0, lang);
    SendMessageW(h, EM_AUTOURLDETECT, FALSE, 0);
    // Dropped files go to the main window (which opens them) rather than
    // being embedded in the text.
    RevokeDragDrop(h);
}

}  // namespace

void RegisterEditorClasses() {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = GutterProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kGutterClass;
    RegisterClassExW(&wc);
}

HWND CreateCodeEditor(HWND parent, int id) {
    HWND h = CreateWindowExW(0, MSFTEDIT_CLASS, L"",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP | ES_MULTILINE |
                                 ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_NOHIDESEL | ES_WANTRETURN,
                             0, 0, 0, 0, parent, (HMENU)(INT_PTR)id, g_hInst, nullptr);
    if (!h) return nullptr;
    g_ed = h;
    // Rich text (so words can be coloured), multi-level undo.
    SendMessageW(h, EM_SETTEXTMODE, TM_RICHTEXT | TM_MULTILEVELUNDO | TM_MULTICODEPAGE, 0);
    CommonRichEditSetup(h);
    IRichEditOle* ole = nullptr;
    if (SendMessageW(h, EM_GETOLEINTERFACE, 0, (LPARAM)&ole) && ole) {
        ole->QueryInterface(kIID_ITextDocument, reinterpret_cast<void**>(&g_doc));
        ole->Release();
    }
    SendMessageW(h, EM_SETEVENTMASK, 0, ENM_CHANGE | ENM_SELCHANGE | ENM_SCROLL | ENM_UPDATE);
    SetWindowSubclass(h, EditorProc, 1, 0);
    CreateGutterFont();
    ApplyEditorSettings(h);
    return h;
}

HWND CreateGutter(HWND parent, HWND editor) {
    (void)editor;
    g_gut = CreateWindowExW(0, kGutterClass, L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent,
                            (HMENU)(INT_PTR)IDC_GUTTER, g_hInst, nullptr);
    return g_gut;
}

HWND CreateTextPane(HWND parent, int id, bool readOnly) {
    HWND h = CreateWindowExW(0, MSFTEDIT_CLASS, L"",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP | ES_MULTILINE |
                                 ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_NOHIDESEL | ES_WANTRETURN |
                                 (readOnly ? ES_READONLY : 0),
                             0, 0, 0, 0, parent, (HMENU)(INT_PTR)id, g_hInst, nullptr);
    if (!h) return nullptr;
    SendMessageW(h, EM_SETTEXTMODE, TM_PLAINTEXT | TM_MULTILEVELUNDO | TM_MULTICODEPAGE, 0);
    CommonRichEditSetup(h);
    if (readOnly) SendMessageW(h, EM_SETBKGNDCOLOR, 0, RGB(252, 252, 250));
    ApplyPaneFont(h);
    return h;
}

void ApplyEditorSettings(HWND editor) {
    if (!editor) return;
    {
        QuietEdit quiet(editor);
        ApplyBaseFormat(editor);
        ApplyTabStops(editor);
    }
    CreateGutterFont();
    if (editor == g_ed) {
        g_lastFirstVisible = -1;
        HighlightVisible();
        RefreshGutter();
    }
}

void ApplyPaneFont(HWND pane) {
    if (!pane) return;
    CHARFORMAT2W cf = {};
    cf.cbSize = sizeof cf;
    cf.dwMask = CFM_FACE | CFM_SIZE | CFM_CHARSET | CFM_COLOR | CFM_BOLD;
    lstrcpynW(cf.szFaceName, g_set.fontFace.c_str(), LF_FACESIZE);
    cf.yHeight = g_set.fontSize * 20;
    cf.bCharSet = DEFAULT_CHARSET;
    cf.crTextColor = RGB(0, 0, 0);
    cf.dwEffects = 0;
    SendMessageW(pane, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);
    SendMessageW(pane, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);
}

void UpdateEditorFonts() {
    CreateGutterFont();
    RefreshGutter();
}

int GutterWidth() {
    int lines = g_ed ? LineCount(g_ed) : 1;
    int digits = 1;
    while (lines >= 10) {
        lines /= 10;
        ++digits;
    }
    if (digits < 3) digits = 3;
    return digits * g_gutterCharW + DpiScale(16);
}

void RefreshGutter() {
    if (g_gut) InvalidateRect(g_gut, nullptr, FALSE);
}

void ScheduleHighlight(HWND) {
    if (g_ed) SetTimer(g_ed, kHighlightTimer, 120, HighlightTimerProc);
}

void HighlightVisible() {
    if (!g_ed) return;
    const int first = (int)SendMessageW(g_ed, EM_GETFIRSTVISIBLELINE, 0, 0);
    RECT rc;
    GetClientRect(g_ed, &rc);
    POINTL pt = {1, rc.bottom};
    const LONG cp = (LONG)SendMessageW(g_ed, EM_CHARFROMPOS, 0, (LPARAM)&pt);
    const int last = LineFromChar(g_ed, cp);
    g_lastFirstVisible = first;
    HighlightLines(first - 2, last + 2);
}

bool FirstVisibleLineChanged() {
    return g_ed && (int)SendMessageW(g_ed, EM_GETFIRSTVISIBLELINE, 0, 0) != g_lastFirstVisible;
}

std::wstring GetPaneText(HWND pane) {
    GETTEXTLENGTHEX gtl = {GTL_PRECISE | GTL_NUMCHARS, 1200};
    const LONG n = (LONG)SendMessageW(pane, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    if (n <= 0) return std::wstring();
    std::wstring buf((size_t)n + 1, L'\0');
    GETTEXTEX gt = {};
    gt.cb = (DWORD)((n + 1) * sizeof(wchar_t));
    gt.flags = GT_DEFAULT;
    gt.codepage = 1200;
    const LONG got = (LONG)SendMessageW(pane, EM_GETTEXTEX, (WPARAM)&gt, (LPARAM)&buf[0]);
    buf.resize(got > 0 ? (size_t)got : 0);
    return ToLF(buf);
}

void SetPaneText(HWND pane, const std::wstring& textLF) {
    SETTEXTEX st = {ST_DEFAULT, 1200};  // ST_DEFAULT also clears the undo history
    SendMessageW(pane, EM_SETTEXTEX, (WPARAM)&st, (LPARAM)textLF.c_str());
    if (pane == g_ed) {
        {
            QuietEdit quiet(pane);
            ApplyBaseFormat(pane);
            ApplyTabStops(pane);
        }
        SendMessageW(pane, EM_EMPTYUNDOBUFFER, 0, 0);
        SetSel(pane, 0, 0);
        g_lastFirstVisible = -1;
        HighlightVisible();
        RefreshGutter();
    } else {
        ApplyPaneFont(pane);
        SendMessageW(pane, EM_EMPTYUNDOBUFFER, 0, 0);
    }
}

void AppendPaneText(HWND pane, const std::wstring& text) {
    if (text.empty()) return;
    const bool readOnly = (GetWindowLongW(pane, GWL_STYLE) & ES_READONLY) != 0;
    if (readOnly) SendMessageW(pane, EM_SETREADONLY, FALSE, 0);
    SetSel(pane, -1, -1);
    ReplaceSel(pane, text, false);
    if (readOnly) SendMessageW(pane, EM_SETREADONLY, TRUE, 0);
    SendMessageW(pane, EM_SCROLLCARET, 0, 0);
}

long PaneTextLength(HWND pane) {
    GETTEXTLENGTHEX gtl = {GTL_PRECISE | GTL_NUMCHARS, 1200};
    return (long)SendMessageW(pane, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
}

void EditorGoToLine(int line1) {
    if (!g_ed) return;
    const int count = LineCount(g_ed);
    int ln = line1 - 1;
    if (ln >= count) ln = count - 1;
    if (ln < 0) ln = 0;
    const LONG start = LineIndex(g_ed, ln);
    SetSel(g_ed, start, start + LineLength(g_ed, start));
    SendMessageW(g_ed, EM_SCROLLCARET, 0, 0);
    SetFocus(g_ed);
    RefreshGutter();
    ScheduleHighlight(nullptr);
}

int EditorCaretLine(int* col1) {
    if (!g_ed) return 1;
    const LONG caret = GetSel(g_ed).cpMax;
    const int ln = LineFromChar(g_ed, caret);
    if (col1) {
        const LONG start = LineIndex(g_ed, ln);
        const std::wstring before = GetRange(g_ed, start, caret);
        *col1 = VisualColumn(before, before.size()) + 1;
    }
    return ln + 1;
}

void EditorToggleComment() {
    if (!g_ed) return;
    const LineBlock b = SelectedLines();
    std::vector<std::wstring> lines = SplitOnCR(GetRange(g_ed, b.start, b.end));
    bool allCommented = true, anyCode = false;
    for (const std::wstring& ln : lines) {
        const std::wstring t = Trim(ln);
        if (t.empty()) continue;
        anyCode = true;
        if (t[0] != L'#') allCommented = false;
    }
    if (!anyCode) return;
    for (std::wstring& ln : lines) {
        const std::wstring lead = LeadingSpace(ln);
        std::wstring rest = ln.substr(lead.size());
        if (rest.empty()) continue;
        if (allCommented) {
            rest.erase(0, 1);
            if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
        } else {
            rest = L"# " + rest;
        }
        ln = lead + rest;
    }
    ReplaceBlock(b, lines);
}

void EditorInsertSnippet(const wchar_t* snippet) {
    if (!g_ed || !snippet) return;
    const CHARRANGE sel = GetSel(g_ed);
    const LONG start = LineIndex(g_ed, LineFromChar(g_ed, sel.cpMin));
    const std::wstring indent = LeadingSpace(GetRange(g_ed, start, sel.cpMin));
    const std::wstring unit = IndentUnit();
    std::wstring text;
    LONG caret = -1;
    for (const wchar_t* p = snippet; *p; ++p) {
        if (*p == L'\n')
            text += L"\r" + indent;
        else if (*p == L'\t')
            text += unit;
        else if (*p == L'\x01')
            caret = (LONG)text.size();
        else
            text.push_back(*p);
    }
    ReplaceSel(g_ed, text);
    if (caret >= 0) SetSel(g_ed, sel.cpMin + caret, sel.cpMin + caret);
    SetFocus(g_ed);
    ScheduleHighlight(nullptr);
}

std::wstring EditorWordAtCaret() {
    if (!g_ed) return std::wstring();
    const CHARRANGE sel = GetSel(g_ed);
    if (sel.cpMax > sel.cpMin && sel.cpMax - sel.cpMin < 64) return Trim(GetRange(g_ed, sel.cpMin, sel.cpMax));
    const LONG start = LineIndex(g_ed, LineFromChar(g_ed, sel.cpMin));
    const std::wstring line = GetRange(g_ed, start, start + LineLength(g_ed, start));
    size_t a = (size_t)(sel.cpMin - start), b = a;
    while (a > 0 && awklex::isIdentChar(line[a - 1])) --a;
    while (b < line.size() && awklex::isIdentChar(line[b])) ++b;
    return line.substr(a, b - a);
}

void PastePlainText(HWND pane) {
    if (!OpenClipboard(GetParent(pane))) return;
    std::wstring text;
    if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(hData))) {
            text = p;
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    if (text.empty()) return;
    std::wstring t = ToLF(text);
    for (wchar_t& c : t)
        if (c == L'\n') c = L'\r';
    ReplaceSel(pane, t);
    if (pane == g_ed) ScheduleHighlight(nullptr);
}

bool EditorFind(const std::wstring& what, bool down, bool matchCase, bool wholeWord) {
    if (!g_ed || what.empty()) return false;
    const CHARRANGE sel = GetSel(g_ed);
    FINDTEXTEXW ft = {};
    ft.lpstrText = what.c_str();
    const WPARAM flags = (down ? FR_DOWN : 0) | (matchCase ? FR_MATCHCASE : 0) | (wholeWord ? FR_WHOLEWORD : 0);
    if (down) {
        ft.chrg.cpMin = sel.cpMax;
        ft.chrg.cpMax = -1;
    } else {
        ft.chrg.cpMin = sel.cpMin;  // searching backwards: from cpMin towards cpMax
        ft.chrg.cpMax = 0;
    }
    LONG r = (LONG)SendMessageW(g_ed, EM_FINDTEXTEXW, flags, (LPARAM)&ft);
    if (r < 0) {  // wrap around
        if (down) {
            ft.chrg.cpMin = 0;
            ft.chrg.cpMax = -1;
        } else {
            ft.chrg.cpMin = PaneTextLength(g_ed);
            ft.chrg.cpMax = 0;
        }
        r = (LONG)SendMessageW(g_ed, EM_FINDTEXTEXW, flags, (LPARAM)&ft);
    }
    if (r < 0) return false;
    SetSel(g_ed, ft.chrgText.cpMin, ft.chrgText.cpMax);
    SendMessageW(g_ed, EM_SCROLLCARET, 0, 0);
    return true;
}

bool EditorReplaceSelection(const std::wstring& what, const std::wstring& with, bool matchCase) {
    if (!g_ed || what.empty()) return false;
    const CHARRANGE sel = GetSel(g_ed);
    const std::wstring cur = GetRange(g_ed, sel.cpMin, sel.cpMax);
    const bool same = matchCase ? (cur == what) : EqualsNoCase(cur, what);
    if (!same) return false;
    std::wstring t = ToLF(with);
    for (wchar_t& c : t)
        if (c == L'\n') c = L'\r';
    ReplaceSel(g_ed, t);
    ScheduleHighlight(nullptr);
    return true;
}

int EditorReplaceAll(const std::wstring& what, const std::wstring& with, bool matchCase, bool wholeWord) {
    if (!g_ed || what.empty()) return 0;
    std::wstring rep = ToLF(with);
    for (wchar_t& c : rep)
        if (c == L'\n') c = L'\r';
    const WPARAM flags = FR_DOWN | (matchCase ? FR_MATCHCASE : 0) | (wholeWord ? FR_WHOLEWORD : 0);
    if (g_doc) g_doc->BeginEditCollection();  // one undo step for all of them
    SendMessageW(g_ed, WM_SETREDRAW, FALSE, 0);
    int count = 0;
    LONG pos = 0;
    for (;;) {
        FINDTEXTEXW ft = {};
        ft.lpstrText = what.c_str();
        ft.chrg.cpMin = pos;
        ft.chrg.cpMax = -1;
        if (SendMessageW(g_ed, EM_FINDTEXTEXW, flags, (LPARAM)&ft) < 0) break;
        SetSel(g_ed, ft.chrgText.cpMin, ft.chrgText.cpMax);
        ReplaceSel(g_ed, rep);
        pos = ft.chrgText.cpMin + (LONG)rep.size();
        if (++count > 1000000) break;
    }
    SendMessageW(g_ed, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_ed, nullptr, FALSE);
    if (g_doc) g_doc->EndEditCollection();
    SendMessageW(g_ed, EM_SCROLLCARET, 0, 0);
    ScheduleHighlight(nullptr);
    RefreshGutter();
    return count;
}
