// Runner.cpp -- runs the awk interpreter as a child process and collects
// its output.
//
// The child's stdout and stderr are pipes, each drained by a reader thread
// into a buffer; the main window is told (one posted message at a time)
// when there is something to collect.  A worker thread waits for the child
// to exit and reports the exit code.  The child runs in a job object, so
// Stop ends it together with anything it started (system(), pipes).

#include "AwkIDE.h"

#include <atomic>
#include <mutex>

namespace {

struct Channel {
    std::mutex m;
    std::string data;
};

Channel g_channels[2];
std::atomic<bool> g_posted{false};    // a WM_APP_RUNDATA is waiting in the queue
std::atomic<bool> g_active{false};
std::atomic<bool> g_stopRequested{false};
std::mutex g_jobMutex;
HANDLE g_job = nullptr;
HANDLE g_proc = nullptr;  // the interpreter, for Stop when there is no job object
HWND g_notify = nullptr;

const size_t kBackpressure = 4u << 20;  // a reader waits while 4 MB is uncollected

struct ReaderArgs {
    HANDLE pipe;
    int which;
};

DWORD WINAPI ReaderThread(LPVOID p) {
    ReaderArgs a = *static_cast<ReaderArgs*>(p);
    delete static_cast<ReaderArgs*>(p);
    std::vector<char> buf(65536);
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(a.pipe, buf.data(), (DWORD)buf.size(), &n, nullptr) || n == 0) break;
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(g_channels[a.which].m);
                if (g_channels[a.which].data.size() < kBackpressure || g_stopRequested) {
                    g_channels[a.which].data.append(buf.data(), n);
                    break;
                }
            }
            Sleep(5);  // the window is behind: let it catch up (the child waits on the pipe)
        }
        if (!g_posted.exchange(true)) PostMessageW(g_notify, WM_APP_RUNDATA, 0, 0);
    }
    CloseHandle(a.pipe);
    return 0;
}

struct WorkerArgs {
    HANDLE process;
    HANDLE readers[2];
    ULONGLONG start;
};

DWORD WINAPI WorkerThread(LPVOID p) {
    WorkerArgs a = *static_cast<WorkerArgs*>(p);
    delete static_cast<WorkerArgs*>(p);

    WaitForSingleObject(a.process, INFINITE);
    const ULONGLONG elapsed = GetTickCount64() - a.start;

    // The readers finish when every copy of the pipes' write ends is closed.
    // A process the program started and left running (start notepad) may
    // still hold them; don't wait for it forever.
    if (WaitForMultipleObjects(2, a.readers, TRUE, 3000) == WAIT_TIMEOUT) {
        for (int attempt = 0; attempt < 10; ++attempt) {
            CancelSynchronousIo(a.readers[0]);
            CancelSynchronousIo(a.readers[1]);
            if (WaitForMultipleObjects(2, a.readers, TRUE, 200) != WAIT_TIMEOUT) break;
        }
    }

    DWORD code = 0;
    GetExitCodeProcess(a.process, &code);
    CloseHandle(a.process);
    CloseHandle(a.readers[0]);
    CloseHandle(a.readers[1]);

    RunDone* done = new RunDone{code, elapsed, g_stopRequested.load()};
    {
        std::lock_guard<std::mutex> lk(g_jobMutex);
        if (g_job) {
            CloseHandle(g_job);
            g_job = nullptr;
        }
        if (g_proc) {
            CloseHandle(g_proc);
            g_proc = nullptr;
        }
        g_active = false;
    }
    if (!PostMessageW(g_notify, WM_APP_RUNDONE, 0, (LPARAM)done)) delete done;
    return 0;
}

}  // namespace

