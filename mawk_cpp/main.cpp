// main.cpp -- command-line driver for the awk-like interpreter.

#include "awk.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <fcntl.h>
#  include <io.h>
#  include <process.h>
#  include <windows.h>
#  include <shellapi.h>
#  if defined(_MSC_VER)
#    pragma comment(lib, "shell32.lib")
#  endif
#else
#  include <pthread.h>
#endif

namespace {

// Release information.  kVersion, kAuthor and kProgName are overridable at
// build time (see awk.h); kBuildDate comes from the compiler, so it is always
// the date this binary was compiled.
const char* const kVersion   = AWK_VERSION;
const char* const kAuthor    = AWK_AUTHOR;
const char* const kProgName  = AWK_PROGNAME;
const char* const kBuildDate = __DATE__;

void showVersion() {
    std::printf("%s %s\nBuild date: %s\nAuthor: %s\n", kProgName, kVersion, kBuildDate, kAuthor);
}

// --help writes to stdout (and succeeds); a usage error writes to stderr.
void usage(std::FILE* to) {
    std::fprintf(to,
                 "%s %s\n"
                 "usage: %s [-F fs] [-v var=value] 'program' [file ...]\n"
                 "       %s [-F fs] [-v var=value] -f programfile [file ...]\n"
                 "       %s (-h | --help)\n"
                 "       %s (-V | --version)\n",
                 kProgName, kVersion,
                 kProgName, kProgName,
                 kProgName, kProgName);
}

bool addAssignment(std::vector<std::pair<std::string, std::string> >& assigns,
                   const std::string& arg) {
    size_t eq = arg.find('=');
    if (eq == std::string::npos || eq == 0) return false;
    // The value is processed for escape sequences, as gawk does for -v.
    assigns.push_back(std::make_pair(arg.substr(0, eq), awk::decodeEscapes(arg.substr(eq + 1))));
    return true;
}

// -F's argument: escapes are processed, and a lone "t" means a tab, as in
// gawk (`-Ft').
std::string fieldSeparatorArg(const std::string& v) {
    if (v == "t") return "\t";
    return awk::decodeEscapes(v);
}

// The name the program was invoked by, for ARGV[0]: the last path component,
// without a Windows ".exe".
std::string invokedName(const std::string& argv0) {
    size_t slash = argv0.find_last_of("/\\");
    std::string base = (slash == std::string::npos) ? argv0 : argv0.substr(slash + 1);
    if (base.size() > 4) {
        std::string ext = base.substr(base.size() - 4);
        for (size_t i = 0; i < ext.size(); ++i) ext[i] = (char)std::tolower((unsigned char)ext[i]);
        if (ext == ".exe") base.resize(base.size() - 4);
    }
    return base.empty() ? std::string("awk") : base;
}

// The command line as UTF-8 strings.  On Windows the narrow argv is in the
// ANSI code page, which cannot hold every file name, so the wide command
// line is converted instead.
std::vector<std::string> commandLine(int argc, char** argv) {
    std::vector<std::string> args;
#if defined(_WIN32)
    int wargc = 0;
    wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv) {
        for (int i = 0; i < wargc; ++i) {
            const int len = (int)wcslen(wargv[i]);
            int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], len, nullptr, 0, nullptr, nullptr);
            std::string s((size_t)n, '\0');
            if (n > 0) WideCharToMultiByte(CP_UTF8, 0, wargv[i], len, &s[0], n, nullptr, nullptr);
            args.push_back(s);
        }
        LocalFree(wargv);
        return args;
    }
#endif
    for (int i = 0; i < argc; ++i) args.push_back(argv[i]);
    return args;
}

// ----------------------------------------------------------------- big stack
// The interpreter recurses on user function calls and on nested
// expressions, and a deep recursion must end in an error message, not a
// crash.  The main thread's stack is 1 MB on Windows, which is only a few
// hundred awk-level calls, so the program runs on a thread of its own with a
// large stack, and awk::stackCheck() keeps it within that.  The memory is
// only reserved, not committed, until it is used.
const size_t kBigStack = sizeof(void*) >= 8 ? (size_t)512 << 20 : (size_t)64 << 20;
const size_t kStackMargin = (size_t)4 << 20;  // headroom for C library calls
const size_t kFallbackBudget = (size_t)512 << 10;

struct Job {
    std::function<int()> body;
    size_t budget = 0;
    int result = 2;
};

void runJob(Job& job) {
    awk::stackInit(job.budget);
    job.result = job.body();
}

#if defined(_WIN32)
unsigned __stdcall jobThread(void* p) {
    runJob(*static_cast<Job*>(p));
    return 0;
}
#else
void* jobThread(void* p) {
    runJob(*static_cast<Job*>(p));
    return nullptr;
}
#endif

