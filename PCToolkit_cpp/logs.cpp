// logs.cpp - The Logs page: a better-formatted viewer for ConfigMgr / SCCM (CMTrace-style) logs.
//
//  Supported log formats
//    * CCM format      <![LOG[message]LOG]!><time="17:33:40.132+300" date="10-13-2026" component=... >
//    * Simple format   message $$<Component><10-13-2026 17:33:40.132+300><thread=7156 (0x1BF4)>
//    * Plain text      one row per line (fallback)
//    Encodings: UTF-8 (with/without BOM), UTF-16LE (BOM), ANSI fallback.
//
//  Features beyond CMTrace
//    * Virtual list -> opens multi-MB logs instantly; sortable columns
//    * Severity tinting, bold "+++" enforcement milestones, keyword (error/fail/HRESULT) tint
//    * ISO date/time with optional UTC conversion (uses the log's timezone bias)
//    * Delta column: time since previous shown row, large gaps flagged
//    * Source column: native file:line OR the .NET "(Class at Method)" suffix split out
//    * Detail pane: full message, XML pretty-printed + syntax-coloured, search hits highlighted,
//      and every error code found (0x..., HRESULT=..., exitcode: N) explained automatically
//    * Live filter (prefix ! to exclude) or highlight-only mode, level / component / thread filters
//    * Tabs: every log opens in its own tab (own filters, sort, scroll position); or merge several
//      logs into one tab as a single timeline (Ctrl+M, Ctrl+drop, or add to the current tab)
//    * Tail mode (auto refresh + follow), F8 / Shift+F8 jump between warnings/errors

#include "cmlog.h"

#include <cstdarg>
#include <cstdint>
#include <richedit.h>
#include <iterator>
#include <set>

namespace {

// ------------------------------------------------------------------ IDs
enum {
    IDC_LIST = 100, IDC_DETAIL, IDC_FILTER, IDC_LEVEL, IDC_COMP, IDC_HILITE, IDC_CLEAR, IDC_TAILCHK,
    IDC_LBL1, IDC_LBL2, IDC_LBL3, IDC_TAB, IDC_MENU_FILE, IDC_MENU_EDIT, IDC_MENU_VIEW,
    IDC_LBL_REMOTE, IDC_REMOTE, IDC_REMOTE_TEST, IDC_REMOTE_OPEN, IDC_REMOTE_RESULT,
    IDM_OPEN = 200, IDM_ADD, IDM_RELOAD,
    IDM_COPY = 210, IDM_SELALL, IDM_FIND, IDM_NEXTERR, IDM_PREVERR, IDM_NEXTMILE, IDM_CLEARF,
    IDM_TAIL = 220, IDM_UTC, IDM_KEYWORDS,
    IDM_KEYS = 230,
    IDM_FILT_THREAD = 240, IDM_FILT_COMP, IDM_EXCL_COMP, IDM_COPYMSG,
    IDM_OPENMERGED = 250, IDM_CLOSETAB, IDM_CLOSEOTHERS, IDM_CLOSEALL, IDM_NEXTTAB, IDM_PREVTAB, IDM_COPYPATH, IDM_RELOADTAB,
};
enum { TMR_FILTER = 1, TMR_TAIL = 2, TMR_DETAIL = 3, TMR_WAIT = 4 };
static const UINT WM_APP_REMOTE_DONE = WM_APP + 1;   // background connection test finished
static const UINT WM_APP_CHECKED = WM_APP + 2;       // background look at the files to open finished
static const UINT WM_APP_LOADED = WM_APP + 3;        // background read of a tab's files finished
enum { COL_LINE, COL_TIME, COL_DELTA, COL_TYPE, COL_COMP, COL_THREAD, COL_MSG, COL_SOURCE, COL_FILE, COL_COUNT };

static const int64_t NO_TIME = INT64_MIN;

// ------------------------------------------------------------------ data
struct Entry {
    std::wstring msg;      // full message (\n line breaks)
    std::wstring comp;
    std::wstring source;   // file="..." or extracted "(Class at Method)"
    std::wstring lower;    // lower-cased msg+comp+source for searching
    std::wstring rawTime, rawDate;
    int64_t tLocal = NO_TIME;  // microseconds since 1970 (log local time)
    int     bias = 0;          // minutes; UTC = local + bias
    bool    hasBias = false;
    int     type = 1;          // 0 verbose,1 info,2 warning,3 error
    DWORD   thread = 0;
    bool    hasThread = false;
    int     fileIdx = 0;
    int     line = 0;
    bool    milestone = false; // "+++" lines
    bool    keyword = false;   // error/fail/HRESULT text in a non-error row
};

enum { ENC_UTF8 = 0, ENC_UTF16 = 1, ENC_ACP = 2 };
enum { FMT_NONE = 0, FMT_CCM = 1, FMT_SIMPLE = 2, FMT_PLAIN = 3 };

struct FileInfo {
    std::wstring path;
    ULONGLONG size = 0; FILETIME mtime{};   // last seen size / write time (tail change detection)
    // incremental tail state (CCM format only)
    int  enc = ENC_UTF8, format = FMT_NONE;
    ULONGLONG parsedBytes = 0;              // bytes up to the end of the last COMPLETE record
    int  nextLine = 1;                      // line number at parsedBytes
    bool haveId = false; DWORD volSerial = 0, idHigh = 0, idLow = 0;   // identifies the file across renames
    bool detached = false;                  // rolled-over file that could not be found any more
};

// Severity colours for the list. The plain ones come from the shared theme, see SetColours.
struct LogTheme {
    COLORREF bk, alt, fg, errBk, errFg, warnBk, warnFg, verbFg, kwBk, hiBk, selBk, selFg, mileFg, gapFg;
    COLORREF xmlTag, xmlVal, codeFg, hdrFg, findBk;
    COLORREF uiBk, uiFg, ctlBk, tabBk, tabSelBk, border;   // toolbar and tabs
};
static const LogTheme LIGHT = {
    RGB(255,255,255), RGB(246,248,250), RGB(30,30,30), RGB(253,224,224), RGB(150,0,0), RGB(255,243,205), RGB(115,75,0),
    RGB(125,125,125), RGB(255,236,222), RGB(208,230,255), RGB(0,120,215), RGB(255,255,255), RGB(0,90,175), RGB(200,60,0),
    RGB(0,90,175), RGB(160,40,40), RGB(180,0,0), RGB(60,60,60), RGB(255,235,120),
    RGB(240,240,240), RGB(0,0,0), RGB(255,255,255), RGB(240,240,240), RGB(255,255,255), RGB(200,200,200) };
static const LogTheme DARK = {
    RGB(30,30,30), RGB(38,38,40), RGB(222,222,222), RGB(92,32,32), RGB(255,175,175), RGB(84,70,22), RGB(255,226,150),
    RGB(140,140,140), RGB(68,50,36), RGB(30,62,98), RGB(9,71,113), RGB(255,255,255), RGB(110,180,255), RGB(255,145,95),
    RGB(110,180,255), RGB(214,157,133), RGB(255,120,120), RGB(200,200,200), RGB(100,85,20),
    RGB(32,32,32), RGB(220,220,220), RGB(45,45,48), RGB(38,38,40), RGB(62,62,66), RGB(70,70,74) };

// ------------------------------------------------------------------ globals
static HWND g_hMain, g_hList, g_hDetail, g_hFilter, g_hLevel, g_hComp, g_hHilite, g_hClear, g_hTailChk;
static HWND g_hLbl1, g_hLbl2, g_hLbl3, g_hTab, g_hMenuBtn[3];
static HWND g_hLblRemote, g_hRemote, g_hRemoteTest, g_hRemoteOpen, g_hRemoteResult;
static HMENU g_menu[3];                       // File, Edit, View

// Everything that belongs to one tab (one log, or several merged logs)
struct Doc {
    std::vector<FileInfo> files;
    std::vector<Entry> entries;
    std::vector<int> view;          // indices into entries, in display order
    std::vector<int64_t> delta;     // per view row, microseconds or NO_TIME
    std::vector<int64_t> gap;       // per entry: time since the previous VISIBLE line in time order

    std::wstring filterText;        // what is typed in the filter box
    std::wstring filterLower;
    bool filterNegate = false;
    bool hiliteMode = false;
    int  level = 0;                 // 0 all,1 hide verbose,2 warn+err,3 err
    std::wstring compFilter;        // exact component (empty = all)
    std::set<std::wstring> compExcluded;
    bool threadFilterOn = false;
    DWORD threadFilter = 0;

    int  sortCol = -1;              // -1 = load order
    bool sortAsc = true;
    int  defaultBias = 0;           // used for lines whose log carries no timezone (e.g. SCClient.log)
    int  shownEntry = -1;

    int  savedTop = 0;              // list scroll position / focus while the tab is in the background
    int  savedFocus = -1;
    std::vector<int> savedSel;      // selected rows (view is unchanged while the tab is hidden)
    POINT savedDetailScroll{};      // detail pane scroll position
    bool following = true;          // list is scrolled to the end, so Tail keeps showing the newest line
    bool selectAll = false;         // the user pressed Ctrl+A: keep everything selected as new lines arrive
    bool updated = false;           // new lines arrived (tail) while in the background
    bool stale = false;             // has new lines to read when it is shown again

    int  id = 0;                    // background reads name the tab by this, because it may be closed by then
    int  gen = 0;                   // a full read makes the results of earlier reads out of date
    bool loading = false;           // a background read is running
    bool opening = false;           // new files were added and are not on screen yet
    bool everLoaded = false;
    ULONGLONG nextTail = 0;         // when Tail may look again: later for a PC that answers slowly
    std::shared_ptr<struct Load> ready;   // finished while another tab was showing
};
static std::vector<Doc*> g_docs;   // one per tab, same order as the tab control
static Doc g_emptyDoc;             // shown when no tab is open
static Doc* D = &g_emptyDoc;       // the active tab's document
static bool g_switching = false;   // suppress filter-box notifications while switching tabs
static bool g_suppressDetail = false; // reload in progress: don't redraw the detail pane per selection change
static int  g_pendingDetail = -1;     // entry waiting for the debounced detail redraw

static bool g_tail = false, g_utc = false, g_keywords = true;
static int  g_detailH = 0, g_topH = 0, g_splitH = 0;
static bool g_dragging = false;
static LogTheme g_colours;
static const LogTheme* const C = &g_colours;


// ------------------------------------------------------------------ helpers



// printf-style formatting into a std::wstring of whatever length is needed (no fixed buffer).
static std::wstring Fmt(const wchar_t* f, ...) {
    va_list a, b; va_start(a, f); va_copy(b, a);
    int n = _vscwprintf(f, a); va_end(a);
    std::wstring r;
    if (n > 0) {
        std::vector<wchar_t> buf((size_t)n + 1);
        _vsnwprintf_s(buf.data(), buf.size(), _TRUNCATE, f, b);
        r.assign(buf.data(), (size_t)n);
    }
    va_end(b);
    return r;
}


// days from civil (Howard Hinnant)
static int64_t DaysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
static void CivilFromDays(int64_t z, int& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (int)(yoe + era * 400);
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp + (mp < 10 ? 3 : -9);
    y += (m <= 2);
}

static int ReadInt(const wchar_t*& p, int maxDigits) {
    int v = 0, n = 0;
    while (n < maxDigits && *p >= L'0' && *p <= L'9') { v = v * 10 + (*p - L'0'); ++p; ++n; }
    return n ? v : -1;
}

// time "HH:MM:SS.fffffff[+|-bias]"  date "MM-DD-YYYY"
static bool ParseDateTime(const std::wstring& date, const std::wstring& time, Entry& e) {
    const wchar_t* d = date.c_str();
    int mo = ReadInt(d, 2); if (mo < 0 || (*d != L'-' && *d != L'/')) return false; ++d;
    int dy = ReadInt(d, 2); if (dy < 0 || (*d != L'-' && *d != L'/')) return false; ++d;
    int yr = ReadInt(d, 4); if (yr < 0) return false;
    const wchar_t* t = time.c_str();
    int hh = ReadInt(t, 2); if (hh < 0 || *t != L':') return false; ++t;
    int mi = ReadInt(t, 2); if (mi < 0 || *t != L':') return false; ++t;
    int ss = ReadInt(t, 2); if (ss < 0) return false;
    int64_t us = 0;
    if (*t == L'.' || *t == L',') {
        ++t; int64_t scale = 100000; // first digit = 100ms
        while (*t >= L'0' && *t <= L'9') { if (scale >= 1) us += (*t - L'0') * scale; scale /= 10; ++t; }
    }
    if (*t == L'+' || *t == L'-') {
        int sign = (*t == L'-') ? -1 : 1; ++t;
        int b = ReadInt(t, 4);
        if (b >= 0) { e.bias = sign * b; e.hasBias = true; }
    }
    int64_t days = DaysFromCivil(yr, (unsigned)mo, (unsigned)dy);
    e.tLocal = ((days * 86400 + hh * 3600 + mi * 60 + ss) * 1000000LL) + us;
    return true;
}

static int64_t DisplayTime(const Entry& e) {
    if (e.tLocal == NO_TIME) return NO_TIME;
    if (g_utc) return e.tLocal + (int64_t)(e.hasBias ? e.bias : D->defaultBias) * 60 * 1000000LL;
    return e.tLocal;
}
static int64_t SortTime(const Entry& e) {  // UTC when known, so merged logs from different zones line up
    if (e.tLocal == NO_TIME) return NO_TIME;
    return e.tLocal + (int64_t)(e.hasBias ? e.bias : D->defaultBias) * 60 * 1000000LL;
}

static std::wstring FormatTime(int64_t us) {
    if (us == NO_TIME) return L"";
    int64_t secs = us >= 0 ? us / 1000000 : (us - 999999) / 1000000;
    int64_t frac = us - secs * 1000000;
    int64_t days = secs >= 0 ? secs / 86400 : (secs - 86399) / 86400;
    int64_t sod = secs - days * 86400;
    int y; unsigned m, d; CivilFromDays(days, y, m, d);
    return Fmt(L"%04d-%02u-%02u %02d:%02d:%02d.%03d", y, m, d, (int)(sod / 3600), (int)(sod / 60 % 60), (int)(sod % 60), (int)(frac / 1000));
}
static std::wstring FormatDelta(int64_t us) {
    if (us == NO_TIME) return L"";
    bool neg = us < 0; if (neg) us = -us;
    std::wstring s;
    double sec = (double)us / 1e6;
    if (sec < 10) s = Fmt(L"%.3fs", sec);
    else if (sec < 60) s = Fmt(L"%.1fs", sec);
    else if (sec < 3600) s = Fmt(L"%dm %02ds", (int)(sec / 60), (int)sec % 60);
    else if (sec < 86400) s = Fmt(L"%dh %02dm", (int)(sec / 3600), (int)(sec / 60) % 60);
    else s = Fmt(L"%dd %02dh", (int)(sec / 86400), (int)(sec / 3600) % 24);
    return (neg ? L"-" : L"+") + s;
}

static const wchar_t* TypeName(int t) {
    switch (t) { case 0: return L"Verbose"; case 2: return L"Warning"; case 3: return L"Error"; default: return L"Info"; }
}

// ------------------------------------------------------------------ file reading / decoding
// Reads bytes [from, end) of a file that ConfigMgr may be writing at the same time, plus its identity
// (volume serial + file index), which survives renames: that is how a log rollover is recognised.
// Returns 0 or a Win32 error.
static DWORD ReadBytes(const std::wstring& path, ULONGLONG from, std::string& out, FileInfo& fi,
                      DWORD* volSerial = nullptr, DWORD* idHigh = nullptr, DWORD* idLow = nullptr) {
    BY_HANDLE_FILE_INFORMATION bhi{};
    const DWORD e = ReadRange(path, from, 0x7FFFFFF0, out, &bhi);
    if (e && out.empty()) return e;
    fi.size = ((ULONGLONG)bhi.nFileSizeHigh << 32) | bhi.nFileSizeLow; fi.mtime = bhi.ftLastWriteTime;
    if (volSerial) *volSerial = bhi.dwVolumeSerialNumber;
    if (idHigh) *idHigh = bhi.nFileIndexHigh;
    if (idLow) *idLow = bhi.nFileIndexLow;
    return 0;
}

// Number of bytes at the very end that form an UNFINISHED UTF-8 character (the writer is mid-character).
static size_t Utf8IncompleteTail(const char* p, size_t n) {
    for (size_t k = 1; k <= 3 && k <= n; ++k) {
        unsigned char c = (unsigned char)p[n - k];
        if ((c & 0xC0) == 0x80) continue;                 // continuation byte: keep looking for the lead byte
        size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        return need > k ? k : 0;
    }
    return 0;
}

// Decode bytes with the file's encoding. A UTF-8 character cut off at the end is left out (it belongs to
// a line still being written) instead of making the whole buffer fall back to ANSI. detect=true is the
// first read of a file: invalid UTF-8 then switches the file to the ANSI code page for good.
static std::wstring DecodeBytes(const char* p, size_t n, int& enc, bool detect) {
    std::wstring out;
    if (enc == ENC_UTF16) { out.assign((const wchar_t*)p, n / 2); return out; }
    if (enc == ENC_UTF8) {
        size_t m = n - Utf8IncompleteTail(p, n);
        int len = m ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, (int)m, nullptr, 0) : 0;
        if (len > 0 || m == 0) {
            out.resize(len);
            if (len) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, (int)m, &out[0], len);
            return out;
        }
        if (detect) enc = ENC_ACP;                       // genuinely not UTF-8
    }
    int len = n ? MultiByteToWideChar(CP_ACP, 0, p, (int)n, nullptr, 0) : 0;
    out.resize(len > 0 ? len : 0);
    if (len > 0) MultiByteToWideChar(CP_ACP, 0, p, (int)n, &out[0], len);
    return out;
}

