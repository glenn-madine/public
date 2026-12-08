// Reference.cpp -- the awk quick reference window (Help > awk Reference, F1).
//
// A searchable list of the language's statements, built-in functions and
// built-in variables, as implemented by mawk (which follows gawk).  F1 in the
// editor opens it at the word under the caret.

#include "AwkIDE.h"

#include <algorithm>

namespace {

struct Entry {
    const wchar_t* name;
    const wchar_t* kind;
    const wchar_t* usage;
    const wchar_t* text;
};

// clang-format off
const Entry kEntries[] = {
    // ---- patterns and statements
    {L"BEGIN", L"Pattern", L"BEGIN { actions }",
     L"Runs before any input is read. A program with only BEGIN rules reads no input at all."},
    {L"END", L"Pattern", L"END { actions }",
     L"Runs after all input has been read. $0 and NF still hold the last record."},
    {L"BEGINFILE", L"Pattern", L"BEGINFILE { actions }",
     L"Runs before each input file is read. FILENAME is set, FNR is 0. If the file could not be opened, ERRNO says why and `nextfile' skips it instead of stopping the program."},
    {L"ENDFILE", L"Pattern", L"ENDFILE { actions }",
     L"Runs after the last record of each input file."},
    {L"pattern", L"Pattern", L"pattern { actions }\r\n/regexp/ { actions }\r\npattern1, pattern2 { actions }",
     L"A rule runs its actions for every record that matches the pattern. With no action the record is printed; with no pattern every record matches. `p1, p2' is a range: from a record matching p1 through the next record matching p2."},
    {L"function", L"Statement", L"function name(param, ...,   local, ...) { body }",
     L"Defines a function. Scalars are passed by value and arrays by reference. Extra parameters that the caller does not supply act as local variables (by convention separated by extra spaces). `func' is accepted as a synonym. Call a user function with no space before the '('."},
    {L"if", L"Statement", L"if (condition) statement [else statement]", L"Runs a statement when the condition is true (non-zero or a non-empty string)."},
    {L"else", L"Statement", L"if (condition) statement else statement", L"The alternative branch of an if statement."},
    {L"while", L"Statement", L"while (condition) statement", L"Repeats while the condition is true."},
    {L"do", L"Statement", L"do statement while (condition)", L"Runs the statement once, then repeats it while the condition is true."},
    {L"for", L"Statement", L"for (init; condition; increment) statement\r\nfor (key in array) statement",
     L"The C-style loop, or a loop over the indices of an array. The order of a for-in loop is unspecified (mawk visits keys in string order)."},
    {L"in", L"Operator", L"(key in array)\r\n((i, j) in array)\r\nfor (key in array)",
     L"Tests whether an index exists in an array without creating it. Also used by the for-in loop."},
    {L"switch", L"Statement", L"switch (expr) {\r\ncase value: ...\r\ncase /regexp/: ...\r\ndefault: ...\r\n}",
     L"Compares a value with each case (a constant or a regexp) and runs from the first match until `break'. Execution falls through into the following cases."},
    {L"case", L"Statement", L"case constant:   case /regexp/:", L"A label in a switch statement."},
    {L"default", L"Statement", L"default:", L"The switch label used when no case matches."},
    {L"break", L"Statement", L"break", L"Leaves the innermost loop or switch."},
    {L"continue", L"Statement", L"continue", L"Starts the next iteration of the innermost loop."},
    {L"next", L"Statement", L"next", L"Stops processing the current record and reads the next one. Not allowed in BEGIN, END, BEGINFILE or ENDFILE."},
    {L"nextfile", L"Statement", L"nextfile", L"Skips the rest of the current input file and moves to the next. In BEGINFILE it skips the file before it is read."},
    {L"exit", L"Statement", L"exit [status]",
     L"Stops reading input and runs the END rules (an exit inside END ends the program). The status becomes the program's exit status; a bare exit keeps any status set earlier."},
    {L"return", L"Statement", L"return [expression]", L"Returns from a function, optionally with a value."},
    {L"delete", L"Statement", L"delete array[index]\r\ndelete array",
     L"Removes one element, or every element, of an array."},
    {L"getline", L"Statement", L"getline\r\ngetline var\r\ngetline < file\r\ngetline var < file\r\n\"command\" | getline\r\n\"command\" | getline var",
     L"Reads the next record: from the main input (setting NR, FNR and, without var, $0 and NF), from a file, or from a command's output. Returns 1 on success, 0 at end of input and -1 on error. Use close() to read a file or command again from the start."},
    {L"print", L"Statement", L"print [expr, ...] [> file | >> file | \"| command\"]",
     L"Prints the expressions separated by OFS and followed by ORS (with no expressions, prints $0). Numbers are converted with OFMT. Output can be redirected to a file (> truncates once, >> appends) or piped to a command. Use /dev/stderr for standard error."},
    {L"printf", L"Statement", L"printf format, expr, ... [> file | >> file | \"| command\"]",
     L"Formatted output, like C printf: %d %i %o %x %X %u %c %s %e %E %f %F %g %G %a %A and %%, with flags (- + space # 0), width, precision and * for either. Nothing is added at the end; use \\n."},

    // ---- string functions
    {L"length", L"Function", L"length([string])\r\nlength(array)",
     L"The number of characters (bytes) in the string, or in $0 when the argument is left out. For an array, the number of elements."},
    {L"substr", L"Function", L"substr(string, start [, length])",
     L"The part of the string that begins at position start (1 is the first character), at most length characters long; to the end when length is left out."},
    {L"index", L"Function", L"index(string, find)", L"The position of the first occurrence of find in string, or 0. Honours IGNORECASE."},
    {L"split", L"Function", L"split(string, array [, fieldsep [, seps]])",
     L"Splits the string into array[1..n] and returns n. fieldsep is a regexp or a string (default FS; \" \" means runs of blanks). The optional seps array receives the separators: seps[i] is the text between array[i] and array[i+1]."},
    {L"patsplit", L"Function", L"patsplit(string, array [, fieldpat [, seps]])",
     L"Like split(), but fieldpat (default FPAT) describes the fields themselves rather than the separators."},
    {L"sprintf", L"Function", L"sprintf(format, expr, ...)", L"Returns what printf would print."},
    {L"sub", L"Function", L"sub(regexp, replacement [, target])",
     L"Replaces the first match of regexp in target (default $0) and returns the number of replacements (0 or 1). In the replacement, & stands for the matched text and \\\\& for a literal &."},
    {L"gsub", L"Function", L"gsub(regexp, replacement [, target])", L"Like sub(), but replaces every match. Returns the count."},
    {L"gensub", L"Function", L"gensub(regexp, replacement, how [, target])",
     L"Returns a copy of target (default $0) with matches replaced; target itself is not changed. how is \"g\" for every match or a number for just that match. The replacement may use \\\\0 (whole match) and \\\\1 to \\\\9 (groups)."},
    {L"match", L"Function", L"match(string, regexp [, array])",
     L"The position of the leftmost-longest match of regexp, or 0. Sets RSTART and RLENGTH. With array, array[0] is the match, array[n] each group, and array[n, \"start\"] / array[n, \"length\"] their positions."},
    {L"tolower", L"Function", L"tolower(string)", L"The string in lower case."},
    {L"toupper", L"Function", L"toupper(string)", L"The string in upper case."},
    {L"strtonum", L"Function", L"strtonum(string)", L"The string's numeric value, reading 0x... as hexadecimal and a leading 0 as octal."},

    // ---- arithmetic
    {L"int", L"Function", L"int(x)", L"x truncated towards zero."},
    {L"sqrt", L"Function", L"sqrt(x)", L"The square root of x."},
    {L"exp", L"Function", L"exp(x)", L"e raised to the power x."},
    {L"log", L"Function", L"log(x)", L"The natural logarithm of x."},
    {L"sin", L"Function", L"sin(x)", L"The sine of x (radians)."},
    {L"cos", L"Function", L"cos(x)", L"The cosine of x (radians)."},
    {L"atan2", L"Function", L"atan2(y, x)", L"The arctangent of y/x, in radians."},
    {L"rand", L"Function", L"rand()", L"A random number from 0 up to (but not including) 1."},
    {L"srand", L"Function", L"srand([seed])", L"Seeds rand() (with the time of day when seed is left out) and returns the previous seed."},

    // ---- bitwise
    {L"and", L"Function", L"and(a, b, ...)", L"Bitwise AND of non-negative integers."},
    {L"or", L"Function", L"or(a, b, ...)", L"Bitwise OR."},
    {L"xor", L"Function", L"xor(a, b, ...)", L"Bitwise exclusive OR."},
    {L"compl", L"Function", L"compl(a)", L"Bitwise complement."},
    {L"lshift", L"Function", L"lshift(value, count)", L"value shifted left by count bits."},
    {L"rshift", L"Function", L"rshift(value, count)", L"value shifted right by count bits."},

    // ---- arrays and types
    {L"asort", L"Function", L"asort(source [, dest [, how]])",
     L"Sorts the values of source into dest[1..n] (or source itself) and returns n. how is \"@val_type_asc\", \"@val_num_desc\", \"@ind_str_asc\" and so on, or the name of a function(i1, v1, i2, v2) returning <0, 0 or >0."},
    {L"asorti", L"Function", L"asorti(source [, dest [, how]])", L"Like asort(), but sorts the indices."},
    {L"isarray", L"Function", L"isarray(x)", L"1 when x is an array, else 0."},
    {L"typeof", L"Function", L"typeof(x)", L"\"array\", \"number\", \"string\", \"strnum\", \"unassigned\" or \"untyped\"."},

    // ---- time
    {L"systime", L"Function", L"systime()", L"The current time, in seconds since 1970-01-01 UTC."},
    {L"strftime", L"Function", L"strftime([format [, timestamp [, utc]]])",
     L"Formats a timestamp (default: now) like C strftime: %Y-%m-%d %H:%M:%S and so on. utc non-zero formats in UTC."},
    {L"mktime", L"Function", L"mktime(\"YYYY MM DD HH MM SS [DST]\" [, utc])", L"The timestamp for a date given as six or seven numbers, or -1."},

    // ---- I/O
    {L"close", L"Function", L"close(file or command)",
     L"Closes a file or pipe opened by print, printf or getline. Returns 0 for a file, or the command's exit status for a pipe."},
    {L"fflush", L"Function", L"fflush([file or command])", L"Flushes buffered output: of one file or pipe, or of everything."},
    {L"system", L"Function", L"system(command)", L"Runs a command (all pending output is flushed first) and returns its exit status."},

    // ---- variables
    {L"$0", L"Variable", L"$0, $1, ..., $NF", L"$0 is the current record; $1 to $NF are its fields. Assigning a field rebuilds $0 with OFS; assigning $0 splits it again."},
    {L"NF", L"Variable", L"NF", L"The number of fields in the current record. Assigning NF adds or removes fields."},
    {L"NR", L"Variable", L"NR", L"The number of records read so far, across all files."},
    {L"FNR", L"Variable", L"FNR", L"The record number in the current file."},
    {L"FS", L"Variable", L"FS = \" \"", L"The field separator: \" \" (default) splits on runs of blanks; one other character splits on that character; anything longer is a regexp. Set with -F on the command line."},
    {L"OFS", L"Variable", L"OFS = \" \"", L"The output field separator, placed between print's arguments and used when $0 is rebuilt."},
    {L"RS", L"Variable", L"RS = \"\\n\"", L"The record separator: one character, \"\" for paragraph mode (records separated by blank lines), or a regexp."},
    {L"ORS", L"Variable", L"ORS = \"\\n\"", L"The output record separator, printed after each print."},
    {L"RT", L"Variable", L"RT", L"The text that matched RS for the current record."},
    {L"FILENAME", L"Variable", L"FILENAME", L"The name of the current input file (\"-\" for standard input)."},
    {L"FPAT", L"Variable", L"FPAT = \"regexp\"", L"Describes the fields themselves: every match is a field. Example for CSV with quotes: FPAT = \"([^,]*)|(\\\"[^\\\"]+\\\")\"."},
    {L"FIELDWIDTHS", L"Variable", L"FIELDWIDTHS = \"3 5 2:4 *\"", L"Splits records into fixed-width fields. skip:width skips characters first; * takes the rest."},
    {L"SUBSEP", L"Variable", L"SUBSEP", L"The separator joining multiple subscripts: a[i, j] is a[i SUBSEP j]."},
    {L"CONVFMT", L"Variable", L"CONVFMT = \"%.6g\"", L"The format for converting numbers to strings. Integers always convert in full."},
    {L"OFMT", L"Variable", L"OFMT = \"%.6g\"", L"The format print uses for numbers."},
    {L"RSTART", L"Variable", L"RSTART", L"The start of the last match() (0 when there was none)."},
    {L"RLENGTH", L"Variable", L"RLENGTH", L"The length of the last match() (-1 when there was none)."},
    {L"IGNORECASE", L"Variable", L"IGNORECASE = 1", L"Non-zero makes regexp matching, string comparisons and index() ignore case."},
    {L"ARGC", L"Variable", L"ARGC", L"The number of command-line arguments, including ARGV[0]."},
    {L"ARGV", L"Variable", L"ARGV[0..ARGC-1]", L"The command-line operands. Changing them in BEGIN changes which files are read."},
    {L"ARGIND", L"Variable", L"ARGIND", L"The index in ARGV of the file being read."},
    {L"ENVIRON", L"Variable", L"ENVIRON[\"name\"]", L"The environment variables."},
    {L"ERRNO", L"Variable", L"ERRNO", L"The system's message for the last failed getline or file open."},
};
// clang-format on

const wchar_t kRefClass[] = L"AwkIDE.Reference";
const int kSearchId = 100, kListId = 101, kTextId = 102;

HWND g_ref = nullptr, g_search = nullptr, g_list = nullptr, g_text = nullptr;
HFONT g_refFont = nullptr, g_refMono = nullptr;
std::vector<int> g_shown;  // kEntries index for each list row

std::wstring EntryText(const Entry& e) {
    std::wstring s = e.name;
    s += L"   (";
    s += e.kind;
    s += L")\r\n\r\n";
    s += e.usage;
    s += L"\r\n\r\n";
    s += e.text;
    return s;
}

void ShowEntry(int row) {
    if (row < 0 || row >= (int)g_shown.size()) {
        SetWindowTextW(g_text, L"");
        return;
    }
    SetWindowTextW(g_text, EntryText(kEntries[g_shown[(size_t)row]]).c_str());
}

void Fill(const std::wstring& filter) {
    SendMessageW(g_list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(g_list, LB_RESETCONTENT, 0, 0);
    g_shown.clear();
    std::vector<int> order;
    for (int i = 0; i < (int)(sizeof kEntries / sizeof kEntries[0]); ++i) order.push_back(i);
    std::stable_sort(order.begin(), order.end(),
                     [](int a, int b) { return _wcsicmp(kEntries[a].name, kEntries[b].name) < 0; });
    for (int i : order) {
        const Entry& e = kEntries[i];
        if (!filter.empty()) {
            std::wstring hay = std::wstring(e.name) + L" " + e.usage + L" " + e.text;
            std::wstring lowHay = hay, lowNeedle = filter;
            CharLowerBuffW(&lowHay[0], (DWORD)lowHay.size());
            CharLowerBuffW(&lowNeedle[0], (DWORD)lowNeedle.size());
            if (lowHay.find(lowNeedle) == std::wstring::npos) continue;
        }
        g_shown.push_back(i);
        SendMessageW(g_list, LB_ADDSTRING, 0, (LPARAM)e.name);
    }
    SendMessageW(g_list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_list, nullptr, TRUE);
    SendMessageW(g_list, LB_SETCURSEL, 0, 0);
    ShowEntry(g_shown.empty() ? -1 : 0);
}

void SelectName(const std::wstring& word) {
    if (word.empty()) return;
    std::wstring w = word;
    if (w[0] == L'$') w = L"$0";
    for (size_t row = 0; row < g_shown.size(); ++row) {
        if (w == kEntries[g_shown[row]].name) {
            SendMessageW(g_list, LB_SETCURSEL, row, 0);
            ShowEntry((int)row);
            return;
        }
    }
}

void LayoutRef(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    const int pad = DpiScale(8), editH = DpiScale(24), listW = DpiScale(170);
    MoveWindow(g_search, pad, pad, listW, editH, TRUE);
    MoveWindow(g_list, pad, pad * 2 + editH, listW, rc.bottom - pad * 3 - editH, TRUE);
    MoveWindow(g_text, pad * 2 + listW, pad, rc.right - pad * 3 - listW, rc.bottom - pad * 2, TRUE);
}

void CreateRefFonts() {
    if (g_refFont) DeleteObject(g_refFont);
    if (g_refMono) DeleteObject(g_refMono);
    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof ncm;
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, g_dpi);
    g_refFont = CreateFontIndirectW(&ncm.lfMessageFont);
    g_refMono = CreateFontW(-MulDiv(10, (int)g_dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN,
                            g_set.fontFace.c_str());
}

LRESULT CALLBACK RefProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_CREATE: {
            CreateRefFonts();
            g_search = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                       0, 0, 0, 0, h, (HMENU)(INT_PTR)kSearchId, g_hInst, nullptr);
            SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search");
            g_list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                                     0, 0, 0, 0, h, (HMENU)(INT_PTR)kListId, g_hInst, nullptr);
            g_text = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY,
                                     0, 0, 0, 0, h, (HMENU)(INT_PTR)kTextId, g_hInst, nullptr);
            SendMessageW(g_search, WM_SETFONT, (WPARAM)g_refFont, FALSE);
            SendMessageW(g_list, WM_SETFONT, (WPARAM)g_refFont, FALSE);
            SendMessageW(g_text, WM_SETFONT, (WPARAM)g_refMono, FALSE);
            Fill(L"");
            return 0;
        }
        case WM_SIZE:
            LayoutRef(h);
            return 0;
        case WM_COMMAND:
            if (LOWORD(w) == kSearchId && HIWORD(w) == EN_CHANGE) {
                wchar_t buf[256];
                GetWindowTextW(g_search, buf, 256);
                Fill(Trim(buf));
            } else if (LOWORD(w) == kListId && HIWORD(w) == LBN_SELCHANGE) {
                ShowEntry((int)SendMessageW(g_list, LB_GETCURSEL, 0, 0));
            }
            return 0;
        case WM_DPICHANGED: {
            const RECT* r = reinterpret_cast<const RECT*>(l);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            CreateRefFonts();
            SendMessageW(g_search, WM_SETFONT, (WPARAM)g_refFont, TRUE);
            SendMessageW(g_list, WM_SETFONT, (WPARAM)g_refFont, TRUE);
            SendMessageW(g_text, WM_SETFONT, (WPARAM)g_refMono, TRUE);
            LayoutRef(h);
            return 0;
        }
        case WM_CLOSE:
            ShowWindow(h, SW_HIDE);  // kept for next time
            return 0;
        case WM_DESTROY:
            g_ref = nullptr;
            return 0;
        default:
            break;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace

void RegisterReferenceClass() {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = RefProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(IDI_APP));
    wc.lpszClassName = kRefClass;
    RegisterClassExW(&wc);
}

void ShowReference(HWND owner, const std::wstring& word) {
    if (!g_ref) {
        RECT orc;
        GetWindowRect(owner, &orc);
        const int w = DpiScale(640), h = DpiScale(420);
        g_ref = CreateWindowExW(0, kRefClass, L"awk Reference", WS_OVERLAPPEDWINDOW, orc.right - w - DpiScale(40),
                                orc.top + DpiScale(80), w, h, owner, nullptr, g_hInst, nullptr);
        if (!g_ref) return;
    }
    if (!word.empty()) {
        SetWindowTextW(g_search, L"");  // show everything, then pick the word
        SelectName(word);
    }
    ShowWindow(g_ref, SW_SHOW);
    SetForegroundWindow(g_ref);
}
