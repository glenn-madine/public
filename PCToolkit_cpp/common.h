// common.h - Everything the pages of PC Toolkit share. Each thing here exists once.
//
//   Text, files, JSON      Settings            WMI and remote registry
//   PC names               Network check       MECM client basics
//   Theme and drawing      The main window's side of a page
#pragma once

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

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <uxtheme.h>
#include <ole2.h>
#include <oleauto.h>
#include <wbemidl.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cwctype>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "resource.h"
#include "version.h"

using std::wstring;
using std::vector;
typedef unsigned long long U64;

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------

wstring Lower(wstring s);
wstring Upper(wstring s);
wstring Trim(const wstring& s);
std::string ToUtf8(const wstring& s);
wstring FromUtf8(const std::string& s);
wstring LogText(const std::string& s);              // UTF-8, or ANSI if it isn't valid UTF-8
bool EndsWith(const wstring& s, const wchar_t* lowerCaseEnd);
wstring PsQuote(const wstring& s);                  // as one PowerShell text

wstring TimeText(const SYSTEMTIME& t);              // 2026-12-31 15:55
wstring FileTimeText(U64 fileTime);                 // the same, from a UTC FILETIME
wstring CountText(size_t n, const wchar_t* one);    // "1 file", "2 files"
wstring DurationText(U64 sec);
wstring GbText(U64 bytes);

enum Units { U_AUTO, U_KB, U_MB, U_GB };
extern const wchar_t* const kUnitNames[4];
wstring FormatCount(U64 v);                         // with the user's own separators
wstring FormatDecimal(double v);
wstring FormatSize(U64 bytes, int units = U_AUTO);

wstring ErrorText(HRESULT hr);                      // also takes a Win32 error code
wstring LastError();

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

wstring Long(const wstring& p);                     // lifts the 260-character limit
wstring LastPart(const wstring& p);
DWORD Attributes(const wstring& p);
bool Exists(const wstring& p);
bool OnNetwork(const wstring& p);                   // asking about it could take long, so not from the window's own thread
bool FileExists(const wstring& p);                  // a file, not a folder
FILETIME FileTimeOf(const wstring& p);
// Reads up to 'most' bytes from 'from' of a file that may still be in use. Returns 0 or a Win32 error.
DWORD ReadRange(const wstring& path, U64 from, size_t most, std::string& out, BY_HANDLE_FILE_INFORMATION* info = nullptr);
// Reads the last 'most' bytes, but nothing before 'from'.
DWORD ReadTail(const wstring& path, size_t most, std::string& out, long long* size = nullptr, long long from = -1);
bool ReadText(const wstring& path, wstring& out);   // UTF-8, UTF-16 or ANSI
bool WriteText(const wstring& path, const wstring& text, DWORD how, bool bom = false);     // CREATE_ALWAYS, or OPEN_ALWAYS to append
bool WriteAll(HANDLE h, const std::string& s);
class Sha256 {
public:
    Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    ~Sha256();
    void Add(const void* p, size_t n);
    wstring Done();                                 // blank if hashing failed, which never matches anything
private:
    void* h_ = nullptr;
    bool ok_ = false;
};
wstring ShortId();

// ---------------------------------------------------------------------------
// PC names
// ---------------------------------------------------------------------------

bool ValidPcName(const wstring& s);
vector<wstring> ParsePcNames(const wstring& text, vector<wstring>* rejected = nullptr);
wstring CleanPcName(const wstring& typed);          // "\\pc01\ " -> "PC01"
bool IsIpAddress(const wstring& s);
bool NoNameCheck(const wstring& s);                 // the name can't be compared with what the PC calls itself
wstring ShortName(const wstring& s);
bool SamePc(const wstring& a, const wstring& b);
bool IsThisPc(const wstring& pc);
wstring FromHere(const wstring& pc, const wstring& path);      // C:\Windows on the PC -> \\PC\C$\Windows
wstring RealName(const wstring& pc);                // what the PC calls itself, through port 445. Blank if it can't be asked

// ---------------------------------------------------------------------------
// Settings: %USERPROFILE%\PCToolkit\PCToolkit.json
// ---------------------------------------------------------------------------