// How many bytes the first `chars` characters of a decoded chunk took in the file.
static ULONGLONG BytesOf(const std::wstring& t, size_t chars, int enc) {
    if (chars == 0) return 0;
    if (enc == ENC_UTF16) return (ULONGLONG)chars * 2;
    int n = WideCharToMultiByte(enc == ENC_UTF8 ? CP_UTF8 : CP_ACP, 0, t.data(), (int)chars, nullptr, 0, nullptr, nullptr);
    return n > 0 ? (ULONGLONG)n : 0;
}

// ------------------------------------------------------------------ parsing
// Reading and parsing run on background threads, so nothing from here to the view building may touch
// D or a window. 'out' and 'd' belong to the thread until it hands them over.
static std::wstring NormalizeNewlines(const std::wstring& s) {
    std::wstring r; r.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\r') { r += L'\n'; if (i + 1 < s.size() && s[i + 1] == L'\n') ++i; }
        else r += s[i];
    }
    while (!r.empty() && iswspace(r.back())) r.pop_back();
    return r;
}

// guessType: simple / plain logs have no type field, so "error" / "warn" in the text decides it.
static void FinishEntry(Entry& e, bool guessType = false) {
    // Split the .NET style "(Namespace.Class at Method)" suffix into the Source column
    if (e.source.empty() && !e.msg.empty() && e.msg.back() == L')') {
        size_t open = e.msg.rfind(L'(');
        if (open != std::wstring::npos && open > 0) {
            std::wstring inner = e.msg.substr(open + 1, e.msg.size() - open - 2);
            if (inner.find(L" at ") != std::wstring::npos && inner.find(L'\n') == std::wstring::npos) {
                std::wstring head = e.msg.substr(0, open);
                while (!head.empty() && iswspace(head.back())) head.pop_back();
                if (!head.empty()) { e.source = inner; e.msg = head; }
            }
        }
    }
    size_t k = 0; while (k < e.msg.size() && e.msg[k] == L' ') ++k;
    e.milestone = e.msg.compare(k, 3, L"+++") == 0;
    // Lower-cased once. The message is the first part of e.lower, so "found in the message" is simply
    // "found before e.msg.size()" - no second lower-cased copy of the message is needed.
    e.lower = Lower(e.msg + L"\x1F" + e.comp + L"\x1F" + e.source);
    const size_t ml = e.msg.size();
    auto inMsg = [&](const wchar_t* w) { size_t p = e.lower.find(w); return p != std::wstring::npos && p < ml; };
    if (guessType) { if (inMsg(L"error")) e.type = 3; else if (inMsg(L"warn")) e.type = 2; }
    e.keyword = e.type < 2 && (inMsg(L"error") || inMsg(L"fail") || inMsg(L"hresult=8") || inMsg(L"0x8"));
}



// Returns how many characters were consumed: up to the end of the last COMPLETE record, so a line that
// ConfigMgr is still writing is picked up on the next (incremental) read.
static size_t ParseCcm(std::vector<Entry>& out, const std::wstring& t, int fileIdx, int startLine = 1) {
    size_t lineScan = 0; int line = startLine;
    return ScanCcm(t, false, [&](CcmRecord& r) {
        line += (int)std::count(t.begin() + lineScan, t.begin() + r.at, L'\n'); lineScan = r.at;
        Entry e;
        e.fileIdx = fileIdx; e.line = line;
        e.msg = NormalizeNewlines(r.text);
        e.comp = r.component; e.source = r.file; e.type = r.type; e.rawTime = r.time; e.rawDate = r.date;
        e.thread = (DWORD)wcstoul(r.thread.c_str(), nullptr, 10); e.hasThread = !r.thread.empty();
        ParseDateTime(e.rawDate, e.rawTime, e);
        FinishEntry(e);
        out.push_back(std::move(e));
    });
}

// message $$<Component><MM-DD-YYYY HH:MM:SS.mmm+bias><thread=N (0xN)>
static void ParseSimple(std::vector<Entry>& out, const std::wstring& t, int fileIdx) {
    size_t i = 0; int line = 1, startLine = 1; std::wstring acc;
    while (i <= t.size()) {
        size_t nl = t.find(L'\n', i); if (nl == std::wstring::npos) nl = t.size();
        std::wstring ln = t.substr(i, nl - i);
        if (!ln.empty() && ln.back() == L'\r') ln.pop_back();
        if (acc.empty()) startLine = line;
        size_t mk = ln.find(L"$$<");
        if (mk == std::wstring::npos) {
            if (!acc.empty() || !Trim(ln).empty()) { if (!acc.empty()) acc += L'\n'; acc += ln; }
        } else {
            Entry e; e.fileIdx = fileIdx; e.line = startLine;
            if (!acc.empty()) acc += L'\n';
            acc += ln.substr(0, mk);
            e.msg = NormalizeNewlines(acc); acc.clear();
            std::wstring rest = ln.substr(mk + 2);
            std::vector<std::wstring> parts; size_t p = 0;
            while ((p = rest.find(L'<', p)) != std::wstring::npos) {
                size_t q = rest.find(L'>', p); if (q == std::wstring::npos) break;
                parts.push_back(rest.substr(p + 1, q - p - 1)); p = q + 1;
            }
            if (parts.size() > 0) e.comp = parts[0];
            if (parts.size() > 1) {
                size_t sp = parts[1].find(L' ');
                if (sp != std::wstring::npos) { e.rawDate = parts[1].substr(0, sp); e.rawTime = parts[1].substr(sp + 1); ParseDateTime(e.rawDate, e.rawTime, e); }
            }
            if (parts.size() > 2 && parts[2].compare(0, 7, L"thread=") == 0) { e.thread = (DWORD)wcstoul(parts[2].c_str() + 7, nullptr, 10); e.hasThread = true; }
            FinishEntry(e, true);
            out.push_back(std::move(e));
        }
        ++line;
        if (nl >= t.size()) break;
        i = nl + 1;
    }
}

static void ParsePlain(std::vector<Entry>& out, const std::wstring& t, int fileIdx) {
    size_t i = 0; int line = 1;
    while (i < t.size()) {
        size_t nl = t.find(L'\n', i); if (nl == std::wstring::npos) nl = t.size();
        std::wstring ln = t.substr(i, nl - i);
        if (!ln.empty() && ln.back() == L'\r') ln.pop_back();
        if (!Trim(ln).empty()) {
            Entry e; e.fileIdx = fileIdx; e.line = line; e.msg = ln;
            FinishEntry(e, true);
            out.push_back(std::move(e));
        }
        ++line; i = nl + 1;
    }
}

static int DetectFormat(const std::wstring& t) {
    if (t.find(L"<![LOG[") != std::wstring::npos) return FMT_CCM;
    if (t.find(L"$$<") != std::wstring::npos) return FMT_SIMPLE;
    return t.empty() ? FMT_NONE : FMT_PLAIN;
}

// Full read + parse of one file into d.entries; sets up the incremental-tail state. Returns 0 or a Win32 error.
static DWORD LoadFile(Doc& d, int i) {
    FileInfo& f = d.files[i];
    std::string bytes; DWORD vs = 0, hi = 0, lo = 0;
    if (f.detached) return ERROR_FILE_NOT_FOUND;
    if (const DWORD e = ReadBytes(f.path, 0, bytes, f, &vs, &hi, &lo)) {
        f.haveId = false; f.format = FMT_NONE; f.parsedBytes = 0; f.nextLine = 1;    // start from the top once it can be read
        f.size = ~0ULL;
        return e;
    }
    f.haveId = true; f.volSerial = vs; f.idHigh = hi; f.idLow = lo;
    size_t bom = 0; f.enc = ENC_UTF8;
    if (bytes.size() >= 2 && (unsigned char)bytes[0] == 0xFF && (unsigned char)bytes[1] == 0xFE) { f.enc = ENC_UTF16; bom = 2; }
    else if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF && (unsigned char)bytes[1] == 0xBB && (unsigned char)bytes[2] == 0xBF) bom = 3;
    std::wstring t = DecodeBytes(bytes.data() + bom, bytes.size() - bom, f.enc, true);
    f.format = DetectFormat(t);
    size_t consumed = t.size();
    if (f.format == FMT_CCM) consumed = ParseCcm(d.entries, t, i, 1);
    else if (f.format == FMT_SIMPLE) ParseSimple(d.entries, t, i);
    else if (f.format == FMT_PLAIN) ParsePlain(d.entries, t, i);
    f.parsedBytes = bom + BytesOf(t, consumed, f.enc);
    f.nextLine = 1 + (int)std::count(t.begin(), t.begin() + consumed, L'\n');
    return 0;
}

// ------------------------------------------------------------------ view building
static bool PassesFilter(const Entry& e) {
    if (D->level == 1 && e.type == 0) return false;
    if (D->level == 2 && e.type < 2) return false;
    if (D->level == 3 && e.type != 3) return false;
    if (!D->compFilter.empty() && _wcsicmp(e.comp.c_str(), D->compFilter.c_str()) != 0) return false;
    if (!D->compExcluded.empty() && D->compExcluded.count(Lower(e.comp))) return false;
    if (D->threadFilterOn && (!e.hasThread || e.thread != D->threadFilter)) return false;
    if (!D->hiliteMode && !D->filterLower.empty()) {
        bool hit = e.lower.find(D->filterLower) != std::wstring::npos;
        if (hit == D->filterNegate) return false;
    }
    return true;
}
static bool IsHighlighted(const Entry& e) {
    if (!D->hiliteMode || D->filterLower.empty()) return false;
    bool hit = e.lower.find(D->filterLower) != std::wstring::npos;
    return hit != D->filterNegate;
}

static bool LessBy(int col, int a, int b) {
    const Entry& x = D->entries[a]; const Entry& y = D->entries[b];
    switch (col) {
    case COL_TIME: { int64_t tx = SortTime(x), ty = SortTime(y); if (tx != ty) return tx < ty; break; }
    case COL_DELTA: {
        int64_t gx = a < (int)D->gap.size() ? D->gap[a] : NO_TIME, gy = b < (int)D->gap.size() ? D->gap[b] : NO_TIME;
        if (gx != gy) return gx < gy;
        int64_t tx = SortTime(x), ty = SortTime(y); if (tx != ty) return tx < ty; break;
    }
    case COL_TYPE: if (x.type != y.type) return x.type < y.type; break;
    case COL_COMP: { int c = _wcsicmp(x.comp.c_str(), y.comp.c_str()); if (c) return c < 0; break; }
    case COL_THREAD: if (x.thread != y.thread) return x.thread < y.thread; break;
    case COL_MSG: { int c = _wcsicmp(x.msg.c_str(), y.msg.c_str()); if (c) return c < 0; break; }
    case COL_SOURCE: { int c = _wcsicmp(x.source.c_str(), y.source.c_str()); if (c) return c < 0; break; }
    case COL_FILE: if (x.fileIdx != y.fileIdx) return x.fileIdx < y.fileIdx; break;
    default: break;
    }
    if (x.fileIdx != y.fileIdx) return x.fileIdx < y.fileIdx;
    return x.line < y.line;
}

static void UpdateSortArrows() { SetSortArrow(g_hList, D->sortCol, !D->sortAsc); }

static void UpdateStatus() {
    if (D->opening && D->loading && !D->files.empty()) {
        PageStatus(pgLogs, L"Reading " + (D->files.size() == 1 ? LastPart(D->files[0].path) : CountText(D->files.size(), L"log")) + L"...");
        return;
    }
    size_t err = 0, warn = 0;
    for (auto& e : D->entries) { if (e.type == 3) ++err; else if (e.type == 2) ++warn; }
    std::wstring f;
    if (!D->filterLower.empty()) f += Fmt(L"  text%ls\"%ls\"", D->filterNegate ? L"!=" : L"=", D->filterLower.c_str());
    if (D->level) f += L"  level";
    if (!D->compFilter.empty()) f += L"  component=" + D->compFilter;
    if (!D->compExcluded.empty()) f += Fmt(L"  %d component(s) hidden", (int)D->compExcluded.size());
    if (D->threadFilterOn) f += Fmt(L"  thread=%lu", D->threadFilter);
    PageStatus(pgLogs, FormatCount(D->view.size()) + L" of " + CountText(D->entries.size(), L"row") + L"        " + CountText(err, L"error") + L", " + CountText(warn, L"warning")
        + L"        " + (f.empty() ? std::wstring(L"No filters") : L"Filters:" + f) + L"        " + (g_tail ? L"Tail on" : L"Tail off") + (g_utc ? L", UTC" : L", log's own time"));
}

