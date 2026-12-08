// AwkIDE.h -- shared declarations for AwkIDE, an integrated development
// environment for awk programs that runs mawk.exe (or gawk.exe / awk.exe).
//
// Target: Microsoft Visual C++ (C++17), Unicode Win32 API, Windows 10 or
// later.  Also builds with MinGW-w64.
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
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <ole2.h>  // OleInitialize, RevokeDragDrop (left out by WIN32_LEAN_AND_MEAN)
#include <commctrl.h>
#include <commdlg.h>
#include <richedit.h>
#include <shellapi.h>

#include <string>
#include <vector>

#include "resource.h"

#define AWKIDE_NAME    L"AwkIDE"
#define AWKIDE_VERSION L"1.0.0"
#define AWKIDE_AUTHOR  L"Glenn Madine"

// Posted by the runner threads to the main window.
#define WM_APP_RUNDATA (WM_APP + 1)  // output is waiting: call RunTake()
#define WM_APP_RUNDONE (WM_APP + 2)  // lParam: RunDone*, owned by the receiver

// ------------------------------------------------------------------ Util.cpp
extern HINSTANCE g_hInst;
extern UINT g_dpi;  // DPI of the main window
int DpiScale(int px);  // scales a 96-DPI pixel size to g_dpi

std::wstring Utf8ToWide(const std::string& s);
std::string WideToUtf8(const std::wstring& s);
// Decodes file bytes: UTF-8 (with or without BOM), UTF-16 with BOM, or the
// ANSI code page when the bytes are not valid UTF-8.
std::wstring DecodeBytes(const std::string& bytes);
// Converts CRLF and lone CR to LF; reports whether CRLF was present.
std::wstring ToLF(const std::wstring& text, bool* hadCrlf = nullptr);
bool ReadTextFile(const std::wstring& path, std::wstring& textLF, bool* hadCrlf, std::wstring& err);
// Writes UTF-8 without a BOM; `textLF' uses LF and is converted to CRLF
// when `crlf' is set.
bool WriteTextFile(const std::wstring& path, const std::wstring& textLF, bool crlf, std::wstring& err);
std::wstring LastErrorText(DWORD code);
std::wstring FileNamePart(const std::wstring& path);
std::wstring DirPart(const std::wstring& path);
std::wstring ExeDir();
bool FileExists(const std::wstring& path);
bool DirExists(const std::wstring& path);
std::wstring Trim(const std::wstring& s);
std::vector<std::wstring> SplitLines(const std::wstring& s);  // on LF, CRLF or CR
bool StartsWithNoCase(const std::wstring& s, const std::wstring& prefix);
bool EqualsNoCase(const std::wstring& a, const std::wstring& b);

// -------------------------------------------------------------- Settings.cpp
struct Settings {
    // Main window
    int winX = CW_USEDEFAULT, winY = CW_USEDEFAULT, winW = 0, winH = 0;
    bool maximized = false;
    int splitV = 560;    // program pane width, thousandths of the client width
    int splitH = 450;    // input pane height, thousandths of the right column
    int splitMsg = 180;  // messages height, thousandths of the work area

    // Editor
    std::wstring fontFace = L"Consolas";
    int fontSize = 10;  // points
    int tabWidth = 4;
    bool useSpaces = true;

    // Running
    std::wstring interpreter;  // blank: mawk.exe beside AwkIDE.exe, then the PATH
    bool clearOutput = true;
    bool saveBeforeRun = false;
    bool autoJump = true;

    // Run options (Run > Run Options)
    std::wstring fs;        // -F
    std::wstring vars;      // -v, one name=value per line
    std::wstring options;   // raw text placed before the program
    std::wstring operands;  // raw text placed after the program
    int inputMode = 0;      // 0: Input pane, 1: files, 2: none
    std::wstring files;     // input files, one per line
    std::wstring workDir;   // blank: the program's folder

    std::vector<std::wstring> mru;  // most recent first
    std::wstring lastFile;
};

extern Settings g_set;
std::wstring StorageDir();  // %USERPROFILE%\AwkIDE_Storage, created on first use
void LoadSettings();
void SaveSettings();

// ---------------------------------------------------------------- Runner.cpp
struct RunSpec {
    std::wstring exe;      // full path of the interpreter
    std::wstring cmdLine;  // the complete command line, program name first
    std::wstring workDir;
};

struct RunDone {
    DWORD exitCode;
    ULONGLONG elapsedMs;
    bool stopped;  // ended by RunStop()
};

bool RunStart(HWND notify, const RunSpec& spec, std::wstring& err);
void RunStop();
bool RunActive();
void RunAcknowledge();                       // call before draining
bool RunTake(int stream, std::string& out);  // 0 stdout, 1 stderr
// The interpreter to use: the configured one if set (a full path, or a name
// searched for on the PATH), else what DetectInterpreter() finds.
std::wstring ResolveInterpreter(const std::wstring& configured);
std::wstring DetectInterpreter();

// ---------------------------------------------------------------- Editor.cpp
void RegisterEditorClasses();
HWND CreateCodeEditor(HWND parent, int id);
HWND CreateGutter(HWND parent, HWND editor);
HWND CreateTextPane(HWND parent, int id, bool readOnly);
void ApplyEditorSettings(HWND editor);  // font and tab stops from g_set
void ApplyPaneFont(HWND pane);
void UpdateEditorFonts();               // after a DPI or font change
int GutterWidth();
void RefreshGutter();
void ScheduleHighlight(HWND mainWnd);   // recolour soon (timer)
void HighlightVisible();                // recolour the visible lines now
bool FirstVisibleLineChanged();

std::wstring GetPaneText(HWND pane);    // lines separated by LF
void SetPaneText(HWND pane, const std::wstring& textLF);  // clears undo
void AppendPaneText(HWND pane, const std::wstring& text);
long PaneTextLength(HWND pane);

void EditorGoToLine(int line1);         // 1-based; selects the line
int EditorCaretLine(int* col1);         // 1-based line, 1-based column
void EditorToggleComment();
void EditorInsertSnippet(const wchar_t* snippet);
std::wstring EditorWordAtCaret();
void PastePlainText(HWND pane);
bool EditorFind(const std::wstring& what, bool down, bool matchCase, bool wholeWord);
bool EditorReplaceSelection(const std::wstring& what, const std::wstring& with, bool matchCase);
int EditorReplaceAll(const std::wstring& what, const std::wstring& with, bool matchCase, bool wholeWord);

// ------------------------------------------------------------- Reference.cpp
void RegisterReferenceClass();
void ShowReference(HWND owner, const std::wstring& word);