bool RunStart(HWND notify, const RunSpec& spec, std::wstring& err) {
    if (g_active) {
        err = L"A program is already running.";
        return false;
    }
    g_notify = notify;
    g_stopRequested = false;
    g_posted = false;
    for (Channel& c : g_channels) {
        std::lock_guard<std::mutex> lk(c.m);
        c.data.clear();
    }

    SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
    HANDLE outR = nullptr, outW = nullptr, errR = nullptr, errW = nullptr;
    if (!CreatePipe(&outR, &outW, &sa, 0)) {
        err = L"Couldn't create a pipe: " + LastErrorText(GetLastError());
        return false;
    }
    if (!CreatePipe(&errR, &errW, &sa, 0)) {
        err = L"Couldn't create a pipe: " + LastErrorText(GetLastError());
        CloseHandle(outR);
        CloseHandle(outW);
        return false;
    }
    // Only the child's ends are inherited.
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);
    // Standard input is the null device, so a program that reads it gets
    // end-of-file at once instead of waiting forever.
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW si = {};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = outW;
    si.hStdError = errW;
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> cmd(spec.cmdLine.begin(), spec.cmdLine.end());
    cmd.push_back(L'\0');

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    const BOOL ok = CreateProcessW(spec.exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, nullptr,
                                   spec.workDir.empty() ? nullptr : spec.workDir.c_str(), &si, &pi);
    const DWORD createError = GetLastError();
    CloseHandle(outW);
    CloseHandle(errW);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        err = L"Couldn't start " + spec.exe + L": " + LastErrorText(createError);
        CloseHandle(outR);
        CloseHandle(errR);
        if (job) CloseHandle(job);
        return false;
    }
    if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
        CloseHandle(job);  // Stop will then end only the interpreter itself
        job = nullptr;
    }

    HANDLE proc = nullptr;
    DuplicateHandle(GetCurrentProcess(), pi.hProcess, GetCurrentProcess(), &proc, PROCESS_TERMINATE, FALSE, 0);

    HANDLE readers[2];
    readers[0] = CreateThread(nullptr, 0, ReaderThread, new ReaderArgs{outR, 0}, 0, nullptr);
    readers[1] = CreateThread(nullptr, 0, ReaderThread, new ReaderArgs{errR, 1}, 0, nullptr);
    {
        std::lock_guard<std::mutex> lk(g_jobMutex);
        g_job = job;
        g_proc = proc;
        g_active = true;
    }
    const ULONGLONG start = GetTickCount64();
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    WorkerArgs* wa = new WorkerArgs{pi.hProcess, {readers[0], readers[1]}, start};
    HANDLE worker = CreateThread(nullptr, 0, WorkerThread, wa, 0, nullptr);
    if (!worker) {
        // Without the thread nothing would report the end of the run: stop
        // the program and say why.
        err = L"Couldn't start a thread to watch the program: " + LastErrorText(GetLastError());
        delete wa;
        RunStop();
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hProcess);
        std::lock_guard<std::mutex> lk(g_jobMutex);
        if (g_job) CloseHandle(g_job);
        if (g_proc) CloseHandle(g_proc);
        g_job = g_proc = nullptr;
        g_active = false;
        return false;
    }
    CloseHandle(worker);
    return true;
}

void RunStop() {
    g_stopRequested = true;
    std::lock_guard<std::mutex> lk(g_jobMutex);
    if (g_job)
        TerminateJobObject(g_job, 1);  // the interpreter and everything it started
    else if (g_proc)
        TerminateProcess(g_proc, 1);
}

bool RunActive() { return g_active; }

void RunAcknowledge() { g_posted = false; }

bool RunTake(int stream, std::string& out) {
    Channel& c = g_channels[stream ? 1 : 0];
    std::lock_guard<std::mutex> lk(c.m);
    out.swap(c.data);
    c.data.clear();
    return !out.empty();
}

std::wstring DetectInterpreter() {
    const std::wstring beside = ExeDir() + L"\\mawk.exe";
    if (FileExists(beside)) return beside;
    static const wchar_t* const names[] = {L"mawk.exe", L"gawk.exe", L"awk.exe"};
    for (const wchar_t* name : names) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = SearchPathW(nullptr, name, nullptr, (DWORD)(sizeof buf / sizeof buf[0]), buf, nullptr);
        if (n > 0 && n < sizeof buf / sizeof buf[0]) return std::wstring(buf, n);
    }
    return std::wstring();
}

std::wstring ResolveInterpreter(const std::wstring& configured) {
    const std::wstring c = Trim(configured);
    if (c.empty()) return DetectInterpreter();
    if (c.find_first_of(L"\\/:") != std::wstring::npos) return FileExists(c) ? c : std::wstring();
    // A bare name such as gawk.exe: look for it the way a shell would.
    std::wstring name = c;
    if (name.find(L'.') == std::wstring::npos) name += L".exe";
    wchar_t buf[MAX_PATH * 2];
    DWORD n = SearchPathW(nullptr, name.c_str(), nullptr, (DWORD)(sizeof buf / sizeof buf[0]), buf, nullptr);
    return (n > 0 && n < sizeof buf / sizeof buf[0]) ? std::wstring(buf, n) : std::wstring();
}
