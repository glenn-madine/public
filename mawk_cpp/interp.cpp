// interp.cpp -- tree-walking interpreter for awk.

#include "awk.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <exception>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <io.h>
#  include <process.h>
#  include <windows.h>
#else
#  include <sys/wait.h>
#  include <unistd.h>
extern "C" char** environ;
#endif

namespace awk {

// ================================================================== stack guard

namespace {
// Addresses are kept as integers: only their distance apart matters.
uintptr_t gStackBase = 0;
size_t gStackBudget = 0;

uintptr_t stackHere() {
    volatile char here = 0;
    return (uintptr_t)&here;
}
}  // namespace

void stackInit(size_t budgetBytes) {
    gStackBase = stackHere();
    gStackBudget = budgetBytes;
}

void stackCheck() {
    if (gStackBudget == 0) return;
    const uintptr_t p = stackHere();
    // Stacks grow downwards on every platform this targets.
    if (p < gStackBase && (size_t)(gStackBase - p) > gStackBudget)
        throw AwkError{"function calls or expressions nested too deeply (out of stack space)"};
}

// ================================================================== platform

namespace {

#if defined(_WIN32)
std::wstring widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) {  // not valid UTF-8: fall back to the ANSI code page
        n = MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), nullptr, 0);
        std::wstring w((size_t)n, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), &w[0], n);
        return w;
    }
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::string narrow(const wchar_t* w, size_t len) {
    if (len == 0) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w, (int)len, nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, (int)len, &s[0], n, nullptr, nullptr);
    return s;
}
#else
// Turns a wait() status into what awk reports: the exit status, or 256 plus
// the signal number for a command killed by a signal (512 plus it when the
// signal also dumped core), as gawk does.
int waitStatus(int st) {
    if (st == -1) return -1;
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) {
#  ifdef WCOREDUMP
        if (WCOREDUMP(st)) return 512 + WTERMSIG(st);
#  endif
        return 256 + WTERMSIG(st);
    }
    return st;
}
#endif

}  // namespace

std::FILE* openFile(const std::string& path, const char* mode) {
#if defined(_WIN32)
    return _wfopen(widen(path).c_str(), widen(mode).c_str());
#else
    return std::fopen(path.c_str(), mode);
#endif
}

int openReadFd(const std::string& path, std::string& err, bool& isDir) {
    isDir = false;
#if defined(_WIN32)
    const std::wstring w = widen(path);
    struct _stat64 st;
    if (_wstat64(w.c_str(), &st) == 0 && (st.st_mode & _S_IFDIR)) {
        isDir = true;
        return -1;
    }
    int fd = _wopen(w.c_str(), _O_RDONLY | _O_BINARY);
#else
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
            ::close(fd);
            isDir = true;
            return -1;
        }
    }
#endif
    if (fd < 0) err = std::strerror(errno);
    return fd;
}

long readFd(int fd, char* buf, size_t n) {
#if defined(_WIN32)
    return (long)_read(fd, buf, (unsigned)n);
#else
    for (;;) {
        ssize_t got = ::read(fd, buf, n);
        if (got < 0 && errno == EINTR) continue;
        return (long)got;
    }
#endif
}

void closeFd(int fd) {
#if defined(_WIN32)
    _close(fd);
#else
    ::close(fd);
#endif
}

std::FILE* openPipe(const std::string& cmd, bool forWriting) {
#if defined(_WIN32)
    // Binary mode, so output sent to a command has the same LF line endings
    // as everything else this program writes.
    return _wpopen(widen(cmd).c_str(), forWriting ? L"wb" : L"rb");
#else
    return popen(cmd.c_str(), forWriting ? "w" : "r");
#endif
}

int closePipe(std::FILE* p) {
#if defined(_WIN32)
    return _pclose(p);
#else
    return waitStatus(pclose(p));
#endif
}

int runSystem(const std::string& cmd) {
#if defined(_WIN32)
    return _wsystem(widen(cmd).c_str());
#else
    return waitStatus(std::system(cmd.c_str()));
#endif
}

std::vector<std::string> environmentStrings() {
    std::vector<std::string> v;
#if defined(_WIN32)
    wchar_t* block = GetEnvironmentStringsW();
    if (!block) return v;
    for (const wchar_t* e = block; *e; e += wcslen(e) + 1)
        if (*e != L'=') v.push_back(narrow(e, wcslen(e)));  // skip "=C:=C:\\..." entries
    FreeEnvironmentStringsW(block);
#else
    for (char** e = environ; e && *e; ++e) v.push_back(std::string(*e));
#endif
    return v;
}

// ================================================================== helpers

bool readWholeFile(const std::string& path, std::string& out, std::string* err) {
    std::FILE* f = openFile(path, "rb");
    if (!f) {
        if (err) *err = std::strerror(errno);
        return false;
    }
    out.clear();
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

namespace {

// A string's numeric value never uses hex notation: "0x10" is 0 to awk, even
// though the C library would read it as 16.  inf/nan are not numbers either.
bool hasHexPrefix(const char* p) {
    while (*p && std::isspace((unsigned char)*p)) ++p;
    if (*p == '+' || *p == '-') ++p;
    return p[0] == '0' && (p[1] == 'x' || p[1] == 'X');
}

double decimalPrefix(const char* p) {
    if (hasHexPrefix(p)) return 0.0;
    char* end = nullptr;
    double d = std::strtod(p, &end);
    if (end == p) return 0.0;
    if (!std::isfinite(d)) {
        const char* q = p;
        while (*q && std::isspace((unsigned char)*q)) ++q;
        return *q == '-' ? d : 0.0;  // gawk only accepts a signed -inf
    }
    return d;
}

// FIELDWIDTHS designators: "width", "skip:width", and a final "*" for
// whatever is left of the record.
std::vector<FieldWidth> parseFieldWidths(const std::string& spec) {
    std::vector<FieldWidth> fw;
    const char* p = spec.c_str();
    for (;;) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;

        const char* token = p;
        auto bad = [&]() {
            return AwkError{"invalid FIELDWIDTHS value, for field " +
                            std::to_string(fw.size() + 1) + ", near `" + token + "'"};
        };

        long skip = 0;
        char* end = nullptr;
        long width = std::strtol(p, &end, 10);
        if (end == p) {
            if (*p != '*') throw bad();
        } else if (*end == ':') {
            if (width <= 0) throw bad();
            skip = width;
            p = end + 1;
            if (*p == '-' || *p == ' ' || *p == '\t' || !*p) throw bad();
            width = std::strtol(p, &end, 10);
            if (end == p) {
                if (*p != '*') throw bad();
            } else if (width <= 0) {
                throw bad();
            }
        } else if (width <= 0) {
            throw bad();
        }

        if (*p == '*' && end == p) {  // "*" or "skip:*": rest of the record
            ++end;
            while (*end == ' ' || *end == '\t') ++end;
            if (*end) throw AwkError{"`*' must be the last designator in FIELDWIDTHS"};
            fw.push_back(FieldWidth{skip, -1});
            break;
        }
        fw.push_back(FieldWidth{skip, width});
        p = end;
        if (*p && *p != ' ' && *p != '\t') throw bad();
    }
    return fw;
}

}  // namespace

bool Value::looksNumeric(const std::string& s) {
    if (s.empty()) return false;
    const char* p = s.c_str();
    while (*p && std::isspace((unsigned char)*p)) ++p;
    if (!*p || hasHexPrefix(p)) return false;
    char* end = nullptr;
    double d = std::strtod(p, &end);
    if (end == p || !std::isfinite(d)) return false;
    while (*end && std::isspace((unsigned char)*end)) ++end;
    return *end == '\0';
}

