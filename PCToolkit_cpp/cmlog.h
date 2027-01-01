// cmlog.h - Reading ConfigMgr logs and explaining the error codes in them.
// Used by the Logs page and by the Client doctor page.
#pragma once
#include "common.h"

// One record: <![LOG[text]LOG]!><time="20:15:01.123+300" date="12-26-2026" component="CcmExec" context="" type="3" thread="1" file="x">
struct CcmRecord {
    size_t at = 0;                  // where it starts
    wstring text, time, date, component, thread, file;
    int type = 1;                   // 0 verbose, 1 info, 2 warning, 3 error
};
// Calls 'found' for every complete record and returns how many characters were used, so a line
// that ConfigMgr is still writing is picked up next time. With 'skipCut', a record that was cut
// off by the start of another one is left out instead of being shown together with it.
size_t ScanCcm(const wstring& t, bool skipCut, const std::function<void(CcmRecord&)>& found);

wstring KnownProblem(const wstring& text);          // a few plain words about a common code in the text, or blank
wstring LookupCode(DWORD code);                     // the full explanation of one code
vector<std::pair<wstring, DWORD>> FindCodes(const wstring& message);
wstring SystemMessage(DWORD code);