static int ViewRowOfEntry(int entryIdx) {
    for (size_t i = 0; i < D->view.size(); ++i) if (D->view[i] == entryIdx) return (int)i;
    return -1;
}

static void ShowDetail(int entryIdx);
static void Layout();

static void SelectRow(int row, bool ensureVisible = true) {
    if (row < 0 || row >= (int)D->view.size()) return;
    D->selectAll = false;
    ListView_SetItemState(g_hList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(g_hList, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    if (ensureVisible) ListView_EnsureVisible(g_hList, row, FALSE);
}

static void ApplyFilter(bool keepSelection = true) {
    int selEntry = -1;
    if (keepSelection) {
        int r = ListView_GetNextItem(g_hList, -1, LVNI_FOCUSED);
        if (r >= 0 && r < (int)D->view.size()) selEntry = D->view[r];
    }
    D->view.clear();
    for (int i = 0; i < (int)D->entries.size(); ++i) if (PassesFilter(D->entries[i])) D->view.push_back(i);
    // Gap = time since the previous visible line IN TIME ORDER. It is worked out before sorting, so it
    // stays meaningful in any sort order and the "Delta prev" column can be sorted to find the longest stalls.
    // The extra time sort is skipped when it isn't needed: when the list itself is sorted by time it is
    // sorted once and reused, and a log in file order is usually already in time order (checked in one pass).
    auto computeGaps = [](const std::vector<int>& order, bool reversed) {
        D->gap.assign(D->entries.size(), NO_TIME);
        int64_t prev = NO_TIME;
        for (size_t k = 0; k < order.size(); ++k) {
            int idx = order[reversed ? order.size() - 1 - k : k];
            int64_t t = SortTime(D->entries[idx]);
            if (t != NO_TIME && prev != NO_TIME) D->gap[idx] = t - prev;
            if (t != NO_TIME) prev = t;
        }
    };
    auto sortView = [] {
        int col = D->sortCol; bool asc = D->sortAsc;
        std::stable_sort(D->view.begin(), D->view.end(), [&](int a, int b) { return asc ? LessBy(col, a, b) : LessBy(col, b, a); });
    };
    if (D->sortCol == COL_TIME) {
        sortView();                                   // one sort serves both the list and the gaps
        computeGaps(D->view, !D->sortAsc);            // ties are impossible (file+line), so descending = exact reverse
    } else {
        bool inTimeOrder = true;                      // D->view is in file/line order here
        for (size_t i = 1; i < D->view.size() && inTimeOrder; ++i)
            if (LessBy(COL_TIME, D->view[i], D->view[i - 1])) inTimeOrder = false;
        if (inTimeOrder) computeGaps(D->view, false);
        else {
            std::vector<int> byTime(D->view);
            std::stable_sort(byTime.begin(), byTime.end(), [](int a, int b) { return LessBy(COL_TIME, a, b); });
            computeGaps(byTime, false);
        }
        if (D->sortCol >= 0) sortView();              // after the gaps: sorting by "Delta prev" needs them
        else if (D->files.size() > 1)                 // merged tab in file order: tail appends out of order
            std::stable_sort(D->view.begin(), D->view.end(), [](int a, int b) { return LessBy(-1, a, b); });
    }
    D->delta.resize(D->view.size());
    for (size_t i = 0; i < D->view.size(); ++i) D->delta[i] = D->gap[D->view[i]];
    // The list keeps selection by ROW NUMBER, and row numbers now point at different log lines,
    // so drop the old selection before resizing and re-select the same LOG LINE afterwards.
    ListView_SetItemState(g_hList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(g_hList, (int)D->view.size(), LVSICF_NOSCROLL);
    InvalidateRect(g_hList, nullptr, FALSE);
    UpdateSortArrows();
    if (selEntry >= 0) {
        int r = ViewRowOfEntry(selEntry);
        if (r >= 0) SelectRow(r);
        else if (!g_suppressDetail) ShowDetail(-1);   // the selected line was filtered out: don't keep showing it
    }
    UpdateStatus();
}

// force = always refill (tab switch). Otherwise the list is left alone when the set of components is
// unchanged, or while the user has the drop-down open (tail refreshes would otherwise close it).
static void RebuildComponentCombo(bool force) {
    static const Doc* s_doc = nullptr;
    static std::vector<std::wstring> s_items;
    std::set<std::wstring> compSet;
    for (auto& e : D->entries) if (!e.comp.empty()) compSet.insert(e.comp);
    std::vector<std::wstring> comps(compSet.begin(), compSet.end());
    if (!force) {
        if (s_doc == D && comps == s_items) return;
        if (SendMessageW(g_hComp, CB_GETDROPPEDSTATE, 0, 0)) return;   // try again on the next refresh
    }
    s_doc = D; s_items = comps;
    SendMessageW(g_hComp, CB_RESETCONTENT, 0, 0);
    SendMessageW(g_hComp, CB_ADDSTRING, 0, (LPARAM)L"(All components)");
    int sel = 0, i = 1;
    for (auto& c : comps) {
        SendMessageW(g_hComp, CB_ADDSTRING, 0, (LPARAM)c.c_str());
        if (!D->compFilter.empty() && _wcsicmp(c.c_str(), D->compFilter.c_str()) == 0) sel = i;
        ++i;
    }
    if (sel == 0) D->compFilter.clear();
    SendMessageW(g_hComp, CB_SETCURSEL, sel, 0);
}

static void SetFileColumnVisible() {
    ListView_SetColumnWidth(g_hList, COL_FILE, D->files.size() > 1 ? S(150) : 0);
}

// ------------------------------------------------------------------ tabs
static int DocIndex(const Doc* d) {
    for (size_t i = 0; i < g_docs.size(); ++i) if (g_docs[i] == d) return (int)i;
    return -1;
}

static std::wstring TabLabel(const Doc* d) {
    std::wstring s;
    if (d->files.empty()) s = L"(empty)";
    else if (d->files.size() == 1) {
        s = LastPart(d->files[0].path);
        const std::wstring& p = d->files[0].path;     // \\PC01\C$\... -> "AppEnforce.log - PC01"
        if (p.size() > 2 && p[0] == L'\\' && p[1] == L'\\') {
            size_t e = p.find(L'\\', 2);
            s += L" - " + p.substr(2, e == std::wstring::npos ? std::wstring::npos : e - 2);
        }
    }
    else s = LastPart(d->files[0].path) + Fmt(L" +%d merged", (int)d->files.size() - 1);
    if (d->updated) s += L"  \x25CF";   // dot = new lines arrived while in the background
    return s;
}

static void RefreshTabLabel(const Doc* d) {
    int i = DocIndex(d); if (i < 0) return;
    std::wstring t = TabLabel(d);
    TCITEMW ti{}; ti.mask = TCIF_TEXT; ti.pszText = (LPWSTR)t.c_str();
    TabCtrl_SetItem(g_hTab, i, &ti);
}

static void RecomputeDefaultBias(Doc& d) {
    // Logs without a timezone (SCClient.log etc.) borrow the bias of the other logs, else this PC's zone
    for (auto it = d.entries.rbegin(); it != d.entries.rend(); ++it) if (it->hasBias) { d.defaultBias = it->bias; return; }
    TIME_ZONE_INFORMATION tzi{}; DWORD r = GetTimeZoneInformation(&tzi);
    d.defaultBias = tzi.Bias + (r == TIME_ZONE_ID_DAYLIGHT ? tzi.DaylightBias : r == TIME_ZONE_ID_STANDARD ? tzi.StandardBias : 0);
}

// Parse every file of a document. 'lost' counts the files that were read before and can't be reached
// now. A file that is simply gone is not lost: its PC answered.
static bool LoadDocData(Doc& d, int& lost) {
    // a rolled-over file that has disappeared can't be re-read: drop it on a full reload
    for (size_t i = d.files.size(); i-- > 0;) if (d.files[i].detached) d.files.erase(d.files.begin() + i);
    d.entries.clear();
    bool any = false;
    lost = 0;
    for (int i = 0; i < (int)d.files.size(); ++i) {
        const bool had = d.files[i].haveId;
        const DWORD e = LoadFile(d, i);
        if (!e) any = true;
        else if (had && e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) ++lost;
    }
    RecomputeDefaultBias(d);
    return any;
}

// ConfigMgr rolls a full log over by RENAMING it (AppEnforce.log -> AppEnforce-20261213-003000.log) and
// starting a new file. The renamed file keeps its file ID, so look for that ID in the same folder.
static std::wstring FindRolledOverFile(const FileInfo& f) {
    size_t slash = f.path.find_last_of(L"\\/");
    std::wstring dir = slash == std::wstring::npos ? L"." : f.path.substr(0, slash);
    std::wstring name = LastPart(f.path);
    size_t dot = name.find_last_of(L'.');
    std::wstring stem = dot == std::wstring::npos ? name : name.substr(0, dot);
    WIN32_FIND_DATAW fd;
    HANDLE fh = FindFirstFileW((dir + L"\\" + stem + L"*").c_str(), &fd);
    if (fh == INVALID_HANDLE_VALUE) return L"";
    std::wstring found;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring cand = dir + L"\\" + fd.cFileName;
        if (_wcsicmp(cand.c_str(), f.path.c_str()) == 0) continue;
        HANDLE h = CreateFileW(cand.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        BY_HANDLE_FILE_INFORMATION bhi{};
        bool same = GetFileInformationByHandle(h, &bhi) && bhi.dwVolumeSerialNumber == f.volSerial &&
                    bhi.nFileIndexHigh == f.idHigh && bhi.nFileIndexLow == f.idLow;
        CloseHandle(h);
        if (same) { found = cand; break; }
    } while (FindNextFileW(fh, &fd));
    FindClose(fh);
    return found;
}

enum { APPEND_NOTHING, APPEND_DONE, APPEND_NEED_FULL, APPEND_FAILED };

// Tail without re-reading: parse only the bytes added since the last read. d has the files of a tab but
// not its lines, and gets the new lines only. On a rollover the lines already loaded stay, re-labelled
// as the renamed file, and the new live file is read from the start. remap receives
// (old file index -> new file index), so that the lines and the selection can be moved over.
static int AppendDocData(Doc& d, std::vector<std::pair<int, int>>& remap) {
    int result = APPEND_NOTHING;
    int nFiles = (int)d.files.size();
    for (int i = 0; i < nFiles; ++i) {
        FileInfo& f = d.files[i];
        if (f.detached) continue;
        FileInfo probe = f; std::string none; DWORD vs = 0, hi = 0, lo = 0;
        if (ReadBytes(f.path, ~0ULL, none, probe, &vs, &hi, &lo)) continue;         // briefly missing: try next tick
        if (!f.haveId || f.format != FMT_CCM) return APPEND_NEED_FULL;
        if (vs != f.volSerial || hi != f.idHigh || lo != f.idLow) {                   // rolled over
            FileInfo old = f;
            std::wstring renamed = FindRolledOverFile(old);
            if (renamed.empty()) { old.detached = true; old.path += L" (rolled over)"; }
            else old.path = renamed;
            int n = (int)d.files.size();
            d.files.push_back(old);                                                   // invalidates f
            remap.push_back({ i, n });
            FileInfo& live = d.files[i];
            live.haveId = false; live.format = FMT_NONE; live.parsedBytes = 0; live.nextLine = 1;
            LoadFile(d, i);
            result = APPEND_DONE;
            continue;
        }
        if (probe.size < f.parsedBytes) return APPEND_NEED_FULL;                      // truncated / rewritten
        f.size = probe.size; f.mtime = probe.mtime;
        if (probe.size == f.parsedBytes) continue;
        std::string bytes;
        if (ReadBytes(f.path, f.parsedBytes, bytes, f)) continue;
        std::wstring t = DecodeBytes(bytes.data(), bytes.size(), f.enc, false);
        size_t consumed = ParseCcm(d.entries, t, i, f.nextLine);
        f.parsedBytes += BytesOf(t, consumed, f.enc);
        f.nextLine += (int)std::count(t.begin(), t.begin() + consumed, L'\n');
        if (!d.entries.empty()) result = APPEND_DONE;
    }
    return result;
}

// ------------------------------------------------------------------ background reading
// A log on another PC can take half a minute to fail when that PC goes offline. Every read therefore
// runs on its own thread and hands its result to the window, which only puts it on screen.
enum LoadKind { LOAD_FULL, LOAD_TAIL, LOAD_CHECK, LOAD_CATCHUP };     // everything / new lines if any / only look / new lines
struct Load {
    int id = 0, gen = 0;
    LoadKind kind = LOAD_FULL;
    bool keep = false;                               // keep the scroll position and selection
    Doc work;                                        // the tab's files, and what was read
    std::vector<std::pair<int, int>> remap;
    int result = APPEND_FAILED, lost = 0;
    bool changed = false, any = false;
    ULONGLONG took = 0;
};

static bool FilesChanged(const Doc& d) {
    for (auto& f : d.files) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(f.path.c_str(), GetFileExInfoStandard, &fa)) continue;
        ULONGLONG sz = ((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        if (sz != f.size || CompareFileTime(&fa.ftLastWriteTime, &f.mtime) != 0) return true;
    }
    return false;
}

static void ReadLoad(Load& l) {
    if (l.kind == LOAD_TAIL || l.kind == LOAD_CHECK) {
        l.changed = FilesChanged(l.work);
        if (!l.changed || l.kind == LOAD_CHECK) { l.result = APPEND_NOTHING; return; }
    }
    if (l.kind != LOAD_FULL) {
        l.result = AppendDocData(l.work, l.remap);
        if (l.result != APPEND_NEED_FULL) return;
    }
    l.any = LoadDocData(l.work, l.lost);
    l.result = l.any && (!l.lost || l.kind == LOAD_FULL) ? APPEND_NEED_FULL : APPEND_FAILED;
}

static Doc* DocById(int id) {
    for (Doc* d : g_docs) if (d->id == id) return d;
    return nullptr;
}

// Runs something that opens a window: now, or once Settings or the question that is open has closed.
static std::vector<std::function<void()>> g_waiting;
static void WhenFree(std::function<void()> f) {
    if (IsWindowEnabled(g_main)) { f(); return; }
    g_waiting.push_back(std::move(f));
    SetTimer(g_hMain, TMR_WAIT, 300, nullptr);
}
static void RunWaiting() {
    if (!IsWindowEnabled(g_main)) return;
    KillTimer(g_hMain, TMR_WAIT);
    std::vector<std::function<void()>> v;
    v.swap(g_waiting);
    for (auto& f : v) WhenFree(std::move(f));        // the first one may open a window that the next has to wait for
}

static int g_checking = 0;                           // looks at files to open that are still running
static bool g_testing = false;                       // connection test running
static void UpdateBusy() {
    bool on = g_testing || g_checking > 0;
    for (Doc* d : g_docs) if (d->loading && d->opening) on = true;
    PageBusy(pgLogs, on);
}

static void StartLoad(Doc* d, LoadKind kind, bool keep) {
    if (kind != LOAD_FULL && d->loading) return;
    if (kind == LOAD_FULL) { ++d->gen; d->ready.reset(); }
    d->loading = true;
    Load* l = new Load;
    l->id = d->id; l->gen = d->gen; l->kind = kind; l->keep = keep;
    l->work.files = d->ready ? d->ready->work.files : d->files;
    const HWND to = g_hMain;
    std::thread([l, to] {
        const ULONGLONG t0 = GetTickCount64();
        try { ReadLoad(*l); } catch (const std::exception&) { l->result = APPEND_FAILED; }     // a log too big for memory
        l->took = GetTickCount64() - t0;
        if (!PostMessageW(to, WM_APP_LOADED, 0, (LPARAM)l)) delete l;     // window already closed
    }).detach();
    UpdateBusy();
    if (d == D && d->opening) UpdateStatus();
}

// Is the active tab's list scrolled to the end? Only measured while the list is actually visible:
// when the window is minimized the list has zero height and would always look "not at the end",
// which used to switch following off for good. In that case the last known answer is kept.
static void UpdateFollowing() {
    if (IsIconic(g_main) || !IsWindowVisible(g_hMain)) return;
    RECT rc{}; GetClientRect(g_hList, &rc);
    int per = ListView_GetCountPerPage(g_hList);
    if (rc.bottom - rc.top <= 0 || per <= 0) return;
    int top = ListView_GetTopIndex(g_hList);
    D->following = D->view.empty() || top + per >= (int)D->view.size();
}

// Put what was read into the ACTIVE tab and refresh the UI. With 'keep' the list scroll, every selected line, the focused line and the detail pane's own
// scroll position survive the reload (tail refreshes happen every second while a log is being written).
static void ShowLoad(Load& l) {
    const bool keepPosition = l.keep, incremental = l.result == APPEND_DONE;
    std::set<std::pair<int, int>> selIds;              // (file, line) of every selected row
    int focusFile = -1, focusLine = -1;
    int nSel = ListView_GetSelectedCount(g_hList);
    // Only a real Ctrl+A keeps "everything selected" (new lines included). A single selected row in a
    // one-row view used to look like "all selected" and then every new line got selected too.
    if (D->selectAll && nSel != (int)D->view.size()) D->selectAll = false;   // selection changed since Ctrl+A
    bool allSelected = D->selectAll && nSel > 0;
    if (!allSelected)
        for (int r = ListView_GetNextItem(g_hList, -1, LVNI_SELECTED); r >= 0 && r < (int)D->view.size(); r = ListView_GetNextItem(g_hList, r, LVNI_SELECTED))
            selIds.insert({ D->entries[D->view[r]].fileIdx, D->entries[D->view[r]].line });
    int fr = ListView_GetNextItem(g_hList, -1, LVNI_FOCUSED);
    if (fr >= 0 && fr < (int)D->view.size()) { focusFile = D->entries[D->view[fr]].fileIdx; focusLine = D->entries[D->view[fr]].line; }
    int shownFile = -1, shownLine = -1;
    if (D->shownEntry >= 0 && D->shownEntry < (int)D->entries.size()) { shownFile = D->entries[D->shownEntry].fileIdx; shownLine = D->entries[D->shownEntry].line; }
    POINT detailScroll{}; SendMessageW(g_hDetail, EM_GETSCROLLPOS, 0, (LPARAM)&detailScroll);
    UpdateFollowing();
    bool atBottom = D->following;

    for (auto& m : l.remap) {                                    // rollover moved old lines to a new file index
        std::set<std::pair<int, int>> moved;
        for (auto id : selIds) moved.insert(id.first == m.first ? std::make_pair(m.second, id.second) : id);
        selIds.swap(moved);
        if (focusFile == m.first) focusFile = m.second;
        if (shownFile == m.first) shownFile = m.second;
        if (incremental) for (auto& e : D->entries) if (e.fileIdx == m.first) e.fileIdx = m.second;
        if (D->sortCol < 0) { D->sortCol = COL_TIME; D->sortAsc = true; }      // two files now: show by time
    }
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    g_suppressDetail = true;
    D->files = std::move(l.work.files);
    if (incremental) {
        D->entries.insert(D->entries.end(), std::make_move_iterator(l.work.entries.begin()), std::make_move_iterator(l.work.entries.end()));
        RecomputeDefaultBias(*D);
    } else {
        D->view.clear(); D->delta.clear(); D->gap.clear(); D->shownEntry = -1;
        D->entries = std::move(l.work.entries);
        D->defaultBias = l.work.defaultBias;
    }
    D->stale = false;
    D->everLoaded = true;
    RebuildComponentCombo(false);
    ApplyFilter(false);
    SetFileColumnVisible();
    RefreshTabLabel(D);

    int newShown = -1;
    if (keepPosition) {
        if (allSelected) ListView_SetItemState(g_hList, -1, LVIS_SELECTED, LVIS_SELECTED);
        for (size_t v = 0; v < D->view.size(); ++v) {
            const Entry& e = D->entries[D->view[v]];
            UINT st = 0;
            if (!allSelected && selIds.count({ e.fileIdx, e.line })) st |= LVIS_SELECTED;
            if (e.fileIdx == focusFile && e.line == focusLine) { st |= LVIS_FOCUSED; newShown = D->view[v]; }
            if (st) ListView_SetItemState(g_hList, (int)v, st, st);   // no EnsureVisible: never move the user's scroll
        }
    }
    if (g_tail && atBottom && !D->view.empty()) ListView_EnsureVisible(g_hList, (int)D->view.size() - 1, FALSE);
    g_suppressDetail = false;
    SetCursor(old);

    ShowDetail(newShown);
    if (newShown >= 0 && D->entries[newShown].fileIdx == shownFile && D->entries[newShown].line == shownLine)
        SendMessageW(g_hDetail, EM_SETSCROLLPOS, 0, (LPARAM)&detailScroll);   // same line: keep reading where you were
    if (D->opening) {                                            // pick a sensible starting row
        D->opening = false;
        if (D->files.size() > 1 || g_tail) { if (!D->view.empty()) SelectRow((int)D->view.size() - 1); }
        else if (!D->view.empty()) SelectRow(0);
        UpdateStatus();
    }
}

// Re-filter and draw the detail pane exactly once (the search highlight in it depends on the filter).
static void RefilterAndShowDetail() {
    g_suppressDetail = true;
    ApplyFilter();
    g_suppressDetail = false;
    int r = ListView_GetNextItem(g_hList, -1, LVNI_FOCUSED);
    ShowDetail(r >= 0 && r < (int)D->view.size() ? D->view[r] : -1);
}

// Read the filter box into the active tab and re-filter (runs 250 ms after the last keystroke).
static bool g_filterPending = false;
static void ApplyFilterText() {
    KillTimer(g_hMain, TMR_FILTER);
    g_filterPending = false;
    std::wstring f = WindowText(g_hFilter); D->filterNegate = false;
    if (!f.empty() && f[0] == L'!') { D->filterNegate = true; f = f.substr(1); }
    D->filterLower = Lower(f);
    if (D->filterLower.empty()) D->filterNegate = false;
    RefilterAndShowDetail();
}

// Remember the list position / filter text of the active tab before another tab is shown.
static void SaveDocUi() {
    if (DocIndex(D) < 0) return;
    if (g_filterPending) ApplyFilterText();   // typed text not applied yet: apply it to THIS tab first
    D->savedTop = ListView_GetTopIndex(g_hList);
    D->savedFocus = ListView_GetNextItem(g_hList, -1, LVNI_FOCUSED);
    D->savedSel.clear();
    if (!D->selectAll)   // Ctrl+A is restored from its flag, no need to list every row
        for (int r = ListView_GetNextItem(g_hList, -1, LVNI_SELECTED); r >= 0; r = ListView_GetNextItem(g_hList, r, LVNI_SELECTED))
            D->savedSel.push_back(r);
    SendMessageW(g_hDetail, EM_GETSCROLLPOS, 0, (LPARAM)&D->savedDetailScroll);
    UpdateFollowing();
    D->filterText = WindowText(g_hFilter);
}

// Put the active tab's state back into the shared controls.
static void RestoreDocUi() {
    g_switching = true;
    SetWindowTextW(g_hFilter, D->filterText.c_str());
    SetChecked(g_hHilite, D->hiliteMode);
    SendMessageW(g_hLevel, CB_SETCURSEL, D->level, 0);
    RebuildComponentCombo(true);
    g_switching = false;

    ListView_SetItemState(g_hList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(g_hList, (int)D->view.size(), 0);
    SetFileColumnVisible();
    UpdateSortArrows();
    int n = (int)D->view.size();
    if (n > 0) {
        g_suppressDetail = true;                       // the detail pane is drawn once, below
        if (D->selectAll) { ListView_SetItemState(g_hList, -1, LVIS_SELECTED, LVIS_SELECTED); }
        else { for (int r : D->savedSel) if (r >= 0 && r < n) { ListView_SetItemState(g_hList, r, LVIS_SELECTED, LVIS_SELECTED); } }
        if (D->savedFocus >= 0 && D->savedFocus < n)
            ListView_SetItemState(g_hList, D->savedFocus, LVIS_FOCUSED, LVIS_FOCUSED);
        g_suppressDetail = false;
        int top = std::min(std::max(D->savedTop, 0), n - 1);
        RECT rc{}; ListView_GetItemRect(g_hList, 0, &rc, LVIR_BOUNDS);
        int cur = ListView_GetTopIndex(g_hList);
        if (rc.bottom > rc.top) ListView_Scroll(g_hList, 0, (top - cur) * (rc.bottom - rc.top));
        if (g_tail && D->following) ListView_EnsureVisible(g_hList, n - 1, FALSE);   // follow only if it was following
    }
    InvalidateRect(g_hList, nullptr, TRUE);
    ShowDetail(D->shownEntry);
    SendMessageW(g_hDetail, EM_SETSCROLLPOS, 0, (LPARAM)&D->savedDetailScroll);
    if (D->ready) {                       // was read while hidden, and may have grown since
        const bool stale = D->stale;
        auto l = std::move(D->ready);
        D->ready.reset();
        ShowLoad(*l);
        D->stale = stale;
    }
    if (D->stale) StartLoad(D, LOAD_CATCHUP, true);       // Tail saw changes while hidden (keeps selection and detail scroll)
    UpdateStatus();
}

static void SwitchToTab(int i) {
    if (i < 0 || i >= (int)g_docs.size()) return;
    if (g_docs[i] != D) { SaveDocUi(); D = g_docs[i]; }
    TabCtrl_SetCurSel(g_hTab, i);
    if (D->updated) { D->updated = false; RefreshTabLabel(D); }
    RestoreDocUi();
}

static Doc* AddDocTab(Doc* d) {
    static int s_id = 0;
    d->id = ++s_id;
    g_docs.push_back(d);
    std::wstring t = TabLabel(d);
    TCITEMW ti{}; ti.mask = TCIF_TEXT; ti.pszText = (LPWSTR)t.c_str();
    TabCtrl_InsertItem(g_hTab, (int)g_docs.size() - 1, &ti);
    if (g_docs.size() == 1) Layout();     // first tab: show the tab strip
    SwitchToTab((int)g_docs.size() - 1);
    return d;
}

static void CloseTab(int i) {
    if (i < 0 || i >= (int)g_docs.size()) return;
    Doc* d = g_docs[i];
    bool wasActive = (d == D);
    g_docs.erase(g_docs.begin() + i);
    TabCtrl_DeleteItem(g_hTab, i);
    if (wasActive) { g_emptyDoc = Doc(); D = &g_emptyDoc; }
    delete d;
    if (g_docs.empty()) { D = &g_emptyDoc; RestoreDocUi(); Layout(); return; }
    if (wasActive) SwitchToTab(std::min(i, (int)g_docs.size() - 1));
    else { TabCtrl_SetCurSel(g_hTab, DocIndex(D)); }
}

static void CloseOtherTabs(int keep) {
    Doc* k = (keep >= 0 && keep < (int)g_docs.size()) ? g_docs[keep] : nullptr;
    for (int i = (int)g_docs.size() - 1; i >= 0; --i) if (g_docs[i] != k) CloseTab(i);
    if (k) SwitchToTab(DocIndex(k));
}

// A background read has finished.
static void OnLoaded(Load* raw) {
    std::shared_ptr<Load> l(raw);
    Doc* d = DocById(l->id);
    if (!d || d->gen != l->gen) return;              // closed, or read again since
    d->loading = false;
    // A PC that answers slowly, or not at all, is asked less often.
    if (l->kind != LOAD_FULL) d->nextTail = GetTickCount64() + std::min<ULONGLONG>(30000, l->took * 4);
    if (l->result == APPEND_FAILED || (l->kind == LOAD_FULL && l->lost && !d->opening)) {
        d->stale = false;
        d->nextTail = std::max(d->nextTail, GetTickCount64() + 5000);
        const bool asked = l->kind == LOAD_FULL, wasOpening = d->opening;
        if (asked) d->opening = false;
        UpdateBusy();
        if (asked && wasOpening) {
            const int id = d->id;
            WhenFree([id] {
                MessageBoxW(g_main, L"The file(s) could not be read.", TEXT(APP_NAME), MB_ICONWARNING);
                Doc* x = DocById(id);
                if (x && !x->everLoaded && !x->loading) { CloseTab(DocIndex(x)); Layout(); }
            });
        }
        if (d == D) UpdateStatus();
        if (asked && !wasOpening && d == D) PageStatus(pgLogs, LastPart(d->files[0].path) + L" can't be read right now, so this is what was read before.");
        return;
    }
    if (l->result == APPEND_NOTHING) {
        if (l->kind == LOAD_CHECK ? l->changed : false) {
            d->stale = true;                         // read when the tab is shown
            if (d != D && !d->updated) { d->updated = true; RefreshTabLabel(d); }
        } else if (l->kind != LOAD_CHECK) { d->files = std::move(l->work.files); d->stale = false; }
    }
    else if (d == D) ShowLoad(*l);
    else if (l->kind == LOAD_FULL) d->ready = l;
    else { d->stale = true; if (!d->updated) { d->updated = true; RefreshTabLabel(d); } }
    if (d == D && d->stale) StartLoad(d, LOAD_CATCHUP, true);
    UpdateBusy();
}

enum OpenMode { OPEN_NEW_TABS, OPEN_MERGED_TAB, OPEN_ADD_TO_CURRENT };

struct Opening { std::vector<std::wstring> in, good; std::wstring bad; OpenMode mode = OPEN_NEW_TABS; int target = 0; };

// Weeds out anything that can't be opened (missing files, folders) BEFORE a tab is created for it.
static void CheckPaths(Opening& o) {
    for (auto& fp : o.in) {
        DWORD attr = GetFileAttributesW(fp.c_str());
        HANDLE h = INVALID_HANDLE_VALUE;
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))
            h = CreateFileW(fp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { o.bad += L"\n" + fp + ((attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) ? L"   (folder)" : L""); continue; }
        CloseHandle(h);
        o.good.push_back(fp);
    }
}

// Looks at the files in the background. OpenChecked carries on from there.
static void OpenFiles(const std::vector<std::wstring>& rawPaths, OpenMode mode) {
    if (rawPaths.empty()) return;
    Opening* o = new Opening;
    o->mode = mode;
    o->target = D->id;
    std::vector<wchar_t> full(32768);
    for (auto& p : rawPaths) {        // relative command-line paths would break once the current folder changes
        DWORD n = GetFullPathNameW(p.c_str(), (DWORD)full.size(), full.data(), nullptr);
        o->in.push_back((n > 0 && n < full.size()) ? std::wstring(full.data(), n) : p);
    }
    ++g_checking;
    UpdateBusy();
    PageStatus(pgLogs, L"Opening " + (rawPaths.size() == 1 ? LastPart(o->in[0]) : CountText(rawPaths.size(), L"log")) + L"...");
    const HWND to = g_hMain;
    std::thread([o, to] {
        CheckPaths(*o);
        if (!PostMessageW(to, WM_APP_CHECKED, 0, (LPARAM)o)) delete o;
    }).detach();
}

static void OpenChecked(const Opening& o) {
    if (!o.bad.empty()) MessageBoxW(g_main, (L"These could not be opened:\n" + o.bad).c_str(), TEXT(APP_NAME), MB_ICONWARNING);
    const std::vector<std::wstring>& paths = o.good;
    OpenMode mode = o.mode;
    if (paths.empty()) return;
    if (mode == OPEN_ADD_TO_CURRENT) {               // the tab that was showing when this was asked for
        if (Doc* d = DocById(o.target)) { if (d != D) SwitchToTab(DocIndex(d)); }
        else mode = OPEN_MERGED_TAB;
    }
    if (mode == OPEN_MERGED_TAB && paths.size() == 1) mode = OPEN_NEW_TABS;

    if (mode == OPEN_NEW_TABS) {
        for (auto& p : paths) {
            int existing = -1;           // already open on its own? just switch to it
            for (size_t i = 0; i < g_docs.size(); ++i)
                if (g_docs[i]->files.size() == 1 && _wcsicmp(g_docs[i]->files[0].path.c_str(), p.c_str()) == 0) existing = (int)i;
            if (existing >= 0) { SwitchToTab(existing); StartLoad(D, LOAD_FULL, true); continue; }
            Doc* d = new Doc; FileInfo fi; fi.path = p; d->files.push_back(fi);
            d->opening = true;
            AddDocTab(d);
            StartLoad(d, LOAD_FULL, false);
        }
        return;
    }
    Doc* d = D;
    if (mode == OPEN_MERGED_TAB) d = AddDocTab(new Doc);
    size_t filesBefore = d->files.size();
    for (auto& p : paths) {
        bool dup = false;
        for (auto& f : d->files) if (_wcsicmp(f.path.c_str(), p.c_str()) == 0) dup = true;
        if (!dup) { FileInfo fi; fi.path = p; d->files.push_back(fi); }
    }
    // Becoming a merged tab (or still in plain file order) -> sort by time so the logs interleave.
    // A sort the user picked on an already-merged tab is kept.
    if (d->files.size() > 1 && (filesBefore <= 1 || d->sortCol < 0)) { d->sortCol = COL_TIME; d->sortAsc = true; }
    d->opening = true;
    StartLoad(d, LOAD_FULL, false);
}
static void OnChecked(Opening* raw) {
    std::shared_ptr<Opening> o(raw);
    --g_checking;
    WhenFree([o] { OpenChecked(*o); UpdateStatus(); UpdateBusy(); });
}

static void DoOpenDialog(OpenMode mode, const wchar_t* initialDir = nullptr) {
    std::vector<wchar_t> buf(65536, 0);
    OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof ofn; ofn.hwndOwner = g_main;
    ofn.lpstrInitialDir = initialDir;
    ofn.lpstrFilter = L"Log files (*.log;*.lo_)\0*.log;*.lo_\0All files (*.*)\0*.*\0";
    ofn.lpstrFile = buf.data(); ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrTitle = initialDir ? L"Open remote log file(s) - each opens in its own tab"
                   : mode == OPEN_NEW_TABS ? L"Open log file(s) - each opens in its own tab"
                   : mode == OPEN_MERGED_TAB ? L"Open logs merged into ONE tab (one timeline)"
                   : L"Add log file(s) to the current tab (merge)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return;
    std::vector<std::wstring> paths;
    std::wstring first = buf.data();
    const wchar_t* p = buf.data() + first.size() + 1;
    if (!*p) paths.push_back(first);
    else for (; *p; p += wcslen(p) + 1) paths.push_back(first + L"\\" + p);
    OpenFiles(paths, mode);
}

// ------------------------------------------------------------------ detail pane
static std::wstring PrettyXmlIfOneLine(const std::wstring& s) {
    size_t lt = s.find(L'<');
    if (lt == std::wstring::npos || s.find(L'\n') != std::wstring::npos || s.find(L"><") == std::wstring::npos) return s;
    std::wstring out = s.substr(0, lt);
    int depth = 0; bool lastText = false; size_t i = lt;
    while (i < s.size()) {
        if (s[i] == L'<') {
            size_t j = s.find(L'>', i); if (j == std::wstring::npos) { out += s.substr(i); break; }
            std::wstring tag = s.substr(i, j - i + 1);
            bool closing = tag.size() > 1 && tag[1] == L'/';
            bool self = tag.size() > 2 && (tag[tag.size() - 2] == L'/' || tag[1] == L'?' || tag[1] == L'!');
            if (closing) --depth;
            if (!(closing && lastText)) { out += L'\n'; out.append(std::max(depth, 0) * 2, L' '); }
            out += tag;
            if (!closing && !self) ++depth;
            lastText = false; i = j + 1;
        } else {
            size_t j = s.find(L'<', i); if (j == std::wstring::npos) j = s.size();
            std::wstring txt = Trim(s.substr(i, j - i));
            if (!txt.empty()) { out += txt; lastText = true; }
            i = j;
        }
    }
    return out;
}

// The detail pane is rendered as ONE RTF document: every character gets a colour / highlight / bold
// attribute in a plain array, and the array is turned into RTF runs in a single pass. (The old way
// selected and formatted each coloured piece separately, which re-laid out the text thousands of
// times on big XML messages and had to give up after 4000 tags.)
struct RtfAttr { unsigned char fg = 0, bk = 0; bool bold = false; };

static std::string BuildRtf(const std::wstring& text, const std::vector<RtfAttr>& at, const std::vector<COLORREF>& colors) {
    std::string r;
    r.reserve(text.size() + text.size() / 4 + 256);
    r += "{\\rtf1\\ansi\\ansicpg1252\\deff0{\\fonttbl{\\f0\\fmodern Consolas;}}{\\colortbl ;";
    char buf[64];
    for (COLORREF c : colors) { snprintf(buf, sizeof buf, "\\red%d\\green%d\\blue%d;", GetRValue(c), GetGValue(c), GetBValue(c)); r += buf; }
    r += "}\\f0\\fs20 ";
    RtfAttr cur; cur.fg = 255;                       // force the first run header
    for (size_t i = 0; i < text.size(); ++i) {
        const RtfAttr& a = at[i];
        if (a.fg != cur.fg || a.bk != cur.bk || a.bold != cur.bold) {
            snprintf(buf, sizeof buf, "\\cf%d\\highlight%d%s ", a.fg, a.bk, a.bold ? "\\b" : "\\b0");
            r += buf; cur = a;
        }
        wchar_t c = text[i];
        if (c == L'\r') r += "\\par\r\n";
        else if (c == L'\t') r += "\\tab ";
        else if (c == L'\\' || c == L'{' || c == L'}') { r += '\\'; r += (char)c; }
        else if (c >= 0x20 && c < 0x80) r += (char)c;
        else if (c < 0x20) r += ' ';
        else { snprintf(buf, sizeof buf, "\\u%d?", (int)(short)c); r += buf; }
    }
    r += "}";
    return r;
}

static void ShowDetail(int idx) {
    KillTimer(g_hMain, TMR_DETAIL);                  // a direct draw replaces any pending (debounced) one
    D->shownEntry = idx;
    SendMessageW(g_hDetail, EM_SETBKGNDCOLOR, 0, C->bk);
    if (idx < 0 || idx >= (int)D->entries.size()) {
        CHARFORMAT2W base{}; base.cbSize = sizeof base; base.dwMask = CFM_COLOR | CFM_BOLD | CFM_BACKCOLOR | CFM_FACE | CFM_SIZE;
        base.crTextColor = C->fg; base.crBackColor = C->bk; wcscpy_s(base.szFaceName, L"Consolas"); base.yHeight = 10 * 20;
        SetWindowTextW(g_hDetail, D->entries.empty() ? L"Open logs with Ctrl+O or drag .log files onto this page - each log opens in its own tab.\rCtrl+M (or Ctrl+drop) merges several logs into ONE tab as a single timeline; Shift+drop adds to the current tab." : L"");
        SendMessageW(g_hDetail, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&base);
        return;
    }
    const Entry& e = D->entries[idx];
    std::wstring hdr = TypeName(e.type);
    std::wstring tz;
    { int off = -(e.hasBias ? e.bias : D->defaultBias);
      tz = Fmt(L" (UTC%c%02d:%02d%ls)", off >= 0 ? L'+' : L'-', abs(off) / 60, abs(off) % 60, e.hasBias ? L"" : L", assumed - log has no timezone"); }
    std::wstring timeStr = FormatTime(DisplayTime(e)) + (g_utc ? std::wstring(L" UTC") + (e.hasBias ? L"" : L" (zone assumed)") : tz);
    std::wstring line2 = L"Time: " + (timeStr.empty() ? std::wstring(L"(none)") : timeStr)
        + L"    Component: " + (e.comp.empty() ? L"-" : e.comp)
        + (e.hasThread ? Fmt(L"    Thread: %lu (0x%lX)", e.thread, e.thread) : L"");
    std::wstring line3 = (e.source.empty() ? L"" : L"Source: " + e.source + L"    ")
        + Fmt(L"Log: %ls  line %d", D->files.empty() ? L"" : LastPart(D->files[e.fileIdx].path).c_str(), e.line);

    std::wstring body = PrettyXmlIfOneLine(e.msg);
    auto codes = FindCodes(e.msg);

    std::wstring text = hdr + L"\r" + line2 + L"\r" + line3 + L"\r\r";
    size_t bodyStart = text.size();
    for (wchar_t c : body) text += (c == L'\n') ? L'\r' : c;
    size_t bodyEnd = text.size();
    std::vector<std::pair<size_t, size_t>> codeRanges;
    static const wchar_t kCodesHeading[] = L"Codes found in this line:";
    size_t codesHdr = std::wstring::npos;
    if (!codes.empty()) {
        text += L"\r\r"; codesHdr = text.size();
        text += kCodesHeading; text += L"\r";
        for (auto& c : codes) {
            size_t a = text.size();
            std::wstring lbl = Fmt(L"  %-12ls", c.first.c_str());
            if (c.first.compare(0, 2, L"0x") != 0) lbl += Fmt(L"(0x%08lX) ", c.second);
            text += lbl;
            codeRanges.push_back({ a, text.size() });
            text += L"  " + LookupCode(c.second) + L"\r";
        }
    }

    // ---- attributes: colour table index 0 = "auto" (text colour / no highlight)
    std::vector<COLORREF> colors;
    auto ci = [&](COLORREF c) -> unsigned char {
        for (size_t i = 0; i < colors.size(); ++i) if (colors[i] == c) return (unsigned char)(i + 1);
        colors.push_back(c); return (unsigned char)colors.size();
    };
    RtfAttr def; def.fg = ci(C->fg); def.bk = 0;
    std::vector<RtfAttr> at(text.size(), def);
    auto paint = [&](size_t a, size_t b, COLORREF fg, bool bold, COLORREF bk = CLR_INVALID) {
        unsigned char f = ci(fg), k = bk == CLR_INVALID ? 0 : ci(bk);
        for (size_t i = a; i < b && i < at.size(); ++i) { at[i].fg = f; at[i].bold = bold; if (bk != CLR_INVALID) at[i].bk = k; }
    };
    COLORREF typeFg = e.type == 3 ? C->errFg : e.type == 2 ? C->warnFg : e.type == 0 ? C->verbFg : C->mileFg;
    paint(0, hdr.size(), typeFg, true, e.type >= 2 ? (e.type == 3 ? C->errBk : C->warnBk) : CLR_INVALID);
    paint(hdr.size() + 1, bodyStart, C->hdrFg, false);
    for (size_t i = bodyStart; i < bodyEnd; ++i) {                       // XML tags + quoted values, no cap
        if (text[i] == L'<' && i + 1 < bodyEnd && (iswalpha(text[i + 1]) || text[i + 1] == L'/' || text[i + 1] == L'?' || text[i + 1] == L'!')) {
            size_t j = i; while (j < bodyEnd && text[j] != L'>' && text[j] != L'\r') ++j;
            if (j < bodyEnd && text[j] == L'>') {
                paint(i, j + 1, C->xmlTag, false);
                for (size_t k = i; k < j; ++k) if (text[k] == L'"') {
                    size_t q = k + 1; while (q < j && text[q] != L'"') ++q;
                    paint(k, q + 1, C->xmlVal, false); k = q;
                }
                i = j;
            }
        }
    }
    if (e.milestone) paint(bodyStart, bodyEnd, C->mileFg, true);
    if (codesHdr != std::wstring::npos) {
        paint(codesHdr, codesHdr + wcslen(kCodesHeading), C->hdrFg, true);
        for (auto& r : codeRanges) paint(r.first, r.second, C->codeFg, true);
    }
    if (!D->filterLower.empty() && !D->filterNegate) {                   // search hits
        std::wstring lt = Lower(text);
        for (size_t p = 0; (p = lt.find(D->filterLower, p)) != std::wstring::npos; p += D->filterLower.size())
            paint(p, p + D->filterLower.size(), C->fg, true, C->findBk);
    }
    std::string rtf = BuildRtf(text, at, colors);
    SETTEXTEX st{ ST_DEFAULT, CP_ACP };
    SendMessageW(g_hDetail, EM_SETTEXTEX, (WPARAM)&st, (LPARAM)rtf.c_str());
    CHARRANGE cr{ 0, 0 }; SendMessageW(g_hDetail, EM_EXSETSEL, 0, (LPARAM)&cr);
}

// ------------------------------------------------------------------ list view
static void GetCellText(int row, int col, wchar_t* buf, int cch) {
    buf[0] = 0;
    if (row < 0 || row >= (int)D->view.size() || cch <= 1) return;
    const Entry& e = D->entries[D->view[row]];
    std::wstring s;
    switch (col) {
    case COL_LINE: s = std::to_wstring(e.line); break;
    case COL_TIME: s = FormatTime(DisplayTime(e)); break;
    case COL_DELTA: s = FormatDelta(D->delta[row]); break;
    case COL_TYPE: s = TypeName(e.type); break;
    case COL_COMP: s = e.comp; break;
    case COL_THREAD: if (e.hasThread) s = std::to_wstring(e.thread); break;
    case COL_SOURCE: s = e.source; break;
    case COL_FILE: s = LastPart(D->files[e.fileIdx].path); break;
    case COL_MSG: {
        int n = 0, max = std::min(cch - 1, 1500);
        bool sp = false;
        for (size_t i = 0; i < e.msg.size() && n < max; ++i) {
            wchar_t c = e.msg[i];
            if (c == L'\n' || c == L'\r' || c == L'\t' || c == L' ') { if (!sp && n > 0) { buf[n++] = L' '; } sp = true; }
            else { buf[n++] = c; sp = false; }
        }
        buf[n] = 0;
        return;
    }
    }
    wcsncpy_s(buf, cch, s.c_str(), _TRUNCATE);
}

static LRESULT OnCustomDraw(NMLVCUSTOMDRAW* cd) {
    switch (cd->nmcd.dwDrawStage) {
    case CDDS_PREPAINT: return CDRF_NOTIFYITEMDRAW;
    case CDDS_ITEMPREPAINT:
    case CDDS_ITEMPREPAINT | CDDS_SUBITEM: {
        int row = (int)cd->nmcd.dwItemSpec;
        if (row < 0 || row >= (int)D->view.size()) return CDRF_DODEFAULT;
        const Entry& e = D->entries[D->view[row]];
        bool sel = (ListView_GetItemState(g_hList, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
        cd->nmcd.uItemState &= ~(CDIS_SELECTED | CDIS_FOCUS);
        COLORREF bk = (row & 1) ? C->alt : C->bk, fg = C->fg;
        if (e.type == 3) { bk = C->errBk; fg = C->errFg; }
        else if (e.type == 2) { bk = C->warnBk; fg = C->warnFg; }
        else if (g_keywords && e.keyword) bk = C->kwBk;
        if (e.type == 0) fg = C->verbFg;
        if (e.milestone && e.type < 2) fg = C->mileFg;
        if (IsHighlighted(e)) bk = C->hiBk;
        int sub = (cd->nmcd.dwDrawStage & CDDS_SUBITEM) ? cd->iSubItem : -1;
        if (sub == COL_TYPE && e.type >= 2 && !sel) fg = e.type == 3 ? C->errFg : C->warnFg;
        if (sub == COL_DELTA && row < (int)D->delta.size() && D->delta[row] != NO_TIME && D->delta[row] >= 5000000LL && !sel) fg = C->gapFg;
        if (sel) { bk = C->selBk; fg = C->selFg; }
        cd->clrTextBk = bk; cd->clrText = fg;
        bool bold = e.milestone || (sub == COL_TYPE && e.type >= 2) ||
                    (sub == COL_DELTA && row < (int)D->delta.size() && D->delta[row] != NO_TIME && D->delta[row] >= 5000000LL);
        SelectObject(cd->nmcd.hdc, bold ? g_bold : g_font);
        if (sub < 0) return CDRF_NOTIFYSUBITEMDRAW | CDRF_NEWFONT;
        return CDRF_NEWFONT;
    }
    }
    return CDRF_DODEFAULT;
}

static void CopySelection(bool messageOnly) {
    std::wstring out;
    for (int r = ListView_GetNextItem(g_hList, -1, LVNI_SELECTED); r >= 0; r = ListView_GetNextItem(g_hList, r, LVNI_SELECTED)) {
        const Entry& e = D->entries[D->view[r]];
        if (messageOnly) { out += e.msg; }
        else {
            out += FormatTime(DisplayTime(e)) + L"\t" + TypeName(e.type) + L"\t" + e.comp + L"\t" +
                   (e.hasThread ? std::to_wstring(e.thread) : L"") + L"\t" + e.msg + (e.source.empty() ? L"" : L"\t[" + e.source + L"]");
        }
        out += L"\r\n";
    }
    // Clipboard text wants CR+LF everywhere: rebuild in one pass (every lone LF gets a CR)
    std::wstring crlf; crlf.reserve(out.size() + out.size() / 16);
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == L'\n' && (i == 0 || out[i - 1] != L'\r')) crlf += L'\r';
        crlf += out[i];
    }
    out.swap(crlf);
    if (!out.empty()) CopyText(out);
}

static void JumpProblem(bool forward, bool milestones = false) {
    if (D->view.empty()) return;
    int cur = ListView_GetNextItem(g_hList, -1, LVNI_FOCUSED);
    int n = (int)D->view.size();
    for (int k = 1; k <= n; ++k) {
        int r = forward ? (cur + k) % n : ((cur < 0 ? 0 : cur) - k + n * 2) % n;
        const Entry& e = D->entries[D->view[r]];
        if (milestones ? e.milestone : e.type >= 2) { SelectRow(r); return; }
    }
    MessageBeep(MB_ICONINFORMATION);
}

static void ClearFilters() {
    g_switching = true;                       // no delayed re-filter from the emptied filter box
    SetWindowTextW(g_hFilter, L"");
    g_switching = false;
    KillTimer(g_hMain, TMR_FILTER); g_filterPending = false;
    D->filterLower.clear(); D->filterNegate = false;
    D->level = 0; SendMessageW(g_hLevel, CB_SETCURSEL, 0, 0);
    D->compFilter.clear(); SendMessageW(g_hComp, CB_SETCURSEL, 0, 0);
    D->compExcluded.clear();
    D->threadFilterOn = false;
    RefilterAndShowDetail();
}

// ------------------------------------------------------------------ theme / layout
static void SetColours() {
    LogTheme c = g_set.dark ? DARK : LIGHT;
    c.bk = ::T().panel; c.fg = ::T().text; c.verbFg = c.hdrFg = ::T().muted;
    c.alt = g_set.dark ? RGB(45, 48, 54) : RGB(246, 248, 250);
    c.uiBk = ::T().bg; c.uiFg = ::T().text; c.ctlBk = ::T().panel; c.tabBk = ::T().button; c.tabSelBk = ::T().panel; c.border = ::T().line;
    g_colours = c;
}

static void Layout() {
    RECT rc; GetClientRect(g_hMain, &rc);
    int y = S(8), h = S(26), x = S(12);
    auto place = [&](HWND w, int width, int dy = 0) { MoveWindow(w, x, y + dy, S(width), dy ? S(18) : h, TRUE); x += S(width) + S(6); };
    auto combo = [&](HWND w, int width, int drop) { MoveWindow(w, x, y, S(width), S(drop), TRUE); x += S(width) + S(12); };
    for (HWND b : g_hMenuBtn) place(b, 60);
    x += S(8);
    place(g_hLbl1, 34, S(5));
    // The filter box gives way when the window is narrow.
    // If that isn't enough, the last two controls go at the end of the second row.
    const int tail = S(90 + 50 + 12), before = S(110 + 34 + 150 + 72 + 160 + 6 * 5 + 24 + 12);
    const bool narrow = (int)rc.right - x - before - tail < S(180);
    const int others = before + (narrow ? 0 : tail);
    const int fw = std::max(S(110), std::min(S(280), (int)rc.right - x - others));
    MoveWindow(g_hFilter, x, y, fw, h, TRUE); x += fw + S(8);
    place(g_hHilite, 110);
    place(g_hLbl2, 34, S(5));
    combo(g_hLevel, 150, 300);
    place(g_hLbl3, 72, S(5));
    combo(g_hComp, 160, 400);
    if (narrow) { y = S(42); x = (int)rc.right - S(12) - tail; }
    place(g_hClear, 90);
    place(g_hTailChk, 50);

    y = S(42); x = S(12);                             // second row: another PC's logs
    place(g_hLblRemote, 84, S(5));
    place(g_hRemote, 200);
    place(g_hRemoteTest, 80);
    place(g_hRemoteOpen, 80);
    MoveWindow(g_hRemoteResult, x + S(4), y + S(5), std::max((int)rc.right - x - S(12) - (narrow ? tail + S(8) : 0), S(50)), S(18), TRUE);

    int tabY = S(76), tabH = S(28);
    MoveWindow(g_hTab, 0, tabY, rc.right, tabH, TRUE);
    ShowWindow(g_hTab, g_docs.empty() ? SW_HIDE : SW_SHOW);
    g_topH = g_docs.empty() ? tabY : tabY + tabH; g_splitH = S(6);
    int avail = rc.bottom - g_topH;
    int dh = std::min(std::max(g_detailH, S(60)), std::max(avail - S(80), S(60)));
    int listH = std::max(avail - dh - g_splitH, 0);
    MoveWindow(g_hList, 0, g_topH, rc.right, listH, TRUE);
    MoveWindow(g_hDetail, 0, g_topH + listH + g_splitH, rc.right, dh, TRUE);
    InvalidateRect(g_hMain, nullptr, TRUE);
}

static RECT SplitterRect() {
    RECT r; GetWindowRect(g_hList, &r); MapWindowPoints(nullptr, g_hMain, (POINT*)&r, 2);
    RECT s{ 0, r.bottom, r.right, r.bottom + g_splitH }; return s;
}

static void BuildMenus() {
    HMENU f = g_menu[0] = CreatePopupMenu(), ed = g_menu[1] = CreatePopupMenu(), v = g_menu[2] = CreatePopupMenu();
    AppendMenuW(f, MF_STRING, IDM_OPEN, L"&Open (each log in its own tab)...\tCtrl+O");
    AppendMenuW(f, MF_STRING, IDM_OPENMERGED, L"Open &merged into one tab...\tCtrl+M");
    AppendMenuW(f, MF_STRING, IDM_ADD, L"&Add log to current tab...\tCtrl+Shift+O");
    AppendMenuW(f, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(f, MF_STRING, IDM_CLOSETAB, L"&Close tab\tCtrl+W");
    AppendMenuW(f, MF_STRING, IDM_CLOSEOTHERS, L"Close &other tabs");
    AppendMenuW(f, MF_STRING, IDM_CLOSEALL, L"Close all &tabs");
    AppendMenuW(f, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(f, MF_STRING, IDM_RELOAD, L"&Reload\tF5");
    AppendMenuW(ed, MF_STRING, IDM_COPY, L"&Copy rows\tCtrl+C");
    AppendMenuW(ed, MF_STRING, IDM_COPYMSG, L"Copy &message only\tCtrl+Shift+C");
    AppendMenuW(ed, MF_STRING, IDM_SELALL, L"Select &all\tCtrl+A");
    AppendMenuW(ed, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(ed, MF_STRING, IDM_FIND, L"&Filter / find...\tCtrl+F");
    AppendMenuW(ed, MF_STRING, IDM_NEXTERR, L"&Next warning/error\tF8");
    AppendMenuW(ed, MF_STRING, IDM_PREVERR, L"&Previous warning/error\tShift+F8");
    AppendMenuW(ed, MF_STRING, IDM_NEXTMILE, L"Next +++ &milestone\tF9");
    AppendMenuW(ed, MF_STRING, IDM_CLEARF, L"C&lear all filters\tCtrl+L");
    AppendMenuW(v, MF_STRING, IDM_NEXTTAB, L"Ne&xt tab\tCtrl+Tab");
    AppendMenuW(v, MF_STRING, IDM_PREVTAB, L"Pre&vious tab\tCtrl+Shift+Tab");
    AppendMenuW(v, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(v, MF_STRING, IDM_TAIL, L"&Tail (auto-refresh && follow)\tCtrl+T");
    AppendMenuW(v, MF_STRING, IDM_UTC, L"Show times in &UTC\tCtrl+U");
    AppendMenuW(v, MF_STRING, IDM_KEYWORDS, L"Tint &keyword rows (error/fail/HRESULT)");
    AppendMenuW(v, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(v, MF_STRING, IDM_KEYS, L"Ke&yboard && tips");
}
static void Tick(int id, bool on) { CheckMenuItem(g_menu[2], (UINT)id, on ? MF_CHECKED : MF_UNCHECKED); }

static HACCEL BuildAccel() {
    ACCEL a[] = {
        { FCONTROL | FVIRTKEY, 'O', IDM_OPEN }, { FCONTROL | FSHIFT | FVIRTKEY, 'O', IDM_ADD },
        { FVIRTKEY, VK_F5, IDM_RELOAD }, { FCONTROL | FVIRTKEY, 'C', IDM_COPY },
        { FCONTROL | FSHIFT | FVIRTKEY, 'C', IDM_COPYMSG }, { FCONTROL | FVIRTKEY, 'A', IDM_SELALL },
        { FCONTROL | FVIRTKEY, 'F', IDM_FIND }, { FVIRTKEY, VK_F8, IDM_NEXTERR }, { FSHIFT | FVIRTKEY, VK_F8, IDM_PREVERR },
        { FVIRTKEY, VK_F9, IDM_NEXTMILE }, { FCONTROL | FVIRTKEY, 'L', IDM_CLEARF }, { FCONTROL | FVIRTKEY, 'T', IDM_TAIL },
        { FCONTROL | FVIRTKEY, 'U', IDM_UTC },
        { FCONTROL | FVIRTKEY, 'M', IDM_OPENMERGED }, { FCONTROL | FVIRTKEY, 'W', IDM_CLOSETAB }, { FCONTROL | FVIRTKEY, VK_F4, IDM_CLOSETAB },
        { FCONTROL | FVIRTKEY, VK_TAB, IDM_NEXTTAB }, { FCONTROL | FSHIFT | FVIRTKEY, VK_TAB, IDM_PREVTAB },
        { FCONTROL | FVIRTKEY, VK_NEXT, IDM_NEXTTAB }, { FCONTROL | FVIRTKEY, VK_PRIOR, IDM_PREVTAB },
    };
    return CreateAcceleratorTableW(a, ARRAYSIZE(a));
}

static void SetTail(bool on) {
    g_tail = on;
    Tick(IDM_TAIL, on);
    SetChecked(g_hTailChk, on);
    if (on) { SetTimer(g_hMain, TMR_TAIL, 1000, nullptr); if (!D->view.empty()) SelectRow((int)D->view.size() - 1); }
    else KillTimer(g_hMain, TMR_TAIL);
    UpdateStatus();
}

// Active tab is refreshed live; background tabs get a dot on their tab and are read when shown.
static void TailTick() {
    const ULONGLONG now = GetTickCount64();
    for (Doc* d : g_docs)
        if (!d->loading && !d->stale && now >= d->nextTail) StartLoad(d, d == D ? LOAD_TAIL : LOAD_CHECK, true);
}

// Middle-click on a tab closes it.
static LRESULT CALLBACK TabSubclassProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, TabSubclassProc, id);
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {                       // the tab control has no dark theme: draw the tabs ourselves
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, g_bgBrush);
        HGDIOBJ oldFont = SelectObject(dc, g_font);
        SetBkMode(dc, TRANSPARENT);
        HBRUSH tabBr = CreateSolidBrush(C->tabBk), selBr = CreateSolidBrush(C->tabSelBk), border = CreateSolidBrush(C->border);
        int sel = TabCtrl_GetCurSel(h), n = TabCtrl_GetItemCount(h);
        for (int i = 0; i < n && i < (int)g_docs.size(); ++i) {
            RECT r; TabCtrl_GetItemRect(h, i, &r);
            if (i == sel) r.top -= 2;
            FillRect(dc, &r, i == sel ? selBr : tabBr);
            FrameRect(dc, &r, border);
            SetTextColor(dc, i == sel ? C->uiFg : ::T().muted);
            if (i == sel) Fill(dc, { r.left, r.top, r.right, r.top + S(2) }, ::T().accent), SetBkMode(dc, TRANSPARENT);
            std::wstring t = TabLabel(g_docs[i]);
            DrawTextW(dc, t.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        DeleteObject(tabBr); DeleteObject(selBr); DeleteObject(border);
        SelectObject(dc, oldFont);
        EndPaint(h, &ps);
        return 0;
    }
    if (msg == WM_MBUTTONUP) {
        TCHITTESTINFO ht{}; ht.pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int i = TabCtrl_HitTest(h, &ht);
        if (i >= 0) { CloseTab(i); Layout(); }
        return 0;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

static int g_menuTab = -1;   // tab the right-click menu was opened on

// ------------------------------------------------------------------ remote computer logs
// Another PC's client logs: test that the folder can be reached, then open logs from it. The test
// runs on a worker thread, because an unreachable PC can take 20 seconds or more to time out.
enum RemoteState { REMOTE_IDLE, REMOTE_TESTING, REMOTE_OK, REMOTE_FAILED };
static RemoteState g_remoteState = REMOTE_IDLE;
static LONG g_remoteRequest = 0;          // id of the latest test; results of older tests are ignored
static std::wstring g_remotePath;         // folder that passed the test
static const wchar_t kLogFolder[] = L"C:\\Windows\\CCM\\Logs";
static std::wstring g_folderThere = kLogFolder;    // Client doctor knows it when a client logs somewhere else
static bool g_openWhenTested = false;     // another page asked for these logs

struct RemoteResult { LONG id; bool ok; std::wstring path, message; };

static void TestRemote(RemoteResult& r, const std::wstring& pc, const std::wstring& folderThere) {
    Net n;
    n.pc = pc;
    r.path = FromHere(pc, folderThere);
    if (!IsThisPc(pc)) {
        CheckNetwork(n);
        if (!n.resolved) { r.message = L"\"" + pc + L"\" isn't in DNS. Check the spelling."; return; }
        if (!n.online) { r.message = L"The PC is offline: no reply to ping or on port 445."; return; }
        if (!n.port445) { r.message = L"The PC is online, but port 445 (file sharing) is closed."; return; }
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((r.path + L"\\*.log").c_str(), &fd);
    const DWORD e = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    if (!e) FindClose(h);
    switch (e) {
    case 0: r.ok = true; r.message = L"Connected"; break;
    case ERROR_FILE_NOT_FOUND: r.ok = true; r.message = L"Connected (no .log files yet)"; break;
    case ERROR_ACCESS_DENIED: r.message = L"Access denied: your account needs administrator rights on that PC."; return;
    case ERROR_BAD_NET_NAME: r.message = L"The admin share isn't available on that PC."; return;
    case ERROR_PATH_NOT_FOUND: r.message = folderThere + L" wasn't found: the MECM client may not be installed."; return;
    default: r.message = ErrorText((HRESULT)e); return;
    }
    const std::wstring real = IsThisPc(pc) || NoNameCheck(pc) ? std::wstring() : RealName(pc);
    if (!real.empty() && !SamePc(real, pc)) { r.ok = false; r.message = L"Wrong PC: " + n.ip + L" is really " + Upper(real) + L" (stale DNS)."; }
}

static void SetRemoteState(RemoteState st, const std::wstring& text) {
    g_remoteState = st;
    SetWindowTextW(g_hRemoteResult, text.c_str());
    Enable(g_hRemoteOpen, st == REMOTE_OK, g_hRemote);
    Enable(g_hRemoteTest, st != REMOTE_TESTING, g_hRemote);
    g_testing = st == REMOTE_TESTING;
    UpdateBusy();
    InvalidateRect(g_hRemoteResult, nullptr, TRUE);
}

static void StartRemoteTest() {
    const std::wstring pc = CleanPcName(WindowText(g_hRemote)), folder = g_folderThere;
    if (!ValidPcName(pc)) { SetRemoteState(REMOTE_FAILED, L"Enter a PC name or IP address."); return; }
    const LONG id = ++g_remoteRequest;
    SetRemoteState(REMOTE_TESTING, L"Testing " + pc + L"...");
    const HWND to = g_hMain;
    std::thread([=] {
        auto* r = new RemoteResult{ id, false, L"", L"" };
        TestRemote(*r, pc, folder);
        if (!PostMessageW(to, WM_APP_REMOTE_DONE, 0, (LPARAM)r)) delete r;   // window already closed
    }).detach();
}

static void OnRemoteTestDone(RemoteResult* raw) {
    std::unique_ptr<RemoteResult> r(raw);
    if (r->id != g_remoteRequest) return;                  // the name has changed since
    if (r->ok) g_remotePath = r->path;
    SetRemoteState(r->ok ? REMOTE_OK : REMOTE_FAILED, r->ok ? r->message + L":  " + r->path : r->message);
    const bool open = g_openWhenTested && r->ok && CurrentPage() == pgLogs;
    g_openWhenTested = false;
    const LONG id = r->id;
    if (open) WhenFree([id] { if (id == g_remoteRequest && CurrentPage() == pgLogs) DoOpenDialog(OPEN_NEW_TABS, g_remotePath.c_str()); });
}

// ------------------------------------------------------------------ settings
// Puts the current state of the page into the shared settings.
static void Remember() {
    g_set.logs.tail = g_tail; g_set.logs.utcTimes = g_utc; g_set.logs.tintKeywordRows = g_keywords;
    g_set.logs.remoteComputer = CleanPcName(WindowText(g_hRemote));
    g_set.logs.detailPaneHeight = MulDiv(g_detailH, 96, g_dpi);
    g_set.logs.columnWidths.clear();
    for (int c = 0; c < COL_FILE; ++c) g_set.logs.columnWidths.push_back(MulDiv(ListView_GetColumnWidth(g_hList, c), 96, g_dpi));
    int order[COL_COUNT];
    g_set.logs.columnOrder.clear();
    if (ListView_GetColumnOrderArray(g_hList, COL_COUNT, order)) g_set.logs.columnOrder.assign(order, order + COL_COUNT);
}
static void SavePage() { Remember(); SaveSettings(); }

// ------------------------------------------------------------------ window procedure
static const Column kCols[COL_COUNT] = { { L"Line", 55, true }, { L"Date / Time", 165, false }, { L"\x0394 prev", 72, true }, { L"Type", 64, false }, { L"Component", 110, false },
    { L"Thread", 58, true }, { L"Message", 760, false }, { L"Source", 230, false }, { L"Log file", 0, false } };

static void OnCreate(HWND hwnd) {
    g_hMain = hwnd;
    g_tail = g_set.logs.tail; g_utc = g_set.logs.utcTimes; g_keywords = g_set.logs.tintKeywordRows;
    g_detailH = g_set.logs.detailPaneHeight > 0 ? S(g_set.logs.detailPaneHeight) : S(230);
    SetColours();
    BuildMenus();
    static const wchar_t* const menus[3] = { L"File", L"Edit", L"View" };
    for (int i = 0; i < 3; ++i) g_hMenuBtn[i] = MakeButton(hwnd, menus[i], IDC_MENU_FILE + i, btMenu);
    auto label = [&](const wchar_t* text, int id) { HWND h = MakeControl(hwnd, L"STATIC", text, SS_ENDELLIPSIS | SS_NOPREFIX, id); SetWindowLongPtrW(h, GWL_STYLE, GetWindowLongPtrW(h, GWL_STYLE) & ~(LONG_PTR)WS_TABSTOP); return h; };
    g_hLbl1 = label(L"Filter", IDC_LBL1);
    g_hFilter = MakeControl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, IDC_FILTER);
    SendMessageW(g_hFilter, EM_SETCUEBANNER, TRUE, (LPARAM)L"text to find  (prefix ! to exclude)");
    g_hHilite = MakeButton(hwnd, L"Highlight only", IDC_HILITE, btCheck);
    g_hLbl2 = label(L"Level", IDC_LBL2);
    g_hLevel = MakeControl(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IDC_LEVEL);
    for (auto s : { L"All levels", L"Hide verbose", L"Warnings + errors", L"Errors only" }) SendMessageW(g_hLevel, CB_ADDSTRING, 0, (LPARAM)s);
    SendMessageW(g_hLevel, CB_SETCURSEL, 0, 0);
    g_hLbl3 = label(L"Component", IDC_LBL3);
    g_hComp = MakeControl(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IDC_COMP);
    g_hClear = MakeButton(hwnd, L"Clear filters", IDC_CLEAR);
    g_hTailChk = MakeButton(hwnd, L"Tail", IDC_TAILCHK, btCheck);
    g_hLblRemote = label(L"Logs on a PC", IDC_LBL_REMOTE);
    g_hRemote = MakeControl(hwnd, L"EDIT", g_set.logs.remoteComputer.c_str(), WS_BORDER | ES_AUTOHSCROLL, IDC_REMOTE);
    SendMessageW(g_hRemote, EM_SETCUEBANNER, TRUE, (LPARAM)L"PC name or IP address");
    SendMessageW(g_hRemote, EM_LIMITTEXT, 253, 0);
    g_hRemoteTest = MakeButton(hwnd, L"Connect", IDC_REMOTE_TEST);
    g_hRemoteOpen = MakeButton(hwnd, L"Open...", IDC_REMOTE_OPEN);
    EnableWindow(g_hRemoteOpen, FALSE);
    g_hRemoteResult = label(L"", IDC_REMOTE_RESULT);
    SetUpEdit(g_hFilter);
    SetUpEdit(g_hRemote, IDC_REMOTE_TEST);

    g_hList = MakeList(hwnd, L"Log", 0, IDC_LIST, kCols, COL_COUNT);
    ListView_SetExtendedListViewStyleEx(g_hList, LVS_EX_HEADERDRAGDROP, LVS_EX_HEADERDRAGDROP);
    const std::vector<int>& widths = g_set.logs.columnWidths;
    for (int c = 0; c < COL_FILE && c < (int)widths.size(); ++c) ListView_SetColumnWidth(g_hList, c, S(widths[c]));
    if ((int)g_set.logs.columnOrder.size() == COL_COUNT) {          // only a complete, valid permutation is used
        std::vector<int> chk(g_set.logs.columnOrder); std::sort(chk.begin(), chk.end());
        bool ok = true; for (int c = 0; c < COL_COUNT; ++c) if (chk[c] != c) ok = false;
        if (ok) ListView_SetColumnOrderArray(g_hList, COL_COUNT, g_set.logs.columnOrder.data());
    }

    LoadLibraryW(L"Msftedit.dll");
    g_hDetail = MakeControl(hwnd, MSFTEDIT_CLASS, L"", WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_NOHIDESEL, IDC_DETAIL);
    SendMessageW(g_hDetail, EM_SETTARGETDEVICE, 0, 0);

    g_hTab = MakeControl(hwnd, WC_TABCONTROLW, L"", TCS_TOOLTIPS | TCS_FOCUSNEVER | WS_CLIPSIBLINGS, IDC_TAB);
    SetWindowSubclass(g_hTab, TabSubclassProc, 1, 0);

    AcceptDrops(hwnd);
    Tick(IDM_UTC, g_utc);
    Tick(IDM_KEYWORDS, g_keywords);
    g_page[pgLogs].lastFocus = g_hList;
    SetTail(g_tail);
    ShowDetail(-1);
    UpdateStatus();
}

// The theme or the display scaling changed.
static void Look(int oldDpi) {
    SetColours();
    g_detailH = MulDiv(g_detailH, g_dpi, oldDpi);
    ScaleColumns(g_hList, oldDpi);
    ThemeList(g_hList);
    ListView_SetTextBkColor(g_hList, C->bk);
    ThemeScroll(g_hDetail);
    SendMessageW(g_hDetail, WM_SETFONT, (WPARAM)g_mono, TRUE);
    SendMessageW(g_hDetail, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(6), S(6)));
    for (HWND h : { g_hFilter, g_hLevel, g_hComp, g_hRemote }) SetWindowTheme(h, g_set.dark ? L"DarkMode_CFD" : nullptr, nullptr);
    if (HWND tt = TabCtrl_GetToolTips(g_hTab)) SendMessageW(tt, TTM_SETMAXTIPWIDTH, 0, S(700));
    ShowDetail(D->shownEntry);
}
static void SettingsChanged() {
    if (g_tail != g_set.logs.tail) SetTail(g_set.logs.tail);
    g_utc = g_set.logs.utcTimes; g_keywords = g_set.logs.tintKeywordRows;
    Tick(IDM_UTC, g_utc); Tick(IDM_KEYWORDS, g_keywords);
    InvalidateRect(g_hList, nullptr, FALSE);
    UpdateStatus();
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: OnCreate(hwnd); return 0;
    case WM_SIZE:
        if (g_hList) {
            // Window state as it was BEFORE this resize (UpdateFollowing ignores the minimized state and a
            // zero-height list, so minimizing never switches following off).
            if (wp != SIZE_MINIMIZED) UpdateFollowing();
            Layout();
            if (wp != SIZE_MINIMIZED && g_tail && D->following && !D->view.empty())
                ListView_EnsureVisible(g_hList, (int)D->view.size() - 1, FALSE);
        }
        return 0;
    case WM_SETCURSOR: {
        POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
        RECT s = SplitterRect();
        if ((HWND)wp == hwnd && PtInRect(&s, pt)) { SetCursor(LoadCursor(nullptr, IDC_SIZENS)); return TRUE; }
        break;
    }
    case WM_LBUTTONDOWN: {
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; RECT s = SplitterRect();
        if (PtInRect(&s, pt)) { g_dragging = true; SetCapture(hwnd); }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_dragging) {
            RECT rc; GetClientRect(hwnd, &rc);
            int bottom = rc.bottom;
            int maxH = std::max(S(60), bottom - g_topH - g_splitH - S(80));   // leave room for the list
            g_detailH = std::min(maxH, std::max(S(60), bottom - GET_Y_LPARAM(lp) - g_splitH / 2));
            Layout();
        }
        return 0;
    case WM_LBUTTONUP: if (g_dragging) { g_dragging = false; ReleaseCapture(); } return 0;
    case WM_DROPFILES: {
        HDROP hd = (HDROP)wp; UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::wstring> paths;
        for (UINT i = 0; i < n; ++i) {
            UINT len = DragQueryFileW(hd, i, nullptr, 0);
            std::vector<wchar_t> p((size_t)len + 1);
            DragQueryFileW(hd, i, p.data(), len + 1);
            paths.push_back(p.data());
        }
        DragFinish(hd);
        // plain drop = one tab per log, Shift = add to current tab, Ctrl = merge into one new tab
        OpenMode mode = (GetKeyState(VK_SHIFT) & 0x8000) ? OPEN_ADD_TO_CURRENT
                      : (GetKeyState(VK_CONTROL) & 0x8000) ? OPEN_MERGED_TAB : OPEN_NEW_TABS;
        OpenFiles(paths, mode);
        return 0;
    }
    case WM_TIMER:
        if (wp == TMR_FILTER) ApplyFilterText();
        else if (wp == TMR_TAIL) TailTick();
        else if (wp == TMR_WAIT) RunWaiting();
        else if (wp == TMR_DETAIL) { KillTimer(hwnd, TMR_DETAIL); if (g_pendingDetail < (int)D->entries.size()) ShowDetail(g_pendingDetail); }
        return 0;
    case WM_NOTIFY: {
        auto nh = (NMHDR*)lp;
        if (g_hTab && nh->hwndFrom == TabCtrl_GetToolTips(g_hTab) && nh->code == TTN_GETDISPINFOW) {
            static std::wstring tip;
            auto di = (NMTTDISPINFOW*)lp; int i = (int)nh->idFrom; tip.clear();
            if (i >= 0 && i < (int)g_docs.size()) {
                for (auto& f : g_docs[i]->files) { if (!tip.empty()) tip += L"\r\n"; tip += f.path; }
                if (g_docs[i]->updated) tip += L"\r\n(new lines since you last looked)";
            }
            di->lpszText = (LPWSTR)tip.c_str();
            return 0;
        }
        if (nh->hwndFrom == g_hTab) {
            if (nh->code == TCN_SELCHANGE) { SwitchToTab(TabCtrl_GetCurSel(g_hTab)); SetFocus(g_hList); return 0; }
            if (nh->code == NM_RCLICK) {
                TCHITTESTINFO ht{}; GetCursorPos(&ht.pt); POINT scr = ht.pt; ScreenToClient(g_hTab, &ht.pt);
                g_menuTab = TabCtrl_HitTest(g_hTab, &ht);
                if (g_menuTab < 0) return 0;
                HMENU pm = CreatePopupMenu();
                AppendMenuW(pm, MF_STRING, IDM_RELOADTAB, L"Reload");
                AppendMenuW(pm, MF_STRING, IDM_COPYPATH, L"Copy full path");
                AppendMenuW(pm, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(pm, MF_STRING, IDM_CLOSETAB, L"Close\tCtrl+W / middle-click");
                AppendMenuW(pm, MF_STRING | (g_docs.size() > 1 ? 0 : MF_GRAYED), IDM_CLOSEOTHERS, L"Close other tabs");
                AppendMenuW(pm, MF_STRING, IDM_CLOSEALL, L"Close all tabs");
                int cmd = TrackPopupMenu(pm, TPM_RIGHTBUTTON | TPM_RETURNCMD, scr.x, scr.y, 0, hwnd, nullptr);
                DestroyMenu(pm);
                int t = g_menuTab; g_menuTab = -1;
                if (cmd == IDM_CLOSETAB) { CloseTab(t); }
                else if (cmd == IDM_CLOSEOTHERS) { CloseOtherTabs(t); }
                else if (cmd == IDM_CLOSEALL) { CloseOtherTabs(-1); }
                else if (cmd == IDM_RELOADTAB) { SwitchToTab(t); StartLoad(D, LOAD_FULL, true); }
                else if (cmd == IDM_COPYPATH && t < (int)g_docs.size()) {
                    std::wstring all; for (auto& f : g_docs[t]->files) all += f.path + L"\r\n";
                    if (!all.empty()) CopyText(all);
                }
                return TRUE;
            }
        }
        if (nh->idFrom == IDC_LIST) {
            switch (nh->code) {
            case LVN_GETDISPINFOW: {
                auto di = (NMLVDISPINFOW*)lp;
                if (di->item.mask & LVIF_TEXT) GetCellText(di->item.iItem, di->item.iSubItem, di->item.pszText, di->item.cchTextMax);
                return 0;
            }
            case NM_CUSTOMDRAW: return OnCustomDraw((NMLVCUSTOMDRAW*)lp);
            case LVN_ITEMCHANGED: {
                auto lv = (NMLISTVIEW*)lp;
                // Debounced: holding an arrow key moves the selection many times a second; the detail pane
                // is drawn once the selection settles (30 ms), not for every row passed over.
                if (!g_suppressDetail && (lv->uChanged & LVIF_STATE) && (lv->uNewState & LVIS_FOCUSED) && lv->iItem >= 0 && lv->iItem < (int)D->view.size()) {
                    g_pendingDetail = D->view[lv->iItem];
                    SetTimer(hwnd, TMR_DETAIL, 30, nullptr);
                }
                return 0;
            }
            case LVN_COLUMNCLICK: {
                int col = ((NMLISTVIEW*)lp)->iSubItem;
                if (col == COL_LINE && D->sortCol == COL_LINE && !D->sortAsc) { D->sortCol = -1; D->sortAsc = true; }
                else if (D->sortCol == col) D->sortAsc = !D->sortAsc;
                else { D->sortCol = col; D->sortAsc = (col != COL_DELTA); }   // gaps: biggest first
                ApplyFilter();
                return 0;
            }
            case LVN_ODFINDITEMW: return -1;
            case NM_CLICK: case NM_DBLCLK: D->selectAll = false; return 0;          // a click replaces Ctrl+A
            case LVN_KEYDOWN: {
                WORD vk = ((NMLVKEYDOWN*)lp)->wVKey;
                if (vk != VK_CONTROL && vk != VK_SHIFT && vk != VK_MENU) D->selectAll = false;
                return 0;
            }
            case NM_RCLICK: {
                int row = ListView_GetNextItem(g_hList, -1, LVNI_FOCUSED);
                HMENU pm = CreatePopupMenu();
                AppendMenuW(pm, MF_STRING, IDM_COPY, L"Copy rows\tCtrl+C");
                AppendMenuW(pm, MF_STRING, IDM_COPYMSG, L"Copy message only\tCtrl+Shift+C");
                if (row >= 0 && row < (int)D->view.size()) {
                    const Entry& e = D->entries[D->view[row]];
                    AppendMenuW(pm, MF_SEPARATOR, 0, nullptr);
                    if (e.hasThread) AppendMenuW(pm, MF_STRING, IDM_FILT_THREAD, Fmt(L"Show only thread %lu", e.thread).c_str());
                    if (!e.comp.empty()) {
                        AppendMenuW(pm, MF_STRING, IDM_FILT_COMP, (L"Show only component \"" + e.comp + L"\"").c_str());
                        AppendMenuW(pm, MF_STRING, IDM_EXCL_COMP, (L"Hide component \"" + e.comp + L"\"").c_str());
                    }
                }
                AppendMenuW(pm, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(pm, MF_STRING, IDM_CLEARF, L"Clear all filters\tCtrl+L");
                POINT pt; GetCursorPos(&pt);
                TrackPopupMenu(pm, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
                DestroyMenu(pm);
                return 0;
            }
            }
        }
        break;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        HWND focus = GetFocus();
        bool editFocus = focus == g_hFilter || focus == g_hDetail || focus == g_hRemote;
        switch (id) {
        case IDC_FILTER: if (code == EN_CHANGE && !g_switching) { g_filterPending = true; SetTimer(hwnd, TMR_FILTER, 250, nullptr); } return 0;
        case IDC_HILITE: D->hiliteMode = !D->hiliteMode; SetChecked(g_hHilite, D->hiliteMode); ApplyFilter(); return 0;
        case IDC_MENU_FILE: case IDC_MENU_EDIT: case IDC_MENU_VIEW: {
            RECT r; GetWindowRect(g_hMenuBtn[id - IDC_MENU_FILE], &r);
            TrackPopupMenu(g_menu[id - IDC_MENU_FILE], 0, r.left, r.bottom, 0, hwnd, nullptr);
            return 0;
        }
        case IDC_LEVEL: if (code == CBN_SELCHANGE) { D->level = (int)SendMessageW(g_hLevel, CB_GETCURSEL, 0, 0); ApplyFilter(); } return 0;
        case IDC_COMP:
            if (code == CBN_SELCHANGE) {
                int i = (int)SendMessageW(g_hComp, CB_GETCURSEL, 0, 0);
                D->compFilter.clear();
                if (i > 0) {
                    int len = (int)SendMessageW(g_hComp, CB_GETLBTEXTLEN, i, 0);
                    std::vector<wchar_t> b((size_t)std::max(len, 0) + 1);
                    SendMessageW(g_hComp, CB_GETLBTEXT, i, (LPARAM)b.data());
                    D->compFilter = b.data();
                }
                ApplyFilter();
            }
            return 0;
        case IDC_CLEAR: case IDM_CLEARF: ClearFilters(); return 0;
        case IDC_REMOTE:
            if (code == EN_CHANGE && g_remoteState != REMOTE_IDLE) {   // a new name must be tested again
                ++g_remoteRequest;                                     // any test still running is now out of date
                g_openWhenTested = false;
                g_folderThere = kLogFolder;
                SetRemoteState(REMOTE_IDLE, L"");
            }
            return 0;
        case IDC_REMOTE_TEST: if (g_remoteState != REMOTE_TESTING) StartRemoteTest(); return 0;
        case IDC_REMOTE_OPEN:
            if (g_remoteState == REMOTE_OK) DoOpenDialog(OPEN_NEW_TABS, g_remotePath.c_str());
            return 0;
        case IDC_TAILCHK: SetTail(!g_tail); SavePage(); return 0;
        case IDM_OPEN: DoOpenDialog(OPEN_NEW_TABS); return 0;
        case IDM_OPENMERGED: DoOpenDialog(OPEN_MERGED_TAB); return 0;
        case IDM_ADD: DoOpenDialog(OPEN_ADD_TO_CURRENT); return 0;
        case IDM_CLOSETAB: CloseTab(DocIndex(D)); return 0;
        case IDM_CLOSEOTHERS: CloseOtherTabs(DocIndex(D)); return 0;
        case IDM_CLOSEALL: CloseOtherTabs(-1); return 0;
        case IDM_NEXTTAB: case IDM_PREVTAB:
            if (g_docs.size() > 1) {
                int n = (int)g_docs.size(), i = DocIndex(D);
                SwitchToTab(id == IDM_NEXTTAB ? (i + 1) % n : (i - 1 + n) % n);
            }
            return 0;
        case IDM_RELOAD: if (!D->files.empty()) StartLoad(D, LOAD_FULL, true); return 0;
        case IDM_COPY: if (editFocus) SendMessageW(focus, WM_COPY, 0, 0); else CopySelection(false); return 0;
        case IDM_COPYMSG: CopySelection(true); return 0;
        case IDM_SELALL:
            if (editFocus) SendMessageW(focus, EM_SETSEL, 0, -1);
            else { ListView_SetItemState(g_hList, -1, LVIS_SELECTED, LVIS_SELECTED); D->selectAll = !D->view.empty(); }
            return 0;
        case IDM_FIND: SetFocus(g_hFilter); SendMessageW(g_hFilter, EM_SETSEL, 0, -1); return 0;
        case IDM_NEXTERR: JumpProblem(true); return 0;
        case IDM_PREVERR: JumpProblem(false); return 0;
        case IDM_NEXTMILE: JumpProblem(true, true); return 0;
        case IDM_TAIL: SetTail(!g_tail); SavePage(); return 0;
        case IDM_UTC:
            g_utc = !g_utc; Tick(IDM_UTC, g_utc);
            InvalidateRect(g_hList, nullptr, FALSE); ShowDetail(D->shownEntry); UpdateStatus(); SavePage(); return 0;
        case IDM_KEYWORDS:
            g_keywords = !g_keywords; Tick(IDM_KEYWORDS, g_keywords);
            InvalidateRect(g_hList, nullptr, FALSE); SavePage(); return 0;
        case IDM_FILT_THREAD: case IDM_FILT_COMP: case IDM_EXCL_COMP: {
            int row = ListView_GetNextItem(g_hList, -1, LVNI_FOCUSED);
            if (row < 0 || row >= (int)D->view.size()) return 0;
            const Entry& e = D->entries[D->view[row]];
            if (id == IDM_FILT_THREAD) { D->threadFilterOn = true; D->threadFilter = e.thread; }
            else if (id == IDM_EXCL_COMP) { D->compExcluded.insert(Lower(e.comp)); }
            else {
                D->compFilter = e.comp;
                int i = (int)SendMessageW(g_hComp, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)e.comp.c_str());
                SendMessageW(g_hComp, CB_SETCURSEL, i < 0 ? 0 : i, 0);
            }
            ApplyFilter();
            return 0;
        }
        case IDM_KEYS:
            MessageBoxW(g_main,
                L"Ctrl+O\tOpen - every selected log gets its own tab\n"
                L"Ctrl+M\tOpen several logs merged into ONE tab (one timeline)\n"
                L"Ctrl+Shift+O\tAdd log(s) to the current tab\n"
                L"Drag && drop\tOne tab per log; Ctrl = merged tab; Shift = add to current\n"
                L"Ctrl+Tab / Ctrl+Shift+Tab\tNext / previous tab (also Ctrl+PgDn / PgUp)\n"
                L"Ctrl+W\tClose tab (or middle-click it; right-click for more)\n"
                L"Each tab keeps its own filters, sort order and position.\n"
                L"With Tail on, a background tab whose log grows shows a dot.\n"
                L"F5\tReload        Ctrl+T  Tail (follow)\n"
                L"Ctrl+F\tFilter box  (prefix ! to exclude matching rows)\n"
                L"F8 / Shift+F8\tNext / previous warning or error\n"
                L"F9\tNext \"+++\" milestone (enforcement start/finish)\n"
                L"Ctrl+L\tClear all filters\n"
                L"Ctrl+C\tCopy rows (tab-separated)   Ctrl+Shift+C  message only\n"
                L"Ctrl+U\tToggle UTC / log-local time\n"
                L"\n"
                L"Click a column header to sort; click Line twice to return to file order.\n"
                L"Right-click a row to filter to its thread or component.\n"
                L"\x0394 prev = time since the previous visible line (in time order); gaps of 5 s or more are flagged.\n"
                L"Click the \x0394 prev header to list the longest gaps (stalls) first.\n"
                L"The detail pane explains any 0x.../HRESULT/exit codes found in the selected line.",
                L"Logs - keyboard & tips", MB_ICONINFORMATION);
            return 0;
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC:
        if ((HWND)lp != g_hRemoteResult) break;            // connection result: green / red / normal
        SetTextColor((HDC)wp, g_remoteState == REMOTE_OK ? ::T().good : g_remoteState == REMOTE_FAILED ? ::T().bad : ::T().text);
        SetBkColor((HDC)wp, ::T().bg);
        return (LRESULT)g_bgBrush;
    case WM_APP_CHECKED: OnChecked((Opening*)lp); return 0;
    case WM_APP_LOADED: OnLoaded((Load*)lp); return 0;
    case WM_APP_REMOTE_DONE: OnRemoteTestDone((RemoteResult*)lp); return 0;
    }
    LRESULT r = 0;
    return PageMessage(pgLogs, hwnd, msg, wp, lp, r) ? r : DefWindowProcW(hwnd, msg, wp, lp);
}

static HACCEL g_hAccel;
static HWND Create(HWND parent) { g_hAccel = BuildAccel(); return MakePageWindow(parent, L"PCToolkitLogs", WndProc); }
static bool Key(MSG& m) { return TranslateAcceleratorW(g_hMain, g_hAccel, &m) != 0; }
}

const Page kLogs = { L"Logs", IDI_LOGS, Create, Look, SettingsChanged, Key, nullptr, nullptr, Remember, nullptr, nullptr, wstring(), false };

void LogsOpen(const vector<wstring>& files) {
    ShowPage(pgLogs);
    OpenFiles(files, OPEN_NEW_TABS);
}
void LogsOpenPc(const wstring& pc, const wstring& folderThere) {
    ShowPage(pgLogs);
    SetWindowTextW(g_hRemote, pc.c_str());
    g_folderThere = folderThere;            // after the name, because typing a name resets it
    g_openWhenTested = true;
    ++g_remoteRequest;
    StartRemoteTest();
}