namespace {

bool validFloatFormat(const std::string& fmt) {
    if (fmt.size() < 2 || fmt[0] != '%') return false;
    size_t i = 1;
    while (i < fmt.size() && std::strchr("-+ #0'.0123456789", fmt[i])) ++i;
    return i + 1 == fmt.size() && std::strchr("eEfFgG", fmt[i]) != nullptr;
}

// NaN and infinity are spelled here rather than by the C runtime, which
// differs between platforms (MSVC prints NaN as "-nan(ind)").  gawk always
// shows the sign: "+inf", "-inf", "+nan", "-nan" (log(-1) is "-nan").
std::string nanInfText(double d) {
    if (std::isnan(d)) return std::signbit(d) ? "-nan" : "+nan";
    return d < 0 ? "-inf" : "+inf";
}

// snprintf into a buffer that grows when the result does not fit.
std::string formatC(const std::string& spec, double v) {
    char buf[512];
    int n = std::snprintf(buf, sizeof buf, spec.c_str(), v);
    if (n < 0) return std::string();
    if ((size_t)n < sizeof buf) return std::string(buf, (size_t)n);
    std::vector<char> big((size_t)n + 1);
    std::snprintf(big.data(), big.size(), spec.c_str(), v);
    return std::string(big.data(), (size_t)n);
}

// Formats one number with a CONVFMT/OFMT-style format the way gawk does: the
// format may hold literal text, `%%', and one conversion of any kind -- an
// integer one included, so CONVFMT = "%d" turns 3.7 into "3".  A format with
// no conversion at all is copied as it is.  Conversions after the first have
// no argument and print nothing.
std::string formatNumber(const std::string& fmt, double d) {
    std::string out;
    bool used = false;
    for (size_t i = 0; i < fmt.size(); ++i) {
        if (fmt[i] != '%') {
            out.push_back(fmt[i]);
            continue;
        }
        if (i + 1 < fmt.size() && fmt[i + 1] == '%') {
            out.push_back('%');
            ++i;
            continue;
        }
        size_t j = i + 1;
        std::string spec = "%";
        while (j < fmt.size() && std::strchr("-+ #0'", fmt[j]) && fmt[j] != '\0') {
            if (fmt[j] != '\'') spec.push_back(fmt[j]);  // grouping: no-op in C locale
            ++j;
        }
        while (j < fmt.size() && (std::isdigit((unsigned char)fmt[j]) || fmt[j] == '.'))
            spec.push_back(fmt[j++]);
        while (j < fmt.size() && std::strchr("hlLqjzt", fmt[j]) && fmt[j] != '\0') ++j;
        if (j >= fmt.size()) {
            out.append(fmt, i, std::string::npos);
            break;
        }
        const char conv = fmt[j];
        i = j;
        if (used) continue;
        used = true;
        // Integer conversions print the truncated value's digits via "%.0f"
        // (which takes the flags and width but not the precision).
        const std::string intSpec = spec.substr(0, spec.find('.')) + ".0f";
        if (conv == 'd' || conv == 'i') {
            const double t = std::trunc(d);
            if (std::fabs(t) < 9.2e18) {  // keeps the precision (%5.3d)
                char buf[128];
                std::snprintf(buf, sizeof buf, (spec + "lld").c_str(), (long long)t);
                out += buf;
            } else {
                out += formatC(intSpec, t);
            }
        } else if (std::strchr("eEfFgGaA", conv)) {
            out += formatC(spec + conv, d);
        } else if (std::strchr("ouxX", conv) && d >= 0) {
            out += formatC(intSpec, std::trunc(d));  // rare; decimal digits
        } else {
            out += formatC("%.6g", d);
        }
    }
    return out;
}

std::string numToStr(double d, const std::string& fmt) {
    if (std::isnan(d) || std::isinf(d)) return nanInfText(d);
    if (d == 0.0) return "0";  // negative zero prints as 0, as in gawk
    if (d == std::floor(d) && std::fabs(d) < 1e300) return formatC("%.0f", d);  // integers in full
    // The usual "%.6g"-style format goes straight to the C library.
    if (validFloatFormat(fmt) && fmt.find('\'') == std::string::npos) return formatC(fmt, d);
    return formatNumber(fmt, d);
}

// ---------------------------------------------------------------- integers
// gawk keeps every number in a double, so a bitwise result that needs more
// than 53 significant bits is cut down to the bits from its lowest set bit
// up to 53 significant ones.  Reproducing that keeps results identical.
double makeInteger(unsigned long long n) {
    if (n == 0) return 0.0;
    int low = 0;
    while (((n >> low) & 1ULL) == 0) ++low;
    if ((n >> low) >> 53) n &= (1ULL << (low + 53)) - 1;  // low + 53 < 64 here
    return (double)n;
}

unsigned long long bitsOf(double d, const std::string& fn) {
    if (d < 0.0) throw AwkError{fn + ": negative values are not allowed"};
    if (!(d < 18446744073709551616.0)) return 0ULL;  // out of range for uintmax
    return (unsigned long long)d;
}

// compl() complements inside a 53-bit window that widens over the run of low
// one bits (up to a full 64), which is what gawk's double arithmetic gives.
double complementOf(unsigned long long x) {
    const unsigned long long low = x & ((1ULL << 53) - 1);
    int k = 53;
    while (k < 64 && ((low >> (k - 53)) & 1ULL) != 0) ++k;
    unsigned long long all = (k == 64) ? ~0ULL : ((1ULL << k) - 1);
    return (double)(all - low);
}

// strtonum(): hex and leading-zero octal are read as such, anything else is
// the longest numeric prefix.
double strToNum(const std::string& s) {
    if (s.size() > 1 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        unsigned long long v = 0;
        for (size_t i = 2; i < s.size() && std::isxdigit((unsigned char)s[i]); ++i) {
            char h = s[i];
            v = v * 16 + (unsigned)(h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
        }
        return (double)v;
    }
    if (s.size() > 1 && s[0] == '0') {
        bool octal = true;
        for (size_t i = 1; i < s.size(); ++i)
            if (s[i] < '0' || s[i] > '7') {
                octal = false;
                break;
            }
        if (octal) {
            unsigned long long v = 0;
            for (size_t i = 1; i < s.size(); ++i) v = v * 8 + (unsigned)(s[i] - '0');
            return (double)v;
        }
    }
    return decimalPrefix(s.c_str());
}

// snprintf into a fixed buffer, growing it when the result does not fit.
template <typename T>
std::string spf(const std::string& spec, T v) {
    char buf[512];
    int n = std::snprintf(buf, sizeof buf, spec.c_str(), v);
    if (n < 0) return std::string();
    if ((size_t)n < sizeof buf) return std::string(buf, (size_t)n);
    std::vector<char> big((size_t)n + 1);
    std::snprintf(big.data(), big.size(), spec.c_str(), v);
    return std::string(big.data(), (size_t)n);
}

// IGNORECASE comparison folding: ASCII letters only, like gawk's byte-wise
// case folding in the default C locale.
std::string foldCase(const std::string& s) {
    std::string out = s;
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = (char)std::tolower((unsigned char)out[i]);
    return out;
}

bool isValidVarName(const std::string& s) {
    if (s.empty()) return false;
    if (!(std::isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (size_t i = 1; i < s.size(); ++i)
        if (!(std::isalnum((unsigned char)s[i]) || s[i] == '_')) return false;
    return true;
}

// Replacement text for sub/gsub/gensub: `&' is the whole match.  gensub also
// understands `\1'..`\9' group references, and drops the backslash of any
// other escape; sub/gsub leave an unknown escape alone.
std::string expandRepl(const std::string& repl, const std::string& subject, const RegexMatch& m,
                       bool groups) {
    std::string out;
    for (size_t i = 0; i < repl.size(); ++i) {
        char c = repl[i];
        if (c == '&') {
            out += m.group(0, subject);
            continue;
        }
        if (c != '\\' || i + 1 == repl.size()) {
            out.push_back(c);
            continue;
        }
        char n = repl[++i];
        if (n == '&' || n == '\\') {
            out.push_back(n);
            continue;
        }
        if (groups && n >= '0' && n <= '9') {
            int k = n - '0';
            if (m.matched(k)) out += m.group(k, subject);
            continue;
        }
        if (groups)
            out.push_back(n);
        else {
            out.push_back('\\');
            out.push_back(n);
        }
    }
    return out;
}

// ---------------------------------------------------------------- time
// gawk's time functions accept dates far outside the range the C library can
// represent (the CRT stops at the year 3000), so the calendar arithmetic is
// done here by hand, proleptic Gregorian.  Only the offset of the local zone,
// which needs the host's rules, comes from the C library.

long long floorDiv(long long a, long long b) {
    long long q = a / b;
    if (a % b != 0 && ((a < 0) != (b < 0))) --q;
    return q;
}

long long floorMod(long long a, long long b) { return a - floorDiv(a, b) * b; }

// Days since 1970-01-01.  `m' is 1-based; `d' may fall outside the month,
// which normalises it (day 0 is the last day of the previous month).
long long daysFromCivil(long long y, long long m, long long d) {
    y -= (m <= 2) ? 1 : 0;
    const long long era = floorDiv(y, 400);
    const long long yoe = y - era * 400;  // [0, 399]
    const long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

struct CivilDate {
    long long year;
    int month, day;
    int hour, minute, second;
    int wday;  // 0 = Sunday
    int yday;  // 0 = 1 January
};

CivilDate civilFromSeconds(long long secs) {
    const long long days = floorDiv(secs, 86400);
    const long long rem = secs - days * 86400;
    const long long z = days + 719468;
    const long long era = floorDiv(z, 146097);
    const long long doe = z - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = yoe + era * 400;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp = (5 * doy + 2) / 153;
    const long long d = doy - (153 * mp + 2) / 5 + 1;
    const long long m = mp + (mp < 10 ? 3 : -9);
    y += (m <= 2) ? 1 : 0;

    CivilDate c;
    c.year = y;
    c.month = (int)m;
    c.day = (int)d;
    c.hour = (int)(rem / 3600);
    c.minute = (int)(rem / 60 % 60);
    c.second = (int)(rem % 60);
    c.wday = (int)floorMod(days + 4, 7);  // 1970-01-01 was a Thursday
    c.yday = (int)(days - daysFromCivil(y, 1, 1));
    return c;
}

bool localTimeFields(long long t, std::tm& out) {
    std::time_t tt = (std::time_t)t;
#if defined(_WIN32)
    return localtime_s(&out, &tt) == 0;
#else
    return localtime_r(&tt, &out) != nullptr;
#endif
}

// UTC seconds for calendar fields, honouring out-of-range months and days.
long long fieldsToSeconds(long long year, long long month, long long day, long long hour,
                          long long minute, long long second) {
    const long long y = year + floorDiv(month - 1, 12);
    const long long m = floorMod(month - 1, 12) + 1;
    return daysFromCivil(y, m, day) * 86400 + hour * 3600 + minute * 60 + second;
}

long long tmSeconds(const std::tm& tm) {
    return fieldsToSeconds((long long)tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                           tm.tm_min, tm.tm_sec);
}

// A midwinter probe: the zone's standard offset, for dates the C library
// cannot represent (where gawk also falls back to standard time).
long long standardOffsetSeconds() {
    std::tm jan;
    const long long probe = daysFromCivil(2000, 1, 15) * 86400;
    if (!localTimeFields(probe, jan)) return 0;
    return tmSeconds(jan) - probe;
}

// Seconds east of UTC for the local zone at `t'.
long long localOffsetAt(long long t) {
    std::tm lt;
    if (localTimeFields(t, lt)) return tmSeconds(lt) - t;
    return standardOffsetSeconds();
}

// The abbreviation gawk prints for %Z.  Windows names zones in full
// ("Eastern Standard Time"), and the abbreviation is their initials.
std::string zoneAbbreviation(const std::tm& tm) {
#if defined(_WIN32)
    _tzset();
#endif
    char buf[64];
    buf[0] = '\0';
    std::strftime(buf, sizeof buf, "%Z", &tm);
    std::string s(buf);
    if (s.find(' ') == std::string::npos) return s;
    std::string out;
    bool start = true;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == ' ') {
            start = true;
            continue;
        }
        if (start) out.push_back((char)std::toupper((unsigned char)s[i]));
        start = false;
    }
    return out;
}

std::string padNumber(long long v, int width, char fill) {
    std::string s = std::to_string(v);
    if ((int)s.size() >= width) return s;
    return std::string((size_t)(width - (int)s.size()), fill) + s;
}

// ISO 8601 week number, with the week-based year reported through `isoYear'.
int isoWeek(const CivilDate& c, long long& isoYear) {
    const int wd = (c.wday == 0) ? 7 : c.wday;  // Monday = 1
    const long long thursday = daysFromCivil(c.year, c.month, c.day) + (4 - wd);
    isoYear = civilFromSeconds(thursday * 86400).year;
    return (int)((thursday - daysFromCivil(isoYear, 1, 1)) / 7 + 1);
}

const char* const kDayAbbr[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char* const kDayFull[7] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                 "Thursday", "Friday", "Saturday"};
const char* const kMonAbbr[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
const char* const kMonFull[12] = {"January", "February", "March",     "April",
                                  "May",     "June",     "July",      "August",
                                  "September", "October", "November", "December"};

// strftime() in the C locale.  A conversion gawk's strftime() does not know
// makes it produce nothing at all, which is reproduced here.
std::string formatTime(const std::string& fmt, long long t, bool utc) {
    std::tm lt = {};
    const bool haveLt = !utc && localTimeFields(t, lt);
    const long long off = utc ? 0 : (haveLt ? tmSeconds(lt) - t : standardOffsetSeconds());
    const CivilDate c = civilFromSeconds(t + off);
    std::string zone;
    if (utc)
        zone = "GMT";
    else if (haveLt)
        zone = zoneAbbreviation(lt);
    else {
        std::tm jan;
        const long long probe = daysFromCivil(2000, 1, 15) * 86400;
        zone = localTimeFields(probe, jan) ? zoneAbbreviation(jan) : "UTC";
    }

    const int hour12 = (c.hour % 12 == 0) ? 12 : c.hour % 12;
    std::string out;
    for (size_t i = 0; i < fmt.size(); ++i) {
        if (fmt[i] != '%') {
            out.push_back(fmt[i]);
            continue;
        }
        if (++i >= fmt.size()) return std::string();  // a trailing '%'
        if (fmt[i] == 'E' || fmt[i] == 'O') {         // modifiers: the C locale ignores them
            if (++i >= fmt.size()) return std::string();
        }
        switch (fmt[i]) {
            case '%': out.push_back('%'); break;
            case 'a': out += kDayAbbr[c.wday]; break;
            case 'A': out += kDayFull[c.wday]; break;
            case 'b':
            case 'h': out += kMonAbbr[c.month - 1]; break;
            case 'B': out += kMonFull[c.month - 1]; break;
            case 'c': out += formatTime("%a %b %e %H:%M:%S %Y", t, utc); break;
            case 'C': out += padNumber(floorDiv(c.year, 100), 2, '0'); break;
            case 'd': out += padNumber(c.day, 2, '0'); break;
            case 'D': out += formatTime("%m/%d/%y", t, utc); break;
            case 'e': out += padNumber(c.day, 2, ' '); break;
            case 'F': out += formatTime("%Y-%m-%d", t, utc); break;
            case 'g': {
                long long y;
                isoWeek(c, y);
                out += padNumber(floorMod(y, 100), 2, '0');
                break;
            }
            case 'G': {
                long long y;
                isoWeek(c, y);
                out += std::to_string(y);
                break;
            }
            case 'H': out += padNumber(c.hour, 2, '0'); break;
            case 'I': out += padNumber(hour12, 2, '0'); break;
            case 'j': out += padNumber(c.yday + 1, 3, '0'); break;
            case 'k': out += padNumber(c.hour, 2, ' '); break;
            case 'l': out += padNumber(hour12, 2, ' '); break;
            case 'm': out += padNumber(c.month, 2, '0'); break;
            case 'M': out += padNumber(c.minute, 2, '0'); break;
            case 'n': out.push_back('\n'); break;
            case 'p': out += (c.hour < 12) ? "AM" : "PM"; break;
            case 'P': out += (c.hour < 12) ? "am" : "pm"; break;
            case 'r': out += formatTime("%I:%M:%S %p", t, utc); break;
            case 'R': out += formatTime("%H:%M", t, utc); break;
            case 's': out += std::to_string(t); break;
            case 'S': out += padNumber(c.second, 2, '0'); break;
            case 't': out.push_back('\t'); break;
            case 'T': out += formatTime("%H:%M:%S", t, utc); break;
            case 'u': out += padNumber(c.wday == 0 ? 7 : c.wday, 1, '0'); break;
            case 'U': out += padNumber((c.yday + 7 - c.wday) / 7, 2, '0'); break;
            case 'V': {
                long long y;
                out += padNumber(isoWeek(c, y), 2, '0');
                break;
            }
            case 'w': out += padNumber(c.wday, 1, '0'); break;
            case 'W': out += padNumber((c.yday + 7 - (c.wday + 6) % 7) / 7, 2, '0'); break;
            case 'x': out += formatTime("%m/%d/%y", t, utc); break;
            case 'X': out += formatTime("%H:%M:%S", t, utc); break;
            case 'y': out += padNumber(floorMod(c.year, 100), 2, '0'); break;
            case 'Y': out += std::to_string(c.year); break;
            case 'z': {
                const long long a = (off < 0) ? -off : off;
                out.push_back(off < 0 ? '-' : '+');
                out += padNumber(a / 3600, 2, '0');
                out += padNumber(a / 60 % 60, 2, '0');
                break;
            }
            case 'Z': out += zone; break;
            default: return std::string();
        }
    }
    return out;
}

// mktime()'s datespec is six or seven integers: "YYYY MM DD HH MM SS [DST]".
// A datespec that does not start with six numbers gives -1, as in gawk.
double mktimeFromSpec(const std::string& spec, bool utc) {
    long long f[7] = {0, 0, 0, 0, 0, 0, 0};
    int got = 0;
    const char* p = spec.c_str();
    while (got < 7) {
        while (*p && std::isspace((unsigned char)*p)) ++p;
        if (!*p) break;
        char* end = nullptr;
        f[got] = std::strtoll(p, &end, 10);
        if (end == p) break;
        ++got;
        p = end;
    }
    if (got < 6) return -1.0;

    const long long naive = fieldsToSeconds(f[0], f[1], f[2], f[3], f[4], f[5]);
    if (utc) return (double)naive;

    // Local time: the offset that applies at the resulting instant settles it.
    long long t = naive - localOffsetAt(naive);
    const long long settled = naive - localOffsetAt(t);
    if (settled != t) t = settled;

    if (got > 6) {  // an explicit DST flag chooses which offset to apply
        const long long halfYear = 86400LL * 183;
        long long lo = localOffsetAt(naive);
        long long hi = lo;
        const long long around[2] = {localOffsetAt(naive - halfYear),
                                     localOffsetAt(naive + halfYear)};
        for (int i = 0; i < 2; ++i) {
            lo = std::min(lo, around[i]);
            hi = std::max(hi, around[i]);
        }
        t = naive - (f[6] != 0 ? hi : lo);
    }
    return (double)t;
}

}  // namespace

Value caseValue(const Expr* e) {
    if (e->kind == ExprKind::Unary) {
        double d = e->kids[0]->num;
        return Value::Num(e->op == T_MINUS ? -d : d);
    }
    if (e->kind == ExprKind::Number) return Value::Num(e->num);
    return Value::Str(e->str);
}

namespace {

// Stores a scalar in `arr[key]', creating the element when it is missing.
void setElem(std::map<std::string, std::shared_ptr<Cell> >& arr, const std::string& key,
             const Value& v) {
    std::shared_ptr<Cell>& slot = arr[key];
    if (!slot) slot.reset(new Cell());
    slot->val = v;
    slot->isScalar = true;
    slot->fresh = false;
}

// A value that carries nothing at all: an uninitialised variable's value.
bool isNullValue(const Value& v) {
    return v.hasNum && v.hasStr && v.str.empty() && v.num == 0.0;
}

// The name typeof() gives a scalar value.
std::string typeName(const Value& v) {
    if (v.hasNum && v.hasStr)
        return (v.str.empty() && v.num == 0.0) ? std::string("unassigned") : std::string("strnum");
    return v.hasNum ? std::string("number") : std::string("string");
}

// gawk's asort() gives its destination its own copy of every subarray, so
// writing through either array afterwards leaves the other one alone.
std::shared_ptr<Cell> cloneCell(const Cell* src) {
    std::shared_ptr<Cell> c(new Cell());
    if (src->isArray) {
        c->isArray = true;
        c->fresh = false;
        for (std::map<std::string, std::shared_ptr<Cell> >::const_iterator it = src->arr.begin();
             it != src->arr.end(); ++it)
            c->arr[it->first] = cloneCell(it->second.get());
    } else {
        c->val = src->val;
        c->isScalar = src->isScalar;
        c->fresh = src->fresh;
    }
    return c;
}

}  // namespace

// ================================================================== lifetime

Interp::Interp() : rng_(1u) {}

void Interp::initVars(const std::vector<std::string>& operands) {
    // The interpreter's own handles on built-in variables come first: setting
    // the defaults below already uses some of them (FPAT compiles a regex,
    // which reads IGNORECASE).
    convfmt_ = cellFor("CONVFMT");
    ofmt_ = cellFor("OFMT");
    subsep_ = cellFor("SUBSEP");
    ignorecase_ = cellFor("IGNORECASE");
    ofs_ = cellFor("OFS");
    ors_ = cellFor("ORS");
    rs_ = cellFor("RS");
    rt_ = cellFor("RT");
    nr_ = cellFor("NR");
    fnr_ = cellFor("FNR");

    setVar("FS", Value::Str(" "));
    setVar("OFS", Value::Str(" "));
    setVar("ORS", Value::Str("\n"));
    setVar("RS", Value::Str("\n"));
    setVar("SUBSEP", Value::Str(std::string(1, '\034')));
    setVar("CONVFMT", Value::Str("%.6g"));
    setVar("OFMT", Value::Str("%.6g"));
    setVar("FILENAME", Value::Str(""));
    setVar("NR", Value::Num(0.0));
    setVar("FNR", Value::Num(0.0));
    setVar("RSTART", Value::Num(0.0));
    setVar("RLENGTH", Value::Num(-1.0));
    setVar("IGNORECASE", Value::Num(0.0));
    setVar("ARGIND", Value::Num(0.0));
    setVar("RT", Value::Str(""));
    setVar("ERRNO", Value::Str(""));
    setVar("FPAT", Value::Str("[^[:space:]]+"));
    setVar("FIELDWIDTHS", Value::Str(""));
    // Installing those defaults must not choose how records are split; only
    // an assignment made by the program (or with -v) does that.
    fieldMode_ = FieldSplit::FS;


    Cell* argv = cellFor("ARGV");
    argv->isArray = true;
    argv->arr.clear();
    setElem(argv->arr, "0", Value::Str(argv0_));
    // Command-line text is user input, so it is strnum like a field: ARGV[1]
    // holding "10" compares numerically with 9.
    for (size_t i = 0; i < operands.size(); ++i)
        setElem(argv->arr, std::to_string(i + 1), Value::StrNum(operands[i]));
    setVar("ARGC", Value::Num((double)(operands.size() + 1)));

    Cell* env = cellFor("ENVIRON");
    env->isArray = true;
    env->arr.clear();
    std::vector<std::string> es = environmentStrings();
    for (size_t i = 0; i < es.size(); ++i) {
        size_t eq = es[i].find('=');
        if (eq == std::string::npos) continue;
        setElem(env->arr, es[i].substr(0, eq), Value::StrNum(es[i].substr(eq + 1)));
    }
}

Cell* Interp::cellFor(const std::string& name) {
    for (size_t i = 0; i < frameNames_.size(); ++i)
        if (frameNames_[i] == name) return frame_[i].get();
    std::map<std::string, CellPtr>::iterator it = globals_.find(name);
    if (it == globals_.end()) {
        CellPtr c(new Cell());
        Cell* raw = c.get();
        globals_[name] = std::move(c);
        return raw;
    }
    return it->second.get();
}

Cell* Interp::arrayFor(const std::string& name) {
    Cell* c = cellFor(name);
    if (c->isScalar) throw AwkError{"attempt to use scalar `" + name + "' as an array"};
    c->isArray = true;
    return c;
}

Cell* Interp::findCell(const std::string& name) {
    for (size_t i = 0; i < frameNames_.size(); ++i)
        if (frameNames_[i] == name) return frame_[i].get();
    std::map<std::string, CellPtr>::iterator it = globals_.find(name);
    return it == globals_.end() ? static_cast<Cell*>(nullptr) : it->second.get();
}

// The cell a Var expression names: its function's parameter slot, or the
// global (looked up once and then cached in the expression).
const CellPtr& Interp::varCell(Expr* e) {
    if (e->slot >= 0) return frame_[(size_t)e->slot];
    if (!e->global) {
        CellPtr& g = globals_[e->str];
        if (!g) g.reset(new Cell());
        e->global = g;
    }
    return e->global;
}

// Renders `a["1"][2]' the way gawk names an element in a diagnostic.
std::string Interp::cellLabel(Expr* e) {
    if (!e) return std::string();
    if (e->kind == ExprKind::Var) return e->str;
    if (e->kind != ExprKind::Index) return "?";
    std::string s = cellLabel(e->kids[0].get()) + "[";
    for (size_t i = 1; i < e->kids.size(); ++i) {
        if (i > 1) s += ", ";
        s += "\"" + toStr(eval(e->kids[i].get())) + "\"";
    }
    return s + "]";
}

// Resolves a variable name or a chain of subscripts to the cell it denotes,
// creating the sub-arrays on the way.  `makeArrays' marks the fresh cells the
// chain runs through as arrays; `delete a[i][j]' leaves a[i] alone, as gawk
// does.  Every step holds the cell by shared_ptr: evaluating a subscript can
// run a user function that deletes the array being walked.
CellPtr Interp::cellOf(Expr* e, bool makeArrays) {
    if (!e) throw AwkError{"expected an array"};
    if (e->kind == ExprKind::Var) {
        const CellPtr& c = varCell(e);
        if (c->isScalar) throw AwkError{"attempt to use scalar `" + e->str + "' as an array"};
        c->isArray = true;
        return c;
    }
    if (e->kind != ExprKind::Index) throw AwkError{"attempt to use a scalar value as array"};
    CellPtr base = cellOf(e->kids[0].get(), makeArrays);
    const std::string key = joinKey(e->kids, 1);
    if (base->isScalar)
        throw AwkError{"attempt to use scalar `" + cellLabel(e->kids[0].get()) + "' as an array"};
    if (makeArrays) base->isArray = true;
    CellPtr& slot = base->arr[key];
    if (!slot) slot.reset(new Cell());
    return slot;
}

// Same, but never creating anything: what isarray()/typeof() inspect.
CellPtr Interp::peekCell(Expr* e) {
    if (!e) return CellPtr();
    if (e->kind == ExprKind::Var) {
        if (e->slot >= 0) return frame_[(size_t)e->slot];
        std::map<std::string, CellPtr>::iterator it = globals_.find(e->str);
        return it == globals_.end() ? CellPtr() : it->second;
    }
    if (e->kind != ExprKind::Index) return CellPtr();
    CellPtr base = peekCell(e->kids[0].get());
    if (!base || !base->isArray) return CellPtr();
    const std::string key = joinKey(e->kids, 1);
    std::map<std::string, CellPtr>::iterator it = base->arr.find(key);
    return it == base->arr.end() ? CellPtr() : it->second;
}

// The array a `delete a[i][j]' subscript list is taken from.  The name at the
// root becomes an array, but a sub-array that does not exist stays absent
// instead of springing into being.
CellPtr Interp::deleteBase(Expr* e) {
    if (!e) return CellPtr();
    if (e->kind == ExprKind::Var) return cellOf(e, true);
    if (e->kind != ExprKind::Index) return CellPtr();
    CellPtr up = deleteBase(e->kids[0].get());
    if (!up) return CellPtr();
    const std::string key = joinKey(e->kids, 1);
    if (up->isScalar)
        throw AwkError{"attempt to use scalar `" + cellLabel(e->kids[0].get()) + "' as an array"};
    std::map<std::string, CellPtr>::iterator it = up->arr.find(key);
    return it == up->arr.end() ? CellPtr() : it->second;
}

Value Interp::readCell(Cell* c, Expr* where) {
    if (c->isArray)
        throw AwkError{"attempt to use array `" + cellLabel(where) + "' in a scalar context"};
    c->isScalar = true;
    c->fresh = false;
    return c->val;
}

void Interp::writeCell(Cell* c, const Value& v, Expr* where) {
    if (c->isArray)
        throw AwkError{"attempt to use array `" + cellLabel(where) + "' in a scalar context"};
    c->isScalar = true;
    c->fresh = false;
    c->val = v;
}

std::string Interp::subsep() {
    const Value& v = subsep_->val;
    return v.hasStr ? v.str : numToStr(v.num, "%.6g");
}

std::string Interp::joinKey(const std::vector<ExprPtr>& kids, size_t from) {
    if (kids.size() == from + 1) return toStr(eval(kids[from].get()));  // the usual case
    const std::string sub = subsep();
    std::string key;
    for (size_t i = from; i < kids.size(); ++i) {
        if (i > from) key += sub;
        key += toStr(eval(kids[i].get()));
    }
    return key;
}

Value Interp::getVar(const std::string& name) {
    if (name == "NF") {
        ensureFields();
        return Value::Num((double)fields_.size());
    }
    Cell* c = cellFor(name);
    if (c->isArray) throw AwkError{"attempt to use array `" + name + "' in a scalar context"};
    c->isScalar = true;
    c->fresh = false;
    return c->val;
}

void Interp::setVar(const std::string& name, const Value& v) {
    if (name == "NF") {
        ensureFields();
        double d = toNum(v);
        if (std::isnan(d) || d < 0) throw AwkError{"NF set to negative value"};
        if (d > (double)INT_MAX) throw AwkError{"NF set to a value too large"};
        fields_.resize((size_t)d);
        rebuildRecord();
        return;
    }
    Cell* c = cellFor(name);
    if (c->isArray) throw AwkError{"attempt to use array `" + name + "' in a scalar context"};
    c->isScalar = true;
    c->fresh = false;
    c->val = v;

    // The last of FS, FPAT and FIELDWIDTHS assigned wins.  gawk checks the
    // new value right away, so a bad one fails even before any input.
    if (name == "FS") {
        fieldMode_ = FieldSplit::FS;
    } else if (name == "FPAT") {
        fieldMode_ = FieldSplit::Fpat;
        compileRegex(toStr(v));
    } else if (name == "FIELDWIDTHS") {
        fieldMode_ = FieldSplit::Widths;
        fieldWidths_ = parseFieldWidths(toStr(v));
    }
}

// A field number from a value: an error for a negative or absurd one rather
// than undefined behaviour in the conversion to int.
int Interp::fieldIndex(const Value& v) {
    const double d = toNum(v);
    if (std::isnan(d) || d < 0 || d > (double)INT_MAX)
        throw AwkError{"attempt to access field " + numToStr(std::trunc(d), "%.6g")};
    return (int)d;
}

// Resolves an assignment target once, so its subscripts or field number are
// evaluated exactly once even when it is both read and written (`+=', `++',
// sub() and gsub()).
Interp::LRef Interp::resolveLvalue(Expr* lv) {
    LRef r;
    r.expr = lv;
    if (!lv) throw AwkError{"missing assignment target"};
    switch (lv->kind) {
        case ExprKind::Var:
            if (lv->special) {
                r.kind = 0;
            } else {
                r.kind = 1;
                r.cell = varCell(lv);
            }
            return r;
        case ExprKind::Index:
            r.kind = 1;
            r.cell = cellOf(lv, true);
            return r;
        case ExprKind::Field:
            r.kind = 2;
            r.field = fieldIndex(eval(lv->kids[0].get()));
            return r;
        default:
            throw AwkError{"assignment to a non-lvalue"};
    }
}

Value Interp::readRef(const LRef& r) {
    if (r.kind == 0) return getVar(r.expr->str);
    if (r.kind == 1) return readCell(r.cell.get(), r.expr);
    return getField(r.field);
}

void Interp::writeRef(const LRef& r, const Value& v) {
    if (r.kind == 0)
        setVar(r.expr->str, v);
    else if (r.kind == 1)
        writeCell(r.cell.get(), v, r.expr);
    else
        setField(r.field, v);
}

// ================================================================== fields

void Interp::ensureFields() {
    if (fieldsValid_) return;
    fields_.clear();
    std::vector<std::string> parts;
    switch (split_.mode) {
        case FieldSplit::Fpat: parts = splitFpat(record_, split_.value); break;
        case FieldSplit::Widths: parts = splitWidths(record_, split_.widths); break;
        case FieldSplit::FS:
            parts = splitString(record_, split_.value, nullptr, split_.paragraph);
            break;
    }
    for (size_t i = 0; i < parts.size(); ++i) fields_.push_back(Value::StrNum(parts[i]));
    fieldsValid_ = true;
}

void Interp::setRecord(const std::string& s) {
    record_ = s;
    recordSet_ = true;
    fieldsValid_ = false;
    // Freeze how this record splits, so changing FS/FPAT/FIELDWIDTHS later
    // only affects the next record (or a new assignment to $0).
    split_.mode = fieldMode_;
    split_.widths = fieldWidths_;
    if (fieldMode_ != FieldSplit::Widths)
        split_.value = toStr(getVar(fieldMode_ == FieldSplit::FS ? "FS" : "FPAT"));
    // With RS = "" (paragraph mode) newline always separates fields as well,
    // whatever single-character FS is in use (POSIX).
    const Value& rs = rs_->val;
    split_.paragraph = rs.hasStr && rs.str.empty();
}

Value Interp::getField(int i) {
    if (i == 0) return recordSet_ ? Value::StrNum(record_) : Value::Uninit();
    if (i < 0) throw AwkError{"attempt to access field " + std::to_string(i)};
    ensureFields();
    if ((size_t)i <= fields_.size()) return fields_[(size_t)i - 1];
    return Value::Uninit();
}

void Interp::setField(int i, const Value& v) {
    if (i == 0) {
        setRecord(toStr(v));
        return;
    }
    if (i < 0) throw AwkError{"attempt to assign to field " + std::to_string(i)};
    ensureFields();
    while ((int)fields_.size() < i) fields_.push_back(Value::Uninit());
    fields_[(size_t)i - 1] = v;
    rebuildRecord();
}

void Interp::rebuildRecord() {
    const std::string ofs = toStr(ofs_->val);
    recordSet_ = true;  // assigning a field (or NF) gives $0 a value
    record_.clear();
    for (size_t i = 0; i < fields_.size(); ++i) {
        if (i) record_ += ofs;
        record_ += toStr(fields_[i]);
    }
}

// ================================================================== conversions

// CONVFMT and OFMT are read straight from their cells.  A value that is not a
// string (a program that assigns CONVFMT = 5) falls back to the default
// instead of recursing forever through toStr().
std::string Interp::toStr(const Value& v) {
    if (v.hasStr) return v.str;
    const Value& f = convfmt_->val;
    // A numeric CONVFMT/OFMT is used as its string form (CONVFMT = 5 makes
    // every conversion "5", as in gawk); %.6g turns it into one without
    // recursing through this function.
    return numToStr(v.num, f.hasStr ? f.str : numToStr(f.num, "%.6g"));
}

std::string Interp::outStr(const Value& v) {
    if (v.hasStr) return v.str;
    const Value& f = ofmt_->val;
    // A numeric CONVFMT/OFMT is used as its string form (CONVFMT = 5 makes
    // every conversion "5", as in gawk); %.6g turns it into one without
    // recursing through this function.
    return numToStr(v.num, f.hasStr ? f.str : numToStr(f.num, "%.6g"));
}

double Interp::toNum(const Value& v) {
    if (v.hasNum) return v.num;
    return decimalPrefix(v.str.c_str());
}

bool Interp::truth(const Value& v) {
    if (v.hasStr && !v.hasNum) return !v.str.empty();
    return v.num != 0.0;
}

bool Interp::ignoreCase() {
    return truth(ignorecase_->val);
}

int Interp::compare(const Value& a, const Value& b) {
    if (a.hasNum && b.hasNum) {
        if (a.num < b.num) return -1;
        if (a.num > b.num) return 1;
        return 0;
    }
    // String comparison honours IGNORECASE; numeric comparison above does not.
    // Array subscripts are deliberately left unfolded, as in gawk.
    std::string x = toStr(a), y = toStr(b);
    if (ignoreCase()) {
        x = foldCase(x);
        y = foldCase(y);
    }
    int c = x.compare(y);
    return c < 0 ? -1 : (c > 0 ? 1 : 0);
}

// ================================================================== regexps

std::shared_ptr<const Regex> Interp::compileRegex(const std::string& pat) {
    bool icase = ignoreCase();
    std::pair<bool, std::string> key(icase, pat);
    std::map<std::pair<bool, std::string>, std::shared_ptr<const Regex> >::iterator it =
        regexCache_.find(key);
    if (it != regexCache_.end()) return it->second;
    // Callers hold a shared_ptr, so emptying the cache never frees a regex
    // that is still in use.
    if (regexCache_.size() >= 500) regexCache_.clear();
    try {
        std::shared_ptr<const Regex> re(new Regex(pat, icase));
        regexCache_[key] = re;
        return re;
    } catch (const std::runtime_error& e) {
        throw AwkError{std::string("invalid regexp: ") + e.what() + ": /" + pat + "/"};
    }
}

bool Interp::regexTest(const std::string& pat, const std::string& s) {
    RegexMatch m;
    return compileRegex(pat)->search(s, 0, m);
}

std::string Interp::regexArgValue(Expr* e) {
    if (e && e->kind == ExprKind::Regex) return e->str;
    return toStr(eval(e));
}

std::vector<std::string> Interp::splitString(const std::string& s, const std::string& fs,
                                             std::vector<std::pair<long, std::string> >* seps,
                                             bool nlSep) {
    std::vector<std::string> out;
    if (seps) seps->clear();
    if (s.empty()) return out;

    if (fs == " ") {  // default: runs of blanks, leading/trailing ignored
        size_t i = 0, n = s.size();
        auto blank = [&](size_t k) {
            return s[k] == ' ' || s[k] == '\t' || s[k] == '\n' || s[k] == '\r';
        };
        size_t lead = 0;
        while (lead < n && blank(lead)) ++lead;
        if (seps && lead > 0) seps->push_back(std::make_pair(0L, s.substr(0, lead)));
        i = lead;
        while (i < n) {
            size_t st = i;
            while (i < n && !blank(i)) ++i;
            out.push_back(s.substr(st, i - st));
            size_t gap = i;
            while (i < n && blank(i)) ++i;
            if (seps && i > gap) seps->push_back(std::make_pair((long)out.size(), s.substr(gap, i - gap)));
        }
        return out;
    }

    if (fs.size() == 1) {  // literal single character
        const char c = fs[0];
        size_t st = 0;
        for (size_t i = 0;; ++i) {
            if (i == s.size()) {
                out.push_back(s.substr(st));
                break;
            }
            if (s[i] == c || (nlSep && s[i] == '\n')) {
                out.push_back(s.substr(st, i - st));
                if (seps) seps->push_back(std::make_pair((long)out.size(), std::string(1, s[i])));
                st = i + 1;
            }
        }
        return out;
    }

    if (fs.empty()) {  // FS = "" splits into characters
        for (size_t i = 0; i < s.size(); ++i) out.push_back(std::string(1, s[i]));
        return out;
    }

    std::shared_ptr<const Regex> re = compileRegex(fs);
    size_t st = 0;
    for (;;) {
        RegexMatch m;
        if (!re->search(s, st, m) || m.end == m.begin) {
            out.push_back(s.substr(st));
            break;
        }
        out.push_back(s.substr(st, m.begin - st));
        if (seps) seps->push_back(std::make_pair((long)out.size(), s.substr(m.begin, m.end - m.begin)));
        st = m.end;
    }
    return out;
}

// FPAT: every match of the pattern is a field.  A match that matches nothing
// at the current position is retried one character further on (but the first
// field may be empty), which is exactly gawk's loop in fpat_parse_field().
// patsplit() asks for the text between the fields as well: seps[0] is what
// precedes the first field, seps[i] what lies between fields i and i+1, and
// seps[n] what follows the last one (gawk always has n+1 of them, except for
// an empty input string, which has no fields and no separators at all).
std::vector<std::string> Interp::splitFpat(const std::string& s, const std::string& pat,
                                           std::vector<std::string>* seps) {
    std::vector<std::string> out;
    if (seps) seps->clear();
    if (s.empty()) return out;
    std::shared_ptr<const Regex> re = compileRegex(pat);
    const size_t end = s.size();
    size_t scan = 0;
    size_t lastEnd = 0;
    while (scan < end) {
        RegexMatch m;
        bool found = re->search(s, scan, m);
        if (found && m.begin == scan && m.end == m.begin && !out.empty()) {
            ++scan;  // an empty match here would stall: retry one char on
            found = re->search(s, scan, m);
        }
        if (!found) break;
        if (seps) seps->push_back(s.substr(lastEnd, m.begin - lastEnd));
        out.push_back(s.substr(m.begin, m.end - m.begin));
        lastEnd = m.end;
        scan = m.end;
    }
    if (seps) seps->push_back(s.substr(lastEnd));
    return out;
}

std::vector<std::string> Interp::splitWidths(const std::string& s, const std::vector<FieldWidth>& fw) {
    std::vector<std::string> out;
    const size_t end = s.size();
    size_t pos = 0;
    for (size_t i = 0; i < fw.size() && pos < end; ++i) {
        if (fw[i].skip > 0) pos = std::min(end, pos + (size_t)fw[i].skip);
        size_t len = (fw[i].len < 0) ? end - pos : std::min(end - pos, (size_t)fw[i].len);
        out.push_back(s.substr(pos, len));
        pos += len;
    }
    return out;
}

int Interp::replaceMatches(const Regex& re, const std::string& s, long long which,
                           const std::function<std::string(const RegexMatch&)>& repl,
                           std::string& out) {
    out.clear();
    size_t pos = 0;
    long long seen = 0;
    int done = 0;
    bool prevNonEmpty = false;
    while (pos <= s.size()) {
        RegexMatch m;
        if (!re.search(s, pos, m, true)) break;
        if (m.end == m.begin && prevNonEmpty && m.begin == pos) {
            // gawk allows no empty match where the previous one ended.
            if (pos >= s.size()) break;
            out.push_back(s[pos]);
            ++pos;
            prevNonEmpty = false;
            continue;
        }
        ++seen;
        prevNonEmpty = m.end > m.begin;
        bool use = (which == 0 || seen == which);
        out.append(s, pos, (use ? m.begin : m.end) - pos);
        if (use) {
            out += repl(m);
            ++done;
        }
        pos = m.end;
        if (use && which != 0) break;
        if (m.end == m.begin) {  // empty match: keep one character and carry on
            if (pos < s.size()) {
                out.push_back(s[pos]);
                ++pos;
            } else {
                break;
            }
        }
    }
    if (pos < s.size()) out.append(s, pos, std::string::npos);
    return done;
}

int Interp::doSub(const std::string& pat, const std::string& repl, std::string& target,
                  bool global) {
    std::string out;
    std::shared_ptr<const Regex> re = compileRegex(pat);
    int count = replaceMatches(*re, target, global ? 0 : 1,
                               [&](const RegexMatch& m) { return expandRepl(repl, target, m, false); },
                               out);
    target = out;
    return count;
}

// ================================================================== eval

Value Interp::eval(Expr* e) {
    if (!e) return Value::Uninit();
    stackCheck();
    switch (e->kind) {
        case ExprKind::Number:
            return Value::Num(e->num);

        case ExprKind::String:
            return Value::Str(e->str);

        case ExprKind::Regex:
            return Value::Num(regexTest(e->str, getRecord()) ? 1.0 : 0.0);

        case ExprKind::Var:
            if (e->special) return getVar(e->str);
            return readCell(varCell(e).get(), e);

        case ExprKind::Field:
            return getField(fieldIndex(eval(e->kids[0].get())));

        case ExprKind::Index: {
            // Merely mentioning an element brings it into existence, as in awk.
            CellPtr c = cellOf(e, true);
            return readCell(c.get(), e);
        }

        case ExprKind::In: {
            CellPtr c = cellOf(e->arrBase.get(), true);
            if (c->isScalar) throw AwkError{"attempt to use a scalar value as array"};
            c->isArray = true;  // `2 in a[1]' makes a[1] an array, as gawk does
            std::string key = joinKey(e->kids, 0);
            return Value::Num(c->arr.count(key) ? 1.0 : 0.0);
        }

        case ExprKind::Tuple:
            throw AwkError{"unexpected group in expression"};

        case ExprKind::Call:
            return callFunction(e->str, e->kids);

        case ExprKind::Unary: {
            Value v = eval(e->kids[0].get());
            if (e->op == T_NOT) return Value::Num(truth(v) ? 0.0 : 1.0);
            if (e->op == T_MINUS) return Value::Num(-toNum(v));
            return Value::Num(toNum(v));
        }

        case ExprKind::Concat: {
            // Sequence the two sides: the order of `+` operands is unspecified,
            // and gawk evaluates left to right (visible when one side has a
            // side effect such as creating an array element).
            std::string left = toStr(eval(e->kids[0].get()));
            std::string right = toStr(eval(e->kids[1].get()));
            return Value::Str(left + right);
        }

        case ExprKind::Ternary:
            return truth(eval(e->kids[0].get())) ? eval(e->kids[1].get()) : eval(e->kids[2].get());

        case ExprKind::Assign: {
            Value v = eval(e->kids[1].get());
            if (e->op == T_ASSIGN) {
                assign(e->kids[0].get(), v);
                return v;
            }
            // Compound assignment: resolve the target once, so `a[i++] += 1'
            // increments i once and updates the element it read.
            LRef ref = resolveLvalue(e->kids[0].get());
            double a = toNum(readRef(ref));
            double b = toNum(v);
            switch (e->op) {
                case T_ADD_ASSIGN: v = Value::Num(a + b); break;
                case T_SUB_ASSIGN: v = Value::Num(a - b); break;
                case T_MUL_ASSIGN: v = Value::Num(a * b); break;
                case T_DIV_ASSIGN:
                    if (b == 0.0) throw AwkError{"division by zero in `/='"};
                    v = Value::Num(a / b);
                    break;
                case T_MOD_ASSIGN:
                    if (b == 0.0) throw AwkError{"division by zero in `%='"};
                    v = Value::Num(std::fmod(a, b));
                    break;
                case T_POW_ASSIGN: v = Value::Num(std::pow(a, b)); break;
                default: break;
            }
            writeRef(ref, v);
            return v;
        }

        case ExprKind::PreIncr:
        case ExprKind::PostIncr: {
            LRef ref = resolveLvalue(e->kids[0].get());
            const double d = toNum(readRef(ref));
            const Value nv = Value::Num(d + ((e->op == T_INCR) ? 1.0 : -1.0));
            writeRef(ref, nv);
            return e->kind == ExprKind::PreIncr ? nv : Value::Num(d);
        }

        case ExprKind::Getline:
            return doGetline(e);

        case ExprKind::Binary: {
            Tok op = e->op;
            if (op == T_AND) {
                if (!truth(eval(e->kids[0].get()))) return Value::Num(0.0);
                return Value::Num(truth(eval(e->kids[1].get())) ? 1.0 : 0.0);
            }
            if (op == T_OR) {
                if (truth(eval(e->kids[0].get()))) return Value::Num(1.0);
                return Value::Num(truth(eval(e->kids[1].get())) ? 1.0 : 0.0);
            }
            if (op == T_MATCH || op == T_NOMATCH) {
                Value l = eval(e->kids[0].get());
                std::string pat = regexArgValue(e->kids[1].get());
                bool m = regexTest(pat, toStr(l));
                return Value::Num((op == T_MATCH ? m : !m) ? 1.0 : 0.0);
            }
            Value l = eval(e->kids[0].get());
            Value r = eval(e->kids[1].get());
            switch (op) {
                case T_PLUS: return Value::Num(toNum(l) + toNum(r));
                case T_MINUS: return Value::Num(toNum(l) - toNum(r));
                case T_STAR: return Value::Num(toNum(l) * toNum(r));
                case T_SLASH: {
                    double d = toNum(r);
                    if (d == 0.0) throw AwkError{"division by zero"};
                    return Value::Num(toNum(l) / d);
                }
                case T_PERCENT: {
                    double d = toNum(r);
                    if (d == 0.0) throw AwkError{"division by zero in `%'"};
                    return Value::Num(std::fmod(toNum(l), d));
                }
                case T_CARET: return Value::Num(std::pow(toNum(l), toNum(r)));
                case T_LT: return Value::Num(compare(l, r) < 0 ? 1.0 : 0.0);
                case T_LE: return Value::Num(compare(l, r) <= 0 ? 1.0 : 0.0);
                case T_GT: return Value::Num(compare(l, r) > 0 ? 1.0 : 0.0);
                case T_GE: return Value::Num(compare(l, r) >= 0 ? 1.0 : 0.0);
                case T_EQ: return Value::Num(compare(l, r) == 0 ? 1.0 : 0.0);
                case T_NE: return Value::Num(compare(l, r) != 0 ? 1.0 : 0.0);
                default: break;
            }
            throw AwkError{"bad operator in expression"};
        }
    }
    throw AwkError{"bad expression"};
}

void Interp::assign(Expr* lv, const Value& v) {
    if (!lv) throw AwkError{"missing assignment target"};
    switch (lv->kind) {
        case ExprKind::Var:
            if (lv->special)
                setVar(lv->str, v);
            else
                writeCell(varCell(lv).get(), v, lv);
            return;
        case ExprKind::Field:
            setField(fieldIndex(eval(lv->kids[0].get())), v);
            return;
        case ExprKind::Index: {
            CellPtr c = cellOf(lv, true);
            writeCell(c.get(), v, lv);
            return;
        }
        default:
            throw AwkError{"assignment to a non-lvalue"};
    }
}

// ================================================================== statements

// Statements report how control leaves them instead of throwing: break,
// continue, next, nextfile, return and exit come back as a Ctl value that the
// enclosing loop, function or rule acts on.  This keeps `return' and `next'
// as cheap as any other statement.
Ctl Interp::exec(Stmt* s) {
    if (!s) return Ctl::Normal;
    stackCheck();
    if (s->line > 0) curLine_ = s->line;
    switch (s->kind) {
        case StmtKind::Block:
            for (size_t i = 0; i < s->kids.size(); ++i) {
                Ctl c = exec(s->kids[i].get());
                if (c != Ctl::Normal) return c;
            }
            return Ctl::Normal;

        case StmtKind::ExprStmt:
            eval(s->exprs[0].get());
            return Ctl::Normal;

        case StmtKind::Print:
            execPrint(s);
            return Ctl::Normal;

        case StmtKind::Printf:
            execPrintf(s);
            return Ctl::Normal;

        case StmtKind::If:
            if (truth(eval(s->exprs[0].get()))) return exec(s->kids[0].get());
            if (s->kids.size() > 1) return exec(s->kids[1].get());
            return Ctl::Normal;

        // Loops point messages back at themselves before each test and
        // increment: the body has moved the current line on.
        case StmtKind::While:
            while ((curLine_ = s->line, truth(eval(s->exprs[0].get())))) {
                Ctl c = exec(s->kids[0].get());
                if (c == Ctl::Break) break;
                if (c != Ctl::Normal && c != Ctl::Continue) return c;
            }
            return Ctl::Normal;

        case StmtKind::DoWhile:
            for (;;) {
                Ctl c = exec(s->kids[0].get());
                if (c == Ctl::Break) break;
                if (c != Ctl::Normal && c != Ctl::Continue) return c;
                curLine_ = s->line;
                if (!truth(eval(s->exprs[0].get()))) break;
            }
            return Ctl::Normal;

        case StmtKind::For:
            if (s->exprs[0]) eval(s->exprs[0].get());
            for (;;) {
                curLine_ = s->line;
                if (s->exprs[1] && !truth(eval(s->exprs[1].get()))) break;
                Ctl c = exec(s->kids[0].get());
                if (c == Ctl::Break) break;
                if (c != Ctl::Normal && c != Ctl::Continue) return c;
                curLine_ = s->line;
                if (s->exprs[2]) eval(s->exprs[2].get());
            }
            return Ctl::Normal;

        case StmtKind::ForIn: {
            // Holding the array by shared_ptr lets the body delete whatever
            // contains it (or the array itself) without pulling it out from
            // under the loop.
            CellPtr arr = cellOf(s->arrExpr.get(), true);
            if (arr->isScalar) throw AwkError{"attempt to use a scalar value as array"};
            arr->isArray = true;  // iterating a fresh cell makes it an array
            std::vector<std::string> keys;
            keys.reserve(arr->arr.size());
            for (std::map<std::string, CellPtr>::iterator it = arr->arr.begin();
                 it != arr->arr.end(); ++it)
                keys.push_back(it->first);
            for (size_t i = 0; i < keys.size(); ++i) {
                if (!arr->arr.count(keys[i])) continue;  // deleted by the body
                assign(s->exprs[0].get(), Value::Str(keys[i]));
                Ctl c = exec(s->kids[0].get());
                if (c == Ctl::Break) break;
                if (c != Ctl::Normal && c != Ctl::Continue) return c;
            }
            return Ctl::Normal;
        }

        case StmtKind::Break:
            return Ctl::Break;

        case StmtKind::Continue:
            return Ctl::Continue;

        case StmtKind::Next:
            return Ctl::Next;

        case StmtKind::NextFile:
            return Ctl::NextFile;

        case StmtKind::Exit:
            // A bare `exit' keeps the status an earlier `exit n' set.
            if (!s->exprs.empty()) exitCode_ = (int)toNum(eval(s->exprs[0].get()));
            return Ctl::Exit;

        case StmtKind::Return:
            retVal_ = s->exprs.empty() ? Value::Uninit() : eval(s->exprs[0].get());
            return Ctl::Return;

        case StmtKind::DeleteAll: {
            CellPtr c = cellOf(s->arrExpr.get(), true);
            c->arr.clear();
            return Ctl::Normal;
        }

        case StmtKind::Delete: {
            Expr* t = s->arrExpr.get();
            if (!t || t->kind != ExprKind::Index)
                throw AwkError{"delete: expected an array element"};
            // Deleting never creates the sub-array it names.
            CellPtr base = deleteBase(t->kids[0].get());
            if (!base) return Ctl::Normal;
            const std::string key = joinKey(t->kids, 1);
            if (base->isScalar)
                throw AwkError{"attempt to use scalar `" + cellLabel(t->kids[0].get()) +
                               "' as an array"};
            base->arr.erase(key);
            return Ctl::Normal;
        }

        case StmtKind::Switch: {
            // exprs[0] is the value switched on; every case has its body in
            // kids[] and its label in exprs[], a null label meaning default.
            Value v = eval(s->exprs[0].get());
            size_t start = s->kids.size();
            size_t fallback = s->kids.size();
            for (size_t i = 0; i < s->kids.size(); ++i) {
                Expr* label = s->exprs[i + 1].get();
                if (!label) {
                    if (fallback == s->kids.size()) fallback = i;
                    continue;
                }
                bool hit = (label->kind == ExprKind::Regex)
                               ? regexTest(label->str, toStr(v))
                               : compare(caseValue(label), v) == 0;
                if (hit) {
                    start = i;
                    break;
                }
            }
            if (start == s->kids.size()) start = fallback;
            // Fall through from the matching case until `break'.  `continue'
            // belongs to an enclosing loop, so it passes through.
            for (size_t i = start; i < s->kids.size(); ++i) {
                Ctl c = exec(s->kids[i].get());
                if (c == Ctl::Break) break;
                if (c != Ctl::Normal) return c;
            }
            return Ctl::Normal;
        }
    }
    return Ctl::Normal;
}

// ================================================================== functions

Value Interp::callFunction(const std::string& name, const std::vector<ExprPtr>& args) {
    std::map<std::string, Function>::const_iterator fit = prog_->funcs.find(name);
    if (fit == prog_->funcs.end()) {
        if (isBuiltinName(name)) return callBuiltin(name, args);
        throw AwkError{"calling undefined function '" + name + "'"};
    }
    const Function& fn = fit->second;
    if (args.size() > fn.params.size())  // gawk warns and drops the extras
        warn("function `" + name + "' called with more arguments than declared");

    // Resolve arguments in the caller's frame first.
    std::vector<Value> values(args.size());
    std::vector<CellPtr> refs(args.size());
    for (size_t i = 0; i < args.size(); ++i) {
        bool wantArray = (i < fn.params.size()) && fn.arrayParams[i];
        if (args[i]->kind == ExprKind::Var || args[i]->kind == ExprKind::Index) {
            // An array argument is passed by reference, and so is a bare name
            // the function uses as an array -- that is how `f(x)' can turn x
            // into an array here.  The reference is a shared_ptr, so the
            // function can delete the array that holds it without harm.
            CellPtr c = wantArray ? cellOf(args[i].get(), true) : peekCell(args[i].get());
            if (c && (c->isArray || wantArray)) {
                if (c->isScalar)
                    throw AwkError{"attempt to use scalar parameter `" +
                                   (i < fn.params.size() ? fn.params[i] : std::string("?")) +
                                   "' as an array"};
                refs[i] = c;
                continue;
            }
        }
        values[i] = eval(args[i].get());
    }

    return invokeFunction(fn, values, refs);
}

// Runs a user function once its arguments are known: `refs[i]' is the cell to
// pass by reference (an array, or an untyped name the function fills), or null
// to pass values[i] by value.  asort()'s comparator calls this directly, which
// is how it sees the indices and values being compared.
Value Interp::invokeFunction(const Function& fn, const std::vector<Value>& values,
                             const std::vector<CellPtr>& refs) {
    stackCheck();
    std::vector<CellPtr> frame;
    frame.reserve(fn.params.size());
    for (size_t i = 0; i < fn.params.size(); ++i) {
        if (i < refs.size() && refs[i]) {
            refs[i]->isArray = true;
            frame.push_back(refs[i]);
            continue;
        }
        CellPtr cell(new Cell());
        // A parameter bound to an untyped value stays untyped; anything
        // else arrives as a real scalar.
        if (i < values.size() && !isNullValue(values[i])) {
            cell->val = values[i];
            cell->isScalar = true;
            cell->fresh = false;
        }
        frame.push_back(std::move(cell));
    }

    // Swap the callee's frame in, and back out however the body ends.
    struct FrameSwap {
        Interp& in;
        std::vector<CellPtr> savedFrame;
        std::vector<std::string> savedNames;
        FrameSwap(Interp& i, std::vector<CellPtr>& f, const std::vector<std::string>& names)
            : in(i) {
            savedFrame.swap(in.frame_);
            savedNames.swap(in.frameNames_);
            in.frame_.swap(f);
            in.frameNames_ = names;
        }
        ~FrameSwap() {
            in.frame_.swap(savedFrame);
            in.frameNames_.swap(savedNames);
        }
    } swapIn(*this, frame, fn.params);

    // While the body runs, messages name its lines; afterwards the caller's
    // statement is current again.  (After an error the callee's line is
    // left in place: that is where the error happened.)
    const int callerLine = curLine_;
    const Ctl how = exec(fn.body.get());
    curLine_ = callerLine;
    switch (how) {
        case Ctl::Normal: return Value::Uninit();
        case Ctl::Return: return retVal_;
        // The rest have to get back out through the expression that made the
        // call, so they travel as exceptions from here.
        case Ctl::Next: throw NextStmt();
        case Ctl::NextFile: throw NextFileStmt();
        case Ctl::Exit: throw ExitStmt();
        case Ctl::Break: throw AwkError{"`break' is not allowed outside a loop"};
        case Ctl::Continue: throw AwkError{"`continue' is not allowed outside a loop"};
    }
    return Value::Uninit();
}

// ================================================================== sorting

namespace {

int cmpNum(double x, double y) { return x < y ? -1 : (x > y ? 1 : 0); }

}  // namespace

// A builtin argument that must be an array, and must not already hold a
// scalar; the cell is created and marked as an array.
CellPtr Interp::arrayArg(Expr* e, const std::string& msg) {
    if (e->kind != ExprKind::Var && e->kind != ExprKind::Index) throw AwkError{msg};
    // Resolved once: the subscripts of `a[i++]' must be evaluated only once.
    CellPtr c = (e->kind == ExprKind::Var) ? varCell(e) : cellOf(e, true);
    if (c->isScalar) throw AwkError{msg};
    c->isArray = true;
    return c;
}

// One comparison for a predefined sort order.  gawk ranks subarrays above
// every scalar and keeps them in source order among themselves; numbers sort
// before strings, and both string orders honour IGNORECASE.
int Interp::compareSortItems(const SortItem& a, const SortItem& b, SortMode mode) {
    if (mode == SortIndStr) return compare(Value::Str(a.key), Value::Str(b.key));
    if (mode == SortIndNum) return cmpNum(toNum(Value::Str(a.key)), toNum(Value::Str(b.key)));
    if (a.cell->isArray || b.cell->isArray) {
        if (a.cell->isArray && b.cell->isArray) return 0;
        return a.cell->isArray ? 1 : -1;
    }
    if (mode == SortValNum) return cmpNum(toNum(a.cell->val), toNum(b.cell->val));
    if (mode == SortValStr)
        return compare(Value::Str(toStr(a.cell->val)), Value::Str(toStr(b.cell->val)));
    // SortValType: numbers first and compared numerically, then strings.
    const Value& va = a.cell->val;
    const Value& vb = b.cell->val;
    if (va.hasNum && vb.hasNum) return cmpNum(va.num, vb.num);
    if (va.hasNum) return -1;
    if (vb.hasNum) return 1;
    return compare(Value::Str(toStr(va)), Value::Str(toStr(vb)));
}

// A user-defined comparator sees (index1, value1, index2, value2); a subarray
// arrives by reference, exactly as gawk hands it over.
Value Interp::callSortCompare(const std::string& name, const SortItem& a, const SortItem& b) {
    std::vector<Value> values(4);
    std::vector<CellPtr> refs(4);
    values[0] = Value::Str(a.key);
    values[1] = a.cell->val;
    values[2] = Value::Str(b.key);
    values[3] = b.cell->val;
    if (a.cell->isArray) {
        refs[1] = a.cell;
        values[1] = Value::Uninit();
    }
    if (b.cell->isArray) {
        refs[3] = b.cell;
        values[3] = Value::Uninit();
    }
    return invokeFunction(prog_->funcs.find(name)->second, values, refs);
}

Value Interp::sortArray(const std::string& name, const std::vector<ExprPtr>& args) {
    bool byIndex = (name == "asorti");
    size_t n = args.size();
    if (n < 1) throw AwkError{name + ": not enough arguments"};
    if (n > 3) throw AwkError{name + ": too many arguments"};

    // The source has to be an array; without a destination it is sorted in
    // place, keeping the very subarrays it already holds.
    // Held by shared_ptr: a user comparison function may delete either one.
    CellPtr src = arrayArg(args[0].get(), name + ": first argument is not an array");
    CellPtr dst = (n >= 2) ? arrayArg(args[1].get(), name + ": second argument is not an array")
                           : src;

    // How to sort: a predefined order ("@val_type_asc", ...), a user function,
    // or nothing at all for the default.
    SortMode mode = byIndex ? SortIndStr : SortValType;
    bool desc = false;
    std::string userFn;
    if (n >= 3) {
        std::string how = toStr(eval(args[2].get()));
        if (!how.empty()) {
            static const struct {
                const char* name;
                SortMode mode;
                bool desc;
            } specs[] = {
                {"@val_type_asc", SortValType, false}, {"@val_type_desc", SortValType, true},
                {"@val_num_asc", SortValNum, false},   {"@val_num_desc", SortValNum, true},
                {"@val_str_asc", SortValStr, false},   {"@val_str_desc", SortValStr, true},
                {"@ind_str_asc", SortIndStr, false},   {"@ind_str_desc", SortIndStr, true},
                {"@ind_num_asc", SortIndNum, false},   {"@ind_num_desc", SortIndNum, true},
            };
            if (how[0] == '@') {
                bool known = false;
                for (size_t i = 0; i < sizeof specs / sizeof specs[0]; ++i) {
                    if (how != specs[i].name) continue;
                    mode = specs[i].mode;
                    desc = specs[i].desc;
                    known = true;
                    break;
                }
                if (!known)
                    throw AwkError{"sort comparison function `" + how + "' is not defined"};
            } else {
                if (prog_->funcs.find(how) == prog_->funcs.end())
                    throw AwkError{"sort comparison function `" + how + "' is not defined"};
                userFn = how;
            }
        }
    }

    std::vector<SortItem> items;
    items.reserve(src->arr.size());
    for (std::map<std::string, CellPtr>::const_iterator it = src->arr.begin();
         it != src->arr.end(); ++it) {
        SortItem item;
        item.key = it->first;
        item.cell = it->second;
        items.push_back(item);
    }
    // A user comparator answers in its own three-way form and decides the
    // direction itself; the predefined orders use the negated order to descend.
    std::stable_sort(items.begin(), items.end(), [&](const SortItem& a, const SortItem& b) {
        if (!userFn.empty()) return toNum(callSortCompare(userFn, a, b)) < 0;
        int c = compareSortItems(a, b, mode);
        return (desc ? -c : c) < 0;
    });

    dst->arr.clear();
    for (size_t i = 0; i < items.size(); ++i) {
        std::string key = std::to_string(i + 1);
        if (byIndex)
            setElem(dst->arr, key, Value::Str(items[i].key));
        else if (dst == src)
            dst->arr[key] = items[i].cell;  // in place: keep the subarrays
        else
            dst->arr[key] = cloneCell(items[i].cell.get());
    }
    return Value::Num((double)items.size());
}

Value Interp::callBuiltin(const std::string& name, const std::vector<ExprPtr>& args) {
    size_t n = args.size();

    if (name == "isarray") {
        if (n != 1) throw AwkError{"isarray: called with " + std::to_string(n) + " arguments"};
        // Naming an element creates it, as in gawk; a plain variable stays
        // untouched so it can still become an array later.
        CellPtr c = (args[0]->kind == ExprKind::Index)
                        ? cellOf(args[0].get(), true)
                        : (args[0]->kind == ExprKind::Var ? peekCell(args[0].get()) : CellPtr());
        return Value::Num(c && c->isArray ? 1.0 : 0.0);
    }

    if (name == "typeof") {
        if (n != 1) throw AwkError{"typeof: called with " + std::to_string(n) + " arguments"};
        // Names and elements are inspected in place; anything else is just a
        // value.  A cell never read or assigned has no type yet.
        CellPtr c;
        if (args[0]->kind == ExprKind::Var && args[0]->str == "NF")
            return Value::Str("number");  // NF is computed, not stored
        if (args[0]->kind == ExprKind::Var)
            c = varCell(args[0].get());
        else if (args[0]->kind == ExprKind::Index)
            c = cellOf(args[0].get(), true);
        if (c) {
            if (c->isArray) return Value::Str("array");
            if (c->fresh) return Value::Str("untyped");
            return Value::Str(typeName(c->val));
        }
        return Value::Str(typeName(eval(args[0].get())));
    }

    if (name == "length") {
        if (n == 0) return Value::Num((double)getRecord().size());
        if (args[0]->kind == ExprKind::Index) {
            // An element only mentioned in length() keeps its untyped state,
            // so `length(a[1])' may be followed by `a[1][2] = ...' as in gawk.
            CellPtr c = cellOf(args[0].get(), false);
            if (c->isArray) return Value::Num((double)c->arr.size());
            if (c->fresh) return Value::Num(0.0);
            c->isScalar = true;
            c->fresh = false;
            return Value::Num((double)toStr(c->val).size());
        }
        if (args[0]->kind == ExprKind::Var) {
            CellPtr c = peekCell(args[0].get());
            if (c && c->isArray) return Value::Num((double)c->arr.size());
        }
        return Value::Num((double)toStr(eval(args[0].get())).size());
    }

    if (name == "substr") {
        if (n < 2) throw AwkError{"substr: not enough arguments"};
        std::string s = toStr(eval(args[0].get()));
        // gawk moves a start below 1 up to 1 *without* shortening the length,
        // so substr("hello", 0, 2) is "he" (checked against gawk 5.2.1); a
        // negative length gives "".  Doubles keep huge arguments from
        // overflowing an integer.
        const double total = (double)s.size();
        double start = std::trunc(toNum(eval(args[1].get())));
        double len = (n > 2) ? std::trunc(toNum(eval(args[2].get()))) : total + 1.0;
        if (std::isnan(start) || std::isnan(len)) return Value::Str("");
        if (start < 1.0) start = 1.0;
        double endExcl = (n > 2) ? start + len : total + 1.0;
        if (endExcl > total + 1.0) endExcl = total + 1.0;
        if (endExcl <= start) return Value::Str("");
        return Value::Str(s.substr((size_t)start - 1, (size_t)(endExcl - start)));
    }

    if (name == "index") {
        if (n < 2) throw AwkError{"index: not enough arguments"};
        std::string s = toStr(eval(args[0].get()));
        std::string t = toStr(eval(args[1].get()));
        if (ignoreCase()) {  // like gawk, index() honours IGNORECASE
            s = foldCase(s);
            t = foldCase(t);
        }
        size_t p = s.find(t);
        return Value::Num(p == std::string::npos ? 0.0 : (double)(p + 1));
    }

    // split(s, a [, fs [, seps]]): seps receives the separators, seps[i]
    // being the text between a[i] and a[i+1] (with the default FS, leading
    // and trailing whitespace go to seps[0] and seps[n]).
    if (name == "split") {
        if (n < 2) throw AwkError{"split: not enough arguments"};
        if (n > 4) throw AwkError{"split: called with " + std::to_string(n) + " arguments"};
        std::string s = toStr(eval(args[0].get()));
        CellPtr c = arrayArg(args[1].get(), "split: second argument is not an array");
        std::string fs = n > 2 ? regexArgValue(args[2].get()) : toStr(getVar("FS"));
        CellPtr sepArr;
        if (n > 3) {
            sepArr = arrayArg(args[3].get(), "split: fourth argument is not an array");
            if (sepArr == c)
                throw AwkError{"split: cannot use the same array for second and fourth args"};
        }
        std::vector<std::pair<long, std::string> > seps;
        std::vector<std::string> parts = splitString(s, fs, sepArr ? &seps : nullptr);
        c->arr.clear();
        for (size_t i = 0; i < parts.size(); ++i)
            setElem(c->arr, std::to_string(i + 1), Value::StrNum(parts[i]));
        if (sepArr) {
            sepArr->arr.clear();
            for (size_t i = 0; i < seps.size(); ++i)
                setElem(sepArr->arr, std::to_string(seps[i].first), Value::StrNum(seps[i].second));
        }
        return Value::Num((double)parts.size());
    }

    // patsplit(): every match of the field pattern is a field, and the text
    // between the fields goes to the optional fourth argument.
    if (name == "patsplit") {
        if (n < 2) throw AwkError{"patsplit: not enough arguments"};
        std::string s = toStr(eval(args[0].get()));
        std::string pat = n > 2 ? regexArgValue(args[2].get()) : toStr(getVar("FPAT"));
        if (n > 2 && pat.empty())
            throw AwkError{"patsplit: third argument must be non-null"};
        CellPtr c = arrayArg(args[1].get(), "patsplit: second argument is not an array");
        CellPtr seps;
        if (n > 3) {
            seps = arrayArg(args[3].get(), "patsplit: fourth argument is not an array");
            if (seps == c)
                throw AwkError{"patsplit: cannot use the same array for second and fourth args"};
        }
        c->arr.clear();
        std::vector<std::string> sepText;
        std::vector<std::string> parts = splitFpat(s, pat, seps ? &sepText : nullptr);
        for (size_t i = 0; i < parts.size(); ++i)
            setElem(c->arr, std::to_string(i + 1), Value::StrNum(parts[i]));
        if (seps) {
            seps->arr.clear();
            // gawk hands back strnum separators, like the fields themselves.
            for (size_t i = 0; i < sepText.size(); ++i)
                setElem(seps->arr, std::to_string(i), Value::StrNum(sepText[i]));
        }
        return Value::Num((double)parts.size());
    }

    if (name == "asort" || name == "asorti") return sortArray(name, args);

    if (name == "sprintf") return Value::Str(formatPrintf(args));

    if (name == "sub" || name == "gsub") {
        if (n < 2) throw AwkError{name + ": not enough arguments"};
        std::string pat = regexArgValue(args[0].get());
        std::string repl = toStr(eval(args[1].get()));
        bool global = (name == "gsub");
        if (n > 2) {
            // The target is resolved once: `sub(/x/, "y", a[i++])' must
            // increment i once and change the element it read.
            LRef ref = resolveLvalue(args[2].get());
            std::string target = toStr(readRef(ref));
            int count = doSub(pat, repl, target, global);
            if (count > 0) writeRef(ref, Value::Str(target));
            return Value::Num((double)count);
        }
        std::string target = getRecord();
        int count = doSub(pat, repl, target, global);
        if (count > 0) setRecord(target);
        return Value::Num((double)count);
    }

    if (name == "match") {
        if (n < 2) throw AwkError{"match: not enough arguments"};
        if (n > 3) throw AwkError{"match: called with " + std::to_string(n) + " arguments"};
        std::string s = toStr(eval(args[0].get()));
        std::string pat = regexArgValue(args[1].get());
        // match(s, re, arr): arr[0] is the whole match and arr[k] group k,
        // with arr[k, "start"] and arr[k, "length"] for each of them.
        CellPtr arr;
        if (n > 2) {
            arr = arrayArg(args[2].get(), "match: third argument is not an array");
            arr->arr.clear();
        }
        RegexMatch m;
        if (compileRegex(pat)->search(s, 0, m, arr != nullptr)) {
            if (arr) {
                const std::string sub = subsep();
                const int groups = (int)(m.caps.size() / 2);
                for (int g = 0; g < groups; ++g) {
                    if (!m.matched(g)) continue;
                    const std::string k = std::to_string(g);
                    const long b = m.caps[(size_t)2 * g], e = m.caps[(size_t)2 * g + 1];
                    setElem(arr->arr, k, Value::StrNum(s.substr((size_t)b, (size_t)(e - b))));
                    setElem(arr->arr, k + sub + "start", Value::Num((double)(b + 1)));
                    setElem(arr->arr, k + sub + "length", Value::Num((double)(e - b)));
                }
            }
            setVar("RSTART", Value::Num((double)(m.begin + 1)));
            setVar("RLENGTH", Value::Num((double)(m.end - m.begin)));
            return Value::Num((double)(m.begin + 1));
        }
        setVar("RSTART", Value::Num(0.0));
        setVar("RLENGTH", Value::Num(-1.0));
        return Value::Num(0.0);
    }

    if (name == "gensub") {
        if (n < 3) throw AwkError{"gensub: not enough arguments"};
        std::string pat = regexArgValue(args[0].get());
        std::string repl = toStr(eval(args[1].get()));
        std::string how = toStr(eval(args[2].get()));
        std::string target = n > 3 ? toStr(eval(args[3].get())) : getRecord();
        // "g"/"G" replaces every match; a number replaces just that one.
        bool global = !how.empty() && (how[0] == 'g' || how[0] == 'G');
        long long which = global ? 0 : std::max(1LL, std::atoll(how.c_str()));
        std::string out;
        std::shared_ptr<const Regex> re = compileRegex(pat);
        replaceMatches(*re, target, which,
                       [&](const RegexMatch& m) { return expandRepl(repl, target, m, true); }, out);
        return Value::Str(out);
    }

    if (name == "sin" || name == "cos" || name == "exp" || name == "log" || name == "sqrt" ||
        name == "int") {
        if (n < 1) throw AwkError{name + ": not enough arguments"};
        double d = toNum(eval(args[0].get()));
        if ((name == "log" || name == "sqrt") && d < 0)
            warn(name + ": received negative argument " + numToStr(d, "%.6g"));
        if (name == "sin") return Value::Num(std::sin(d));
        if (name == "cos") return Value::Num(std::cos(d));
        if (name == "exp") return Value::Num(std::exp(d));
        if (name == "log") return Value::Num(std::log(d));
        if (name == "sqrt") return Value::Num(std::sqrt(d));
        return Value::Num(std::trunc(d));
    }

    if (name == "atan2") {
        if (n < 2) throw AwkError{"atan2: not enough arguments"};
        double y = toNum(eval(args[0].get()));
        double x = toNum(eval(args[1].get()));
        return Value::Num(std::atan2(y, x));
    }

    if (name == "rand") {
        std::uniform_real_distribution<double> dist(0.0, 1.0);
        return Value::Num(dist(rng_));
    }

    if (name == "srand") {
        double previous = prevSeed_;
        double seed = n > 0 ? toNum(eval(args[0].get())) : (double)std::time(nullptr);
        prevSeed_ = seed;
        rng_.seed(static_cast<std::mt19937::result_type>((long long)seed));
        return Value::Num(previous);
    }

    if (name == "tolower" || name == "toupper") {
        std::string s = n > 0 ? toStr(eval(args[0].get())) : std::string();
        for (size_t i = 0; i < s.size(); ++i)
            s[i] = (char)(name == "tolower" ? std::tolower((unsigned char)s[i])
                                            : std::toupper((unsigned char)s[i]));
        return Value::Str(s);
    }

    if (name == "system") {
        std::string cmd = n > 0 ? toStr(eval(args[0].get())) : std::string();
        // Everything written so far -- files and pipes too -- must reach
        // its destination before the command runs, or `print > "f";
        // system("cat f")' sees an empty file.  system("") just flushes.
        flushAll();
        if (cmd.empty()) return Value::Num(0.0);
        return Value::Num((double)runSystem(cmd));
    }

    if (name == "close") {
        std::string target = n > 0 ? toStr(eval(args[0].get())) : std::string();
        // 0 for a file; for a command, its exit status, as with system().
        int rc = -1;
        std::map<std::string, std::FILE*>::iterator of = outFiles_.find(target);
        if (of != outFiles_.end()) {
            rc = (std::fclose(of->second) == 0) ? 0 : -1;
            outFiles_.erase(of);
        }
        std::map<std::string, std::FILE*>::iterator op = outPipes_.find(target);
        if (op != outPipes_.end()) {
            rc = closePipe(op->second);
            outPipes_.erase(op);
        }
        std::map<std::string, ReaderPtr>::iterator inf = inFiles_.find(target);
        if (inf != inFiles_.end()) {
            Reader& r = *inf->second;
            rc = 0;
            if (r.pipe) {
                r.status = closePipe(r.pipe);
                r.pipe = nullptr;
                r.fd = -1;
            }
            if (inf->second != stdin_) rc = r.status;
            inFiles_.erase(inf);
        }
        if (rc == -1 && (target == "/dev/stdout" || target == "/dev/stderr")) rc = 0;
        return Value::Num((double)rc);
    }

    if (name == "fflush") {
        if (n > 0) {
            std::string target = toStr(eval(args[0].get()));
            if (target == "/dev/stdout") return Value::Num(std::fflush(stdout) == 0 ? 0.0 : -1.0);
            if (target == "/dev/stderr") return Value::Num(std::fflush(stderr) == 0 ? 0.0 : -1.0);
            std::map<std::string, std::FILE*>::iterator of = outFiles_.find(target);
            if (of != outFiles_.end()) return Value::Num(std::fflush(of->second) == 0 ? 0.0 : -1.0);
            std::map<std::string, std::FILE*>::iterator op = outPipes_.find(target);
            if (op != outPipes_.end()) return Value::Num(std::fflush(op->second) == 0 ? 0.0 : -1.0);
            return Value::Num(-1.0);
        }
        flushAll();
        return Value::Num(0.0);
    }

    if (name == "and" || name == "or" || name == "xor") {
        if (n < 2) throw AwkError{name + ": called with less than two arguments"};
        unsigned long long acc = 0;
        for (size_t i = 0; i < n; ++i) {
            unsigned long long b = bitsOf(toNum(eval(args[i].get())), name);
            if (i == 0)
                acc = b;
            else if (name == "and")
                acc &= b;
            else if (name == "or")
                acc |= b;
            else
                acc ^= b;
        }
        return Value::Num(makeInteger(acc));
    }

    if (name == "compl") {
        if (n != 1) throw AwkError{"compl: called with the wrong number of arguments"};
        return Value::Num(complementOf(bitsOf(toNum(eval(args[0].get())), name)));
    }

    if (name == "lshift" || name == "rshift") {
        if (n != 2) throw AwkError{name + ": called with the wrong number of arguments"};
        unsigned long long v = bitsOf(toNum(eval(args[0].get())), name);
        unsigned long long shift = bitsOf(toNum(eval(args[1].get())), name);
        unsigned long long r = 0;
        if (shift < 64) r = (name == "lshift") ? (v << shift) : (v >> shift);
        return Value::Num(makeInteger(r));
    }

    if (name == "strtonum") {
        if (n < 1) throw AwkError{"strtonum: not enough arguments"};
        Value v = eval(args[0].get());
        if (v.hasNum) return Value::Num(v.num);  // input numbers keep their value
        return Value::Num(strToNum(v.str));
    }

    if (name == "systime") {
        if (n != 0) throw AwkError{"systime: called with " + std::to_string(n) + " arguments"};
        return Value::Num((double)std::time(nullptr));
    }

    if (name == "strftime") {
        if (n > 3) throw AwkError{"strftime: called with " + std::to_string(n) + " arguments"};
        // gawk's default format is the value of PROCINFO["strftime"].
        std::string fmt = n > 0 ? toStr(eval(args[0].get())) : "%a %b %e %H:%M:%S %Z %Y";
        long long t =
            n > 1 ? (long long)toNum(eval(args[1].get())) : (long long)std::time(nullptr);
        bool utc = n > 2 && truth(eval(args[2].get()));
        return Value::Str(formatTime(fmt, t, utc));
    }

    if (name == "mktime") {
        if (n < 1 || n > 2)
            throw AwkError{"mktime: called with " + std::to_string(n) + " arguments"};
        std::string spec = toStr(eval(args[0].get()));
        bool utc = n > 1 && truth(eval(args[1].get()));
        return Value::Num(mktimeFromSpec(spec, utc));
    }

    throw AwkError{"unknown function '" + name + "'"};
}

// ================================================================== getline

Value Interp::doGetline(Expr* e) {
    std::string rec;
    if (e->getlineKind == 0) {
        if (!nextMainRecord(rec)) return Value::Num(0.0);
        if (e->kids[0])
            assign(e->kids[0].get(), Value::StrNum(rec));
        else
            setRecord(rec);
        return Value::Num(1.0);
    }

    std::string source = toStr(eval(e->kids[1].get()));
    std::map<std::string, ReaderPtr>::iterator it = inFiles_.find(source);
    if (it == inFiles_.end()) {
        ReaderPtr rd;
        if (e->getlineKind == 1) {
            if (source == "-" || source == "/dev/stdin") {
                rd = stdinReader();
            } else {
                std::string err;
                bool isDir = false;
                const int fd = openReadFd(source, err, isDir);
                if (fd < 0) {
                    setVar("ERRNO", Value::Str(isDir ? std::string("Is a directory") : err));
                    return Value::Num(-1.0);
                }
                rd.reset(new Reader());
                rd->fd = fd;
                rd->ownsFd = true;
            }
        } else {
            flushAll();  // the command's output must follow ours
            std::FILE* p = openPipe(source, false);
            if (!p) {
                setVar("ERRNO", Value::Str(std::strerror(errno)));
                return Value::Num(-1.0);
            }
            rd.reset(new Reader());
            rd->pipe = p;
#if defined(_WIN32)
            rd->fd = _fileno(p);
#else
            rd->fd = fileno(p);
#endif
        }
        it = inFiles_.insert(std::make_pair(source, rd)).first;
    }
    ReaderPtr r = it->second;  // held: the assignment below could close it

    // NR and FNR are left alone: gawk 5.2.1 counts neither `getline < file'
    // nor `cmd | getline' as main input.
    if (!readRecord(*r, rec)) return Value::Num(0.0);
    if (e->kids[0])
        assign(e->kids[0].get(), Value::StrNum(rec));
    else
        setRecord(rec);
    return Value::Num(1.0);
}

// ================================================================== output

void Interp::flushAll() {
    std::fflush(stdout);
    std::fflush(stderr);
    for (std::map<std::string, std::FILE*>::iterator it = outFiles_.begin(); it != outFiles_.end();
         ++it)
        std::fflush(it->second);
    for (std::map<std::string, std::FILE*>::iterator it = outPipes_.begin(); it != outPipes_.end();
         ++it)
        std::fflush(it->second);
}

void Interp::writeOut(const std::string& s, int redir, const std::string& target) {
    std::FILE* f = nullptr;
    std::string what = "standard output";
    if (redir == 0 || ((redir == T_GT || redir == T_APPEND) && target == "/dev/stdout")) {
        f = stdout;
    } else if ((redir == T_GT || redir == T_APPEND) && target == "/dev/stderr") {
        f = stderr;  // these two name the real streams on every platform
        what = "standard error";
    } else if (redir == T_GT || redir == T_APPEND) {
        std::map<std::string, std::FILE*>::iterator it = outFiles_.find(target);
        if (it == outFiles_.end()) {
            std::FILE* nf = openFile(target, redir == T_APPEND ? "ab" : "wb");
            if (!nf)
                throw AwkError{"can't redirect to `" + target + "': " + std::strerror(errno)};
            it = outFiles_.insert(std::make_pair(target, nf)).first;
        }
        f = it->second;
        what = "`" + target + "'";
    } else {  // pipe
        std::map<std::string, std::FILE*>::iterator it = outPipes_.find(target);
        if (it == outPipes_.end()) {
            flushAll();
            std::FILE* p = openPipe(target, true);
            if (!p) throw AwkError{"can't open pipe `" + target + "' for output"};
            it = outPipes_.insert(std::make_pair(target, p)).first;
        }
        f = it->second;
        what = "pipe `" + target + "'";
    }
    if (s.empty()) return;
    if (std::fwrite(s.data(), 1, s.size(), f) != s.size())
        throw AwkError{"write failure on " + what};
    // A pipe is flushed so the command sees each line as it is printed;
    // stderr is unbuffered anyway.
    if (redir == T_PIPE) std::fflush(f);
}

void Interp::execPrint(Stmt* s) {
    std::string out;
    if (s->exprs.empty()) {
        out = getRecord();
    } else {
        const std::string ofs = toStr(ofs_->val);
        for (size_t i = 0; i < s->exprs.size(); ++i) {
            if (i) out += ofs;
            out += outStr(eval(s->exprs[i].get()));
        }
    }
    out += toStr(ors_->val);
    std::string target;
    if (s->target) target = toStr(eval(s->target.get()));
    writeOut(out, s->redir, target);
}

void Interp::execPrintf(Stmt* s) {
    std::string out = formatPrintf(s->exprs);
    std::string target;
    if (s->target) target = toStr(eval(s->target.get()));
    writeOut(out, s->redir, target);
}

namespace {

// Pads `s' to `width' with spaces, on the left unless `left' is set.  Used
// for %s and %c, which are formatted here rather than by snprintf so a
// string with NUL bytes in it prints whole.
std::string padField(std::string s, long width, bool left) {
    if (width > 0 && (size_t)width > s.size()) {
        std::string pad((size_t)width - s.size(), ' ');
        s = left ? s + pad : pad + s;
    }
    return s;
}

}  // namespace

std::string Interp::formatPrintf(const std::vector<ExprPtr>& exprs) {
    if (exprs.empty()) throw AwkError{"printf: no arguments"};
    const std::string fmt = toStr(eval(exprs[0].get()));
    std::vector<Value> args;
    for (size_t i = 1; i < exprs.size(); ++i) args.push_back(eval(exprs[i].get()));

    size_t ai = 0;
    // gawk stops with a fatal error when the arguments run out.
    auto nextArg = [&]() -> const Value& {
        if (ai >= args.size())
            throw AwkError{"not enough arguments to satisfy format string `" + fmt + "'"};
        return args[ai++];
    };

    std::string out;
    size_t i = 0;
    while (i < fmt.size()) {
        char c = fmt[i];
        if (c != '%') {
            out.push_back(c);
            ++i;
            continue;
        }
        size_t j = i + 1;
        // Flags.  `'' (thousands grouping) does nothing in the C locale and
        // makes the Microsoft runtime abort, so it is accepted and dropped.
        std::string flags;
        while (j < fmt.size() && std::strchr("-+ #0'", fmt[j]) && fmt[j] != '\0') {
            if (fmt[j] != '\'') flags.push_back(fmt[j]);
            ++j;
        }
        long width = -1;
        if (j < fmt.size() && fmt[j] == '*') {
            double w = toNum(nextArg());
            ++j;
            if (w < 0) {  // a negative `*' width means left-justify
                flags.push_back('-');
                w = -w;
            }
            width = (long)std::min(w, 1e6);
        } else if (j < fmt.size() && std::isdigit((unsigned char)fmt[j])) {
            width = 0;
            while (j < fmt.size() && std::isdigit((unsigned char)fmt[j]))
                width = std::min(width * 10 + (fmt[j++] - '0'), 1000000L);
        }
        long prec = -1;
        if (j < fmt.size() && fmt[j] == '.') {
            ++j;
            prec = 0;
            if (j < fmt.size() && fmt[j] == '*') {
                double p = toNum(nextArg());
                ++j;
                prec = (p < 0) ? -1 : (long)std::min(p, 1e6);  // negative: as if omitted
            } else {
                while (j < fmt.size() && std::isdigit((unsigned char)fmt[j]))
                    prec = std::min(prec * 10 + (fmt[j++] - '0'), 1000000L);
            }
        }
        while (j < fmt.size() && std::strchr("hlLqjzt", fmt[j]) && fmt[j] != '\0') ++j;
        if (j >= fmt.size()) {  // a dangling '%' at the end is printed as is
            out.append(fmt, i, std::string::npos);
            break;
        }
        const char conv = fmt[j++];
        i = j;
        const bool left = flags.find('-') != std::string::npos;

        if (conv == '%') {  // gawk ignores any width given to %%
            out.push_back('%');
            continue;
        }

        std::string spec = "%" + flags;
        if (width >= 0) spec += std::to_string(width);
        if (prec >= 0) spec += "." + std::to_string(prec);

        const bool numericConv = std::strchr("diouxXeEfFgGaA", conv) != nullptr;
        if (numericConv) {
            // NaN and infinity print as text for every numeric conversion, so
            // all platforms agree.  gawk ignores the width for them.
            const Value& peek = (ai < args.size()) ? args[ai] : Value::Uninit();
            const double d = toNum(peek);
            if (ai < args.size() && (std::isnan(d) || std::isinf(d))) {
                ++ai;
                out += nanInfText(d);
                continue;
            }
        }

        if (conv == 'd' || conv == 'i') {
            const double d = toNum(nextArg());
            {
                const double t = std::trunc(d);
                if (std::fabs(t) < 9.2e18) {
                    out += spf(spec + "lld", (long long)t);
                } else {  // beyond a 64-bit integer: all the digits, via %.0f
                    std::string big = "%" + flags;
                    if (width >= 0) big += std::to_string(width);
                    out += spf(big + ".0f", t);
                }
            }
        } else if (conv == 'o' || conv == 'u' || conv == 'x' || conv == 'X') {
            const double d = toNum(nextArg());
            const double t = std::trunc(d);
            // Negative values wrap to two's complement as in gawk; anything
            // that does not fit in 64 bits falls back to %g.
            if (t >= 18446744073709551616.0 || t < -9.2e18) {
                out += spf(spec + "g", d);  // too big for 64 bits: gawk uses %g
            } else {
                const unsigned long long u =
                    (t < 0) ? (unsigned long long)(long long)t : (unsigned long long)t;
                std::string s2 = spec + "ll";
                s2.push_back(conv);
                out += spf(s2, u);
            }
        } else if (conv == 'c') {
            const Value& v = nextArg();
            std::string ch;
            if (v.hasStr && !v.hasNum)
                ch.assign(1, v.str.empty() ? '\0' : v.str[0]);
            else
                ch.assign(1, (char)(unsigned char)((long long)std::fmod(std::trunc(toNum(v)), 256.0)));
            out += padField(ch, width, left);
        } else if (conv == 's') {
            std::string str = toStr(nextArg());
            if (prec >= 0 && (size_t)prec < str.size()) str.resize((size_t)prec);
            out += padField(str, width, left);
        } else if (std::strchr("eEfFgGaA", conv)) {
            std::string s2 = spec;
            s2.push_back(conv);
            out += spf(s2, toNum(nextArg()));
        } else {  // not a conversion gawk knows: printed as written
            out.push_back('%');
            out.push_back(conv);
        }
    }
    return out;
}

// ================================================================== input

Interp::Reader::~Reader() {
    if (pipe)
        closePipe(pipe);
    else if (ownsFd && fd >= 0)
        closeFd(fd);
}

// Standard input as one shared reader: the main input and `getline < "-"'
// draw records from the same buffer.
Interp::ReaderPtr Interp::stdinReader() {
    if (!stdin_) {
        stdin_.reset(new Reader());
        stdin_->fd = 0;
#if defined(_WIN32)
        stdin_->fd = _fileno(stdin);
#endif
    }
    return stdin_;
}

// Appends the next chunk of input to the reader's buffer.  A read returns
// whatever is available, so a record is processed as soon as its terminator
// arrives.  At end of input a command's pipe is closed and its status kept.
bool Interp::fillReader(Reader& r) {
    if (r.eof || r.fd < 0) {
        r.eof = true;
        return false;
    }
    char buf[65536];
    long n = readFd(r.fd, buf, sizeof buf);
    if (n <= 0) {
        r.eof = true;
        if (r.pipe) {
            r.status = closePipe(r.pipe);
            r.pipe = nullptr;
            r.fd = -1;
        }
        return false;
    }
    r.data.append(buf, (size_t)n);
    return true;
}

bool Interp::openNextInput() {
    Cell* argv = arrayFor("ARGV");
    double argcValue = toNum(getVar("ARGC"));
    long long argc = argcValue > 0.0 ? (long long)std::min(argcValue, 1e9) : 0;

    while ((long long)argIdx_ < argc) {
        long long index = (long long)argIdx_++;
        std::map<std::string, CellPtr>::const_iterator it = argv->arr.find(std::to_string(index));
        if (it == argv->arr.end()) continue;  // unset entry: nothing to read
        std::string f = toStr(it->second->val);
        if (f.empty()) continue;              // deleted / blanked operand

        size_t eq = f.find('=');
        if (eq != std::string::npos && eq > 0 && isValidVarName(f.substr(0, eq))) {
            // A var=value operand; the value is processed for escapes and is
            // strnum, as with -v.
            setVar(f.substr(0, eq), Value::StrNum(decodeEscapes(f.substr(eq + 1))));
            continue;
        }
        ReaderPtr r;
        std::string err;
        bool ok = true;
        setVar("ERRNO", Value::Str(""));
        if (f == "-" || f == "/dev/stdin") {
            r = stdinReader();
            stdinRead_ = true;
        } else {
            bool isDir = false;
            const int fd = openReadFd(f, err, isDir);
            if (isDir) {  // gawk warns about a directory and moves on
                warn("command line argument `" + f + "' is a directory: skipped");
                continue;
            }
            r.reset(new Reader());
            if (fd < 0) {
                ok = false;
            } else {
                r->fd = fd;
                r->ownsFd = true;
            }
        }
        openedInput_ = true;
        currentFailed_ = !ok;
        setVar("FILENAME", Value::Str(f));
        setVar("FNR", Value::Num(0.0));
        setVar("ARGIND", Value::Num((double)index));
        // $0 is left alone: END (and BEGINFILE) still see the last record
        // read, even when the file that follows is empty.
        if (!ok) setVar("ERRNO", Value::Str(err));
        current_ = r;
        return true;
    }

    // ARGV is exhausted.  When no file was ever opened -- no operands at all,
    // or the program deleted them -- the main input is standard input.
    if (openedInput_ || stdinRead_) return false;
    stdinRead_ = true;
    setVar("ERRNO", Value::Str(""));
    setVar("FILENAME", Value::Str("-"));
    setVar("FNR", Value::Num(0.0));
    setVar("ARGIND", Value::Num(0.0));
    currentFailed_ = false;
    current_ = stdinReader();
    return true;
}

// Reads one record, setting RT to the text that ended it ("" at end of
// input).  RT is only touched when a record is actually produced.  Input is
// pulled in chunk by chunk as the record needs it.
bool Interp::readRecord(Reader& r, std::string& out) {
    // Drop what earlier records consumed once it is most of the buffer.
    if (r.pos > 0 && r.pos * 2 >= r.data.size()) {
        r.data.erase(0, r.pos);
        r.pos = 0;
    }
    const std::string rs = toStr(rs_->val);
    std::string term;
    auto setRT = [&](const std::string& t) {
        rt_->val = Value::Str(t);
        rt_->isScalar = true;
        rt_->fresh = false;
    };

    if (rs.empty()) {  // paragraph mode: records are separated by blank lines
        // A line break is "\n" or "\r\n", so CRLF files split into paragraphs
        // too; like the single-character RS case, the CRs are dropped from the
        // record (RT keeps the separator exactly as it appeared).
        for (;;) {
            const std::string& d = r.data;
            // A CR at the very end may be the first half of a CRLF.
            if (!r.eof && !d.empty() && d.back() == '\r' && fillReader(r)) continue;
            auto lineBreak = [&d](size_t at) -> size_t {
                if (at < d.size() && d[at] == '\n') return 1;
                if (at + 1 < d.size() && d[at] == '\r' && d[at + 1] == '\n') return 2;
                return 0;
            };
            size_t p = r.pos;
            for (size_t k = 0; (k = lineBreak(p)) != 0;) p += k;  // leading blank lines
            if (p >= d.size()) {
                if (fillReader(r)) continue;
                r.pos = d.size();
                return false;
            }
            size_t end = std::string::npos;
            for (size_t q = p; q < d.size();) {
                size_t k = lineBreak(q);
                if (k == 0) {
                    ++q;
                    continue;
                }
                if (lineBreak(q + k) != 0) {  // a line break followed by a blank line
                    end = q;
                    break;
                }
                q += k;
            }
            if (end == std::string::npos) {
                if (fillReader(r)) continue;
                end = d.size();  // last paragraph: drop trailing line breaks
                while (end > p && d[end - 1] == '\n') {
                    --end;
                    if (end > p && d[end - 1] == '\r') --end;
                }
            }
            size_t stop = end;
            for (size_t k = 0; (k = lineBreak(stop)) != 0;) stop += k;
            // More blank lines may follow in input not read yet.
            if (stop >= d.size() && fillReader(r)) continue;
            out.clear();
            for (size_t i = p; i < end; ++i)
                if (!(d[i] == '\r' && i + 1 < end && d[i + 1] == '\n')) out.push_back(d[i]);
            term = d.substr(end, stop - end);
            r.pos = stop;
            setRT(term);
            return true;
        }
    }

    if (rs.size() == 1) {
        const char c = rs[0];
        size_t from = r.pos;
        for (;;) {
            size_t e = r.data.find(c, from);
            if (e != std::string::npos) {
                out = r.data.substr(r.pos, e - r.pos);
                r.pos = e + 1;
                term.assign(1, c);
                break;
            }
            from = r.data.size();
            if (!fillReader(r)) {
                if (r.pos >= r.data.size()) return false;
                out = r.data.substr(r.pos);
                r.pos = r.data.size();
                break;
            }
        }
        if (!out.empty() && out.back() == '\r') out.pop_back();  // tolerate CRLF input
        setRT(term);
        return true;
    }

    std::shared_ptr<const Regex> re = compileRegex(rs);
    for (;;) {
        RegexMatch m;
        const bool found = re->search(r.data, r.pos, m) && m.end > m.begin;
        // A match that touches the end of what has been read might grow
        // with more input, so it only counts once more input is in (or none
        // is left).
        if (found && (m.end < r.data.size() || r.eof)) {
            out = r.data.substr(r.pos, m.begin - r.pos);
            r.pos = m.end;
            term = r.data.substr(m.begin, m.end - m.begin);
            break;
        }
        if (!fillReader(r)) {
            if (found) continue;  // eof is now set: the match stands
            if (r.pos >= r.data.size()) return false;
            out = r.data.substr(r.pos);
            r.pos = r.data.size();
            break;
        }
    }
    setRT(term);
    return true;
}

// Runs the actions of a rule list (BEGIN, END, BEGINFILE, ENDFILE).
Ctl Interp::runActions(const std::vector<Rule>& rules) {
    for (size_t i = 0; i < rules.size(); ++i) {
        if (!rules[i].action) continue;
        curLine_ = rules[i].line;
        Ctl c = exec(rules[i].action.get());
        if (c != Ctl::Normal) return c;
    }
    return Ctl::Normal;
}

// Acts on how a BEGIN, END or ENDFILE action ended: `exit' leaves through
// run(); a loop or function statement that escaped is an error.
void Interp::topLevel(Ctl c, const char* where) {
    switch (c) {
        case Ctl::Normal: return;
        case Ctl::Exit: throw ExitStmt();
        case Ctl::Break: throw AwkError{"`break' is not allowed outside a loop"};
        case Ctl::Continue: throw AwkError{"`continue' is not allowed outside a loop"};
        case Ctl::Return: throw AwkError{"`return' used outside function context"};
        case Ctl::Next: throw AwkError{std::string("`next' used in ") + where + " action"};
        case Ctl::NextFile: throw AwkError{std::string("`nextfile' used in ") + where + " action"};
    }
}

void Interp::endCurrentFile() {
    try {
        topLevel(runActions(prog_->endfile), "ENDFILE");
    } catch (NextStmt&) {
        throw AwkError{"`next' used in ENDFILE action"};
    } catch (NextFileStmt&) {
        throw AwkError{"`nextfile' used in ENDFILE action"};
    }
}

bool Interp::nextMainRecord(std::string& out) {
    for (;;) {
        if (!current_) {
            if (!openNextInput()) return false;
            // A file that cannot be opened is fatal unless a BEGINFILE rule
            // can inspect ERRNO and skip it with `nextfile'.
            if (currentFailed_ && prog_->beginfile.empty())
                throw AwkError{"cannot open file `" + toStr(getVar("FILENAME")) +
                               "' for reading: " + toStr(getVar("ERRNO"))};
            bool skip = false;
            try {
                Ctl c = runActions(prog_->beginfile);
                if (c == Ctl::NextFile)
                    skip = true;
                else
                    topLevel(c, "BEGINFILE");
            } catch (NextFileStmt&) {
                skip = true;
            } catch (NextStmt&) {
                throw AwkError{"`next' used in BEGINFILE action"};
            }
            if (skip) {
                // ENDFILE still runs for a file that was opened and skipped.
                if (!currentFailed_) endCurrentFile();
                current_.reset();
                currentFailed_ = false;
                continue;
            }
            if (currentFailed_)
                throw AwkError{"cannot open file `" + toStr(getVar("FILENAME")) +
                               "' for reading: " + toStr(getVar("ERRNO"))};
        }
        if (readRecord(*current_, out)) {
            nr_->val = Value::Num(toNum(nr_->val) + 1.0);
            fnr_->val = Value::Num(toNum(fnr_->val) + 1.0);
            nr_->isScalar = fnr_->isScalar = true;
            nr_->fresh = fnr_->fresh = false;
            return true;
        }
        endCurrentFile();
        current_.reset();
    }
}

Ctl Interp::runRule(const Rule& r) {
    curLine_ = r.line;
    if (r.pat1) {
        if (r.pat2) {
            std::set<const Rule*>::iterator active = rangesActive_.find(&r);
            if (active == rangesActive_.end()) {
                if (!truth(eval(r.pat1.get()))) return Ctl::Normal;
                rangesActive_.insert(&r);
            }
            if (truth(eval(r.pat2.get()))) rangesActive_.erase(&r);
        } else {
            if (!truth(eval(r.pat1.get()))) return Ctl::Normal;
        }
    }
    if (r.action) return exec(r.action.get());
    writeOut(getRecord() + toStr(ors_->val), 0, std::string());
    return Ctl::Normal;
}

void Interp::mainLoop() {
    std::string rec;
    for (;;) {
        curLine_ = 0;  // reading input: no program line is running
        if (!nextMainRecord(rec)) break;
        setRecord(rec);
        Ctl c = Ctl::Normal;
        try {
            for (size_t i = 0; i < prog_->main.size() && c == Ctl::Normal; ++i)
                c = runRule(prog_->main[i]);
        } catch (NextStmt&) {  // `next' inside a function called by a rule
            c = Ctl::Next;
        } catch (NextFileStmt&) {
            c = Ctl::NextFile;
        }
        switch (c) {
            case Ctl::Normal:
            case Ctl::Next:
                break;
            case Ctl::NextFile:
                endCurrentFile();
                current_.reset();
                break;
            default:
                topLevel(c, "a rule");
        }
    }
}

// Output files and command pipes are closed before standard output is
// flushed for the last time, so `print ... | "sort"' output comes out ahead
// of buffered stdout text, the order gawk produces.
void Interp::cleanup() {
    for (std::map<std::string, std::FILE*>::iterator it = outFiles_.begin(); it != outFiles_.end();
         ++it)
        std::fclose(it->second);
    outFiles_.clear();
    for (std::map<std::string, std::FILE*>::iterator it = outPipes_.begin(); it != outPipes_.end();
         ++it)
        closePipe(it->second);
    outPipes_.clear();
    inFiles_.clear();
    current_.reset();
    std::fflush(stdout);
}

// Every runtime diagnostic goes through here so the name in an error message
// always matches the progname --version and --help print.  Output already
// written by the program is flushed first, so the two stay in program order.
void Interp::diag(const std::string& msg) {
    std::fflush(stdout);
    std::fprintf(stderr, "%s: %s\n", progName_.c_str(), msg.c_str());
}

std::string Interp::lineTag() const {
    return curLine_ > 0 ? "line " + std::to_string(curLine_) + ": " : std::string();
}

void Interp::warn(const std::string& msg) { diag(lineTag() + "warning: " + msg); }

int Interp::run(const Program& prog, const std::vector<std::string>& operands,
                const std::vector<std::pair<std::string, std::string> >& assigns) {
    prog_ = &prog;
    initVars(operands);
    // -v values are strnum: `-v n=10' must compare numerically with $1.
    // main() has already processed them for escape sequences.
    for (size_t i = 0; i < assigns.size(); ++i)
        setVar(assigns[i].first, Value::StrNum(assigns[i].second));

    try {
        try {
            topLevel(runActions(prog.begin), "BEGIN");
            // Input is only consumed when something can observe a record: a
            // main or END rule, or a per-file rule.  This is what keeps
            // `awk 'BEGIN{...}'` from waiting on standard input.
            if (!prog.main.empty() || !prog.end.empty() || !prog.beginfile.empty() ||
                !prog.endfile.empty())
                mainLoop();
        } catch (ExitStmt&) {
            // `exit' skips the remaining input but still runs END.
        }
        try {
            topLevel(runActions(prog.end), "END");
        } catch (ExitStmt&) {
        }
    } catch (Flow& f) {  // `next' or `nextfile' from a function called in BEGIN/END
        diag(lineTag() + f.misuse);
        cleanup();
        return 2;
    } catch (AwkError& e) {
        // "mawk: line 12: division by zero": the statement that was running.
        diag(lineTag() + e.msg);
        cleanup();
        return 2;
    }

    cleanup();
    return exitCode_;
}

}  // namespace awk