int runWithBigStack(std::function<int()> body) {
    Job job;
    job.body = std::move(body);
    job.budget = kBigStack - kStackMargin;
#if defined(_WIN32)
    uintptr_t h = _beginthreadex(nullptr, (unsigned)kBigStack, jobThread, &job,
                                 STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (h != 0) {
        WaitForSingleObject((HANDLE)h, INFINITE);
        CloseHandle((HANDLE)h);
        return job.result;
    }
#else
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) == 0) {
        pthread_t tid;
        bool started = pthread_attr_setstacksize(&attr, kBigStack) == 0 &&
                       pthread_create(&tid, &attr, jobThread, &job) == 0;
        pthread_attr_destroy(&attr);
        if (started) {
            pthread_join(tid, nullptr);
            return job.result;
        }
    }
#endif
    // No thread: run here, with a budget that fits a default-sized stack.
    job.budget = kFallbackBudget;
    runJob(job);
    return job.result;
}

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    // Unix-style line endings on output, so pipelines and captured files match
    // other awk implementations byte for byte.  Piped or redirected input is
    // read in binary mode too, like files: CRLF is handled when records are
    // split, and a Ctrl-Z byte in the data is not taken as end of input.  A
    // console keeps text mode so Ctrl-Z still ends typed input.
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    if (!_isatty(_fileno(stdin))) _setmode(_fileno(stdin), _O_BINARY);
#endif

    const std::vector<std::string> args = commandLine(argc, argv);
    std::vector<std::pair<std::string, std::string> > assigns;
    std::vector<std::string> programFiles;
    std::vector<std::string> operands;
    std::string programText;
    bool haveProgram = false;
    bool noMoreOptions = false;

    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];

        if (!noMoreOptions && a == "--") {
            noMoreOptions = true;
            continue;
        }

        if (!noMoreOptions && a.size() >= 2 && a[0] == '-') {
            if (a == "-f" || a == "-v" || a == "-F") {
                if (i + 1 >= args.size()) {
                    std::fprintf(stderr, "%s: option %s requires an argument\n", kProgName, a.c_str());
                    return 2;
                }
                std::string val = args[++i];
                if (a == "-f")
                    programFiles.push_back(val);
                else if (a == "-F")
                    assigns.push_back(std::make_pair(std::string("FS"), fieldSeparatorArg(val)));
                else if (!addAssignment(assigns, val))
                    std::fprintf(stderr, "%s: malformed -v assignment '%s'\n", kProgName, val.c_str());
                continue;
            }
            if (a.compare(0, 2, "-f") == 0) {
                programFiles.push_back(a.substr(2));
                continue;
            }
            if (a.compare(0, 2, "-F") == 0) {
                assigns.push_back(std::make_pair(std::string("FS"), fieldSeparatorArg(a.substr(2))));
                continue;
            }
            if (a.compare(0, 2, "-v") == 0) {
                if (!addAssignment(assigns, a.substr(2)))
                    std::fprintf(stderr, "%s: malformed -v assignment '%s'\n", kProgName, a.c_str());
                continue;
            }
            if (a == "-h" || a == "--help") {
                usage(stdout);
                return 0;
            }
            if (a == "-V" || a == "--version") {
                showVersion();
                return 0;
            }
            std::fprintf(stderr, "%s: unknown option '%s'\n", kProgName, a.c_str());
            usage(stderr);
            return 2;
        }

        if (!haveProgram && programFiles.empty()) {
            // Option processing stops at the program text; everything after it
            // is a file name or a var=value assignment operand.
            programText = a;
            haveProgram = true;
            noMoreOptions = true;
            continue;
        }
        operands.push_back(a);
    }

    std::string source;
    if (!programFiles.empty()) {
        for (size_t i = 0; i < programFiles.size(); ++i) {
            std::string text;
            if (programFiles[i] == "-") {
                char buf[4096];
                size_t n;
                while ((n = std::fread(buf, 1, sizeof buf, stdin)) > 0) text.append(buf, n);
            } else if (!awk::readWholeFile(programFiles[i], text)) {
                std::fprintf(stderr, "%s: cannot open program file '%s'\n", kProgName,
                             programFiles[i].c_str());
                return 2;
            }
            source += text;
            source += "\n";
        }
    } else if (haveProgram) {
        source = programText;
    } else {
        usage(stderr);
        return 2;
    }

    const std::string argv0 = invokedName(args.empty() ? std::string() : args[0]);
    return runWithBigStack([&]() -> int {
        try {
            awk::Program prog = awk::parseProgram(source);
            awk::Interp interp;
            interp.setProgName(kProgName);
            interp.setArgv0(argv0);
            return interp.run(prog, operands, assigns);
        } catch (awk::AwkError& e) {
            std::fflush(stdout);
            std::fprintf(stderr, "%s: %s\n", kProgName, e.msg.c_str());
            return 2;
        } catch (std::exception& e) {
            std::fflush(stdout);
            std::fprintf(stderr, "%s: internal error: %s\n", kProgName, e.what());
            return 2;
        }
    });
}