static const int kNoPlace = -1000000;               // no position saved yet: let Windows choose
struct Settings {
    bool dark = true;
    int left = kNoPlace, top = kNoPlace, width = 1400, height = 860;    // the size is in 96-DPI units
    bool maximized = false;
    int page = 0;
    wstring remoteControlViewer;                    // blank = find CmRcViewer.exe automatically
    wstring psexecPath;                             // blank = look next to this program and on the PATH
    struct {
        bool watchOffline = false;
        int watchMinutes = 5, minFreeGB = 20, maxUptimeDays = 30, parallelChecks = 16;
    } ready;
    struct {
        bool verify = true, unzip = true, deleteZip = false;
        wstring destFolder = L"C:\\TEMP";           // on each PC
        int parallelPCs = 3;
        int filesAtOnce = 8;                        // per PC
        int limitMBps = 0;                          // for everything together, 0 = no limit
        int keepFreeGB = 5;
        int recentCount = 15;                       // sources to remember, 0 = none
        wstring recentSources;                      // newest first, with | between them
    } stage;
    struct {
        int minFreeGB = 5, logDays = 3;
        wstring reinstallCommand;                   // blank = the reinstall fix is off. {SITE} becomes the PC's site code
    } doctor;
    struct {
        bool tail = true, utcTimes = false, tintKeywordRows = true;
        wstring remoteComputer;
        int detailPaneHeight = 0;                   // 0 = default. These sizes are in 96-DPI units
        vector<int> columnWidths, columnOrder;
    } logs;
    struct {
        int units = U_AUTO;
        bool showFilesRow = true;
        wstring lastPath = L"C:\\";
        int recentCount = 15;                       // folders to remember, 0 = none
        wstring recentFolders;                      // newest first, with | between them
    } folders;
    struct {
        int sortBy = 0;                             // 0 = Description, 1 = Location
        bool sortDown = false;
    } media;
    struct {
        bool fullPath = false;                      // show commands with the full path of the package
        wstring lastFolder;
    } inspect;
};
extern Settings g_set;
extern bool g_setMerged;                            // saving took over changes made in the file, and the pages don't know yet
extern bool g_setBroken;                            // the file has a mistake: leave it alone

bool ParseFlatJson(const wstring& s, std::map<wstring, wstring>& out);
wstring JsonEscape(const wstring& s);
wstring DataFolder();                               // settings, Staged.log and History.log
wstring SettingsFile();
wstring OldFolder(const wchar_t* tool);             // where one of the separate programs kept its files
bool SaveSettings();                                // does nothing while the file has a mistake
bool ReplaceSettings();                             // saves even then, and keeps a copy of the old file
struct SettingRef { void* p; int lo, hi; };
SettingRef FindSetting(Settings& s, const wchar_t* key);       // by its key in the file
bool LoadSettings();                                // true if this was the first run and older settings were brought over
bool SettingsEdited();
void ReloadSettings();                              // keeps the window's place and page
bool GoodDestFolder(const wstring& p, bool setting = true);

// ---------------------------------------------------------------------------
// COM and WMI
// ---------------------------------------------------------------------------

template <class I> class Com {
public:
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { Reset(); }
    void Reset() { if (p_) { p_->Release(); p_ = nullptr; } }
    I** Put() { Reset(); return &p_; }
    I* operator->() const { return p_; }
    I* Get() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
private:
    I* p_ = nullptr;
};
class Bstr {
public:
    Bstr() : b_(nullptr) {}
    explicit Bstr(const wstring& s) : b_(SysAllocString(s.c_str())) {}
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    ~Bstr() { SysFreeString(b_); }
    operator BSTR() const { return b_; }
    BSTR* Put() { SysFreeString(b_); b_ = nullptr; return &b_; }
    wstring Text() const { return b_ ? wstring(b_, SysStringLen(b_)) : wstring(); }
private:
    BSTR b_;
};
class Variant {
public:
    Variant() { VariantInit(&v); }
    Variant(const Variant&) = delete;
    Variant& operator=(const Variant&) = delete;
    ~Variant() { VariantClear(&v); }
    wstring Text() const;
    VARIANT v;
};

typedef vector<wstring> WmiRow;
class Wmi {
public:
    HRESULT Connect(const wstring& pc, const wchar_t* ns);
    HRESULT Query(const wchar_t* wql, const vector<const wchar_t*>& props, vector<WmiRow>& rows);
    // Calls a WMI method. 'fill' sets the inputs; 'out' receives the results.
    HRESULT Call(const wchar_t* cls, const wstring& path, const wchar_t* method, const std::function<void(IWbemClassObject*)>& fill, Com<IWbemClassObject>& out);
private:
    Com<IWbemServices> svc_;
    std::map<wstring, Com<IWbemClassObject>> defs_;
};
wstring PropText(IWbemClassObject* o, const wchar_t* name);
void PutText(IWbemClassObject* in, const wchar_t* name, const wstring& value);
long long WmiSeconds(const wstring& s);             // WMI times look like 20261226201500.500000-300
long long NowSeconds();                             // the same scale, for this PC
// Starts a command on the PC. Returns false and says why if it didn't start.
bool StartOnPc(Wmi& w, const wstring& command, wstring& pid, wstring& problem);
wstring TempFileOnPc();                             // a new name in the PC's C:\Windows\Temp

// Registry on another PC, through WMI or through the Remote Registry service.
// Every call returns a Win32 code: 0 = read, 2 = not there, kLost = the call never got through,
// anything else = couldn't tell.
enum Hive : DWORD { hMachine = 0x80000002u, hUsers = 0x80000003u };
static const DWORD kLost = 0xFFFFFFFFu;
class RegSource {
public:
    virtual ~RegSource() = default;
    virtual DWORD Keys(Hive h, const wstring& path, vector<wstring>& out) = 0;
    virtual DWORD Text(Hive h, const wstring& path, const wchar_t* value, wstring& out) = 0;
    virtual DWORD Number(Hive h, const wstring& path, const wchar_t* value, DWORD& out) = 0;
    virtual DWORD MultiCount(Hive h, const wstring& path, const wchar_t* value, size_t& count) = 0;
};
class WmiReg : public RegSource {
public:
    explicit WmiReg(Wmi& w) : w_(w) {}
    DWORD Keys(Hive h, const wstring& path, vector<wstring>& out) override;
    DWORD Text(Hive h, const wstring& path, const wchar_t* value, wstring& out) override;
    DWORD Number(Hive h, const wstring& path, const wchar_t* value, DWORD& out) override;
    DWORD MultiCount(Hive h, const wstring& path, const wchar_t* value, size_t& count) override;
private:
    DWORD Run(const wchar_t* method, Hive h, const wstring& path, const wchar_t* value, Com<IWbemClassObject>& out);
    static size_t Strings(Com<IWbemClassObject>& r, const wchar_t* prop, vector<wstring>* out);
    Wmi& w_;
};
class RemoteReg : public RegSource {
public:
    ~RemoteReg() override;
    DWORD Connect(const wstring& pc);
    DWORD Keys(Hive h, const wstring& path, vector<wstring>& out) override;
    DWORD Text(Hive h, const wstring& path, const wchar_t* value, wstring& out) override;
    DWORD Number(Hive h, const wstring& path, const wchar_t* value, DWORD& out) override;
    DWORD MultiCount(Hive h, const wstring& path, const wchar_t* value, size_t& count) override;
private:
    DWORD Open(Hive h, const wstring& path, HKEY& k);
    DWORD Raw(Hive h, const wstring& path, const wchar_t* value, DWORD& type, vector<wchar_t>& b);
    HKEY root_[2] = { nullptr, nullptr };
};
bool ConnectionLost(DWORD e);                       // the connection failed, as opposed to one key being unreadable
bool Missing(DWORD e);

// ---------------------------------------------------------------------------
// Looking at a PC (all read-only)
// ---------------------------------------------------------------------------

struct Net {                                        // what CheckNetwork fills in
    wstring pc;                                     // as asked for
    bool resolved = false;
    wstring dnsError;
    vector<wstring> ips;
    wstring ip;                                     // the address that answered
    wstring reverseName;
    int pingMs = -1;
    bool port135 = false, port445 = false, online = false;
};
void CheckNetwork(Net& f);

enum class Tri { Unknown, No, Yes, Maybe };
enum class Svc { Unknown, Missing, Stopped, Running };
struct Service { Svc state = Svc::Unknown; bool disabled = false; };
SC_HANDLE OpenServices(const wstring& pc);
Service ReadService(SC_HANDLE scm, const wchar_t* name);

wstring FileVersion(const wstring& path, DWORD* build = nullptr);
wstring ReadWindows(RegSource& reg);                // "11 Enterprise 24H2 (26100.1742)"
void ReadClient(RegSource& reg, wstring& version, wstring& site);      // the MECM client
Tri PendingRestart(RegSource& reg, wstring& why);

// ---------------------------------------------------------------------------
// Theme and drawing
// ---------------------------------------------------------------------------

struct Theme { COLORREF bg, panel, text, muted, accent, onAccent, line, button, selected, good, warn, bad; };
const Theme& T();
enum class Tone { Plain, Good, Warn, Bad, Muted };
COLORREF ToneColor(Tone t);

extern HINSTANCE g_inst;
extern HWND g_main;
extern int g_dpi;
extern HFONT g_font, g_bold, g_big, g_mono;
extern HBRUSH g_bgBrush, g_panelBrush;
inline int S(int v) { return MulDiv(v, g_dpi, 96); }

bool HighContrast();
wstring WindowText(HWND h);
RECT InParent(HWND h);                              // where a control is in its parent
int Ask(const wstring& text, UINT flags);
bool CopyText(const wstring& t);
bool Launch(const wstring& file, const wstring& args = wstring());     // says so itself if it fails
bool BrowseFor(bool folder, const wchar_t* title, const wstring& start, wstring& path);
wstring PsExecForNow();                                // the same for buttons and menus: never waits for a network path
bool PsExecAccepted();                                 // its license, on this account
void AcceptDrops(HWND h);                              // files from Explorer, also when run as administrator
wstring FindPsExec(const wstring& configured);         // blank if there isn't one
wstring FindRemoteControl();
bool IsElevated();
bool SaveAs(const wchar_t* filter, const wchar_t* ext, const wchar_t* name, wstring& path, DWORD* chosen = nullptr);     // chosen: which filter, from 1

void Fill(HDC dc, const RECT& r, COLORREF c);
void Frame(HDC dc, const RECT& r, COLORREF c);
void DrawTextIn(HDC dc, const wstring& s, RECT r, COLORREF c, UINT flags = DT_LEFT);
void DrawChevron(HDC dc, int cx, int cy, int dir, COLORREF c);         // 0 = right, 1 = down, 2 = up

HWND MakeControl(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int id);
enum ButtonKind { btNormal, btPrimary, btCheck, btMenu };
HWND MakeButton(HWND parent, const wchar_t* text, int id, ButtonKind kind = btNormal);
bool Checked(HWND button);
void SetChecked(HWND button, bool on);
void DrawButton(const DRAWITEMSTRUCT* d);
// Never leaves the keyboard on a disabled button: 'instead' gets the focus.
void Enable(HWND c, bool on, HWND instead);
// Ctrl+A and Esc in a text box. Enter sends 'enterCommand' to the parent, if there is one.
void SetUpEdit(HWND edit, int enterCommand = 0);

// A text box that drops down to show what was used before, newest first. The entries live in the
// settings as one text with | between them, which no path can contain. With the list open, Delete
// takes the highlighted entry off.
class History {
public:
    History(wstring& items, int& most) : items_(items), most_(most) {}
    HWND Make(HWND parent, int id, int enterCommand = 0);      // Enter sends 'enterCommand' to the parent, if there is one
    HWND Part(bool list) const;                     // the text box or the list inside it
    void Look();                                    // after a theme or scaling change
    void Fill();                                    // call on CBN_DROPDOWN. Leaves what is typed alone
    void Add(const wstring& path);                  // moves it to the top if it's there already
    void Trim();                                    // after the settings changed
    void ForgetPointed();
    bool Open() const { return SendMessageW(box_, CB_GETDROPPEDSTATE, 0, 0) != 0; }
    HWND Box() const { return box_; }
    int Enter() const { return enter_; }
private:
    vector<wstring> Items() const;
    void Keep(const vector<wstring>& v);
    wstring& items_;
    int& most_;
    HWND box_ = nullptr;
    int enter_ = 0;
};

struct Column { const wchar_t* name; int width; bool right; };
HWND MakeList(HWND parent, const wchar_t* name, DWORD style, int id, const Column* cols, int count);
void ScaleColumns(HWND list, int oldDpi);
void SetSortArrow(HWND list, int col, bool down);   // col -1 = none
void ThemeList(HWND list);
void ThemeScroll(HWND h);                           // dark scroll bars on a text box
void DarkTitle(HWND h);
void ApplyColours();                                // brushes, menus and title bar for the current theme
void MakeFonts();
void SetFonts(HWND parent);                         // g_font for everything on it
vector<int> SelectedRows(HWND list, size_t rows);
void ClearSelection(HWND list);
POINT MenuPoint(HWND list, int row, POINT pt);      // where a row's menu opens, also from the keyboard
// Colours for a list whose text comes from LVN_GETDISPINFO.
LRESULT DrawListRow(NMLVCUSTOMDRAW* c, size_t rows, const std::function<Tone(size_t row, int col, bool& bold)>& style);

// Moves many controls in one go. They are drawn again rather than copied: what Windows copies can
// already have a neighbor on top of it.
class Placer {
public:
    Placer() : d_(BeginDeferWindowPos(32)) {}
    ~Placer() { if (d_) EndDeferWindowPos(d_); }
    void operator()(HWND c, int x, int y, int w, int h) { if (d_ && c) d_ = DeferWindowPos(d_, c, nullptr, x, y, std::max(1, w), std::max(1, h), SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS); }
private:
    HDWP d_;
};

// ---------------------------------------------------------------------------
// Pages. Each tool is one page of the main window.
// ---------------------------------------------------------------------------

enum { pgReady, pgStage, pgDoctor, pgLogs, pgFolders, pgMedia, pgInspect, pgCount };
struct Page {
    const wchar_t* name;
    int icon;
    HWND (*create)(HWND parent);
    void (*look)(int oldDpi);                       // theme or scaling changed; every control already has g_font
    void (*settings)();                             // the settings file was edited
    bool (*key)(MSG& m);                            // shortcuts while this page is showing
    bool (*canClose)();                             // may ask the user
    bool (*working)();                              // something that shouldn't be cut off
    void (*close)();                                // the program is closing
    HWND wnd;                                       // the rest is the main window's
    HWND lastFocus;
    wstring status;
    bool busy;
};
extern Page g_page[pgCount];
extern const Page kReady, kStage, kDoctor, kLogs, kFolders, kMedia, kInspect;

void ShowPage(int page);
int CurrentPage();
void PageStatus(int page, const wstring& s);
void SettingsMerged();                              // saving took over changes made in the file: show them
void Say(const wstring& s);                         // the status line of the page that is showing, from any thread
void PageBusy(int page, bool on);                   // a dot on the page's tab
void Notify(int page, const wstring& title, const wstring& text);
bool RestartAsAdmin(const wstring& args);
void SettingsRescaled();
int EditSettings();                                 // the Settings window: 0 cancelled, 1 saved, 2 wants the file itself
HWND MakePageWindow(HWND parent, const wchar_t* cls, WNDPROC proc);
// The messages every page answers the same way. True if it was one of them.
bool PageMessage(int page, HWND h, UINT m, WPARAM w, LPARAM l, LRESULT& r);

// What one page can ask of another.
void ReadyOpen(const vector<wstring>& pcs, const wstring& software = wstring(), const vector<wstring>& rejected = vector<wstring>());
void StageOpen(const wstring& source, const vector<wstring>& pcs);      // fills the boxes in, but never starts copying
void DoctorOpen(const wstring& pc);
void LogsOpen(const vector<wstring>& files);
void LogsOpenPc(const wstring& pc, const wstring& folderThere = L"C:\\Windows\\CCM\\Logs");
void FoldersOpen(const wstring& path);
struct InspectJob { wstring file, report, compare, snapshot, diffA, diffB; vector<wstring> transforms; };
void InspectOpen(const InspectJob& j);              // the package and its transforms

// Remote tools and the other pages, for one or more PCs. The same items on every page.
void AppendPcMenu(HMENU m, const vector<wstring>& pcs, int fromPage);
bool PcMenuCommand(int cmd, const vector<wstring>& pcs);

// Without a window, for scripts. These return the exit code.
int ReadyReport(const vector<wstring>& pcs, const vector<wstring>& rejected, const wstring& software, const wstring& file);
int FoldersExport(const wstring& folder, const wstring& file);
int InspectReport(const InspectJob& j);
