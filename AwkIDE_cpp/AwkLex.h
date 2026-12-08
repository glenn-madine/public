// AwkLex.h -- awk syntax classification for highlighting, plus the small
// text helpers the IDE shares with its tests.  Portable C++17 with no Windows
// dependencies, so it can be unit-tested anywhere.
//
// awk tokens never span lines (strings, regexps and comments all end at the
// end of the line), so each line is classified on its own.  That is what
// lets the editor recolour only the lines that are on screen.
#pragma once

#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

namespace awklex {

enum Kind {
    Plain,
    Keyword,   // if, while, print, function, ...
    Pattern,   // BEGIN, END, BEGINFILE, ENDFILE
    Builtin,   // length, substr, gsub, ...
    Variable,  // NR, FS, ENVIRON, ...
    String,
    Regex,
    Number,
    Comment,
    Field      // $1, $NF, $(...)'s dollar
};

struct Span {
    int start;
    int len;
    Kind kind;
};

inline bool isIdentStart(wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || c == L'_'; }
inline bool isIdentChar(wchar_t c) { return isIdentStart(c) || (c >= L'0' && c <= L'9'); }
inline bool isDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }

inline bool inList(const std::wstring& w, const wchar_t* const* list) {
    for (; *list; ++list)
        if (w == *list) return true;
    return false;
}

inline const wchar_t* const* keywordList() {
    static const wchar_t* const k[] = {L"function", L"func", L"if", L"else", L"while", L"for", L"do",
                                       L"switch", L"case", L"default", L"break", L"continue",
                                       L"next", L"nextfile", L"exit", L"return", L"delete", L"in",
                                       L"getline", L"print", L"printf", nullptr};
    return k;
}
inline const wchar_t* const* patternList() {
    static const wchar_t* const k[] = {L"BEGIN", L"END", L"BEGINFILE", L"ENDFILE", nullptr};
    return k;
}
inline const wchar_t* const* builtinList() {
    static const wchar_t* const k[] = {
        L"length",  L"substr",  L"index",    L"split",   L"sprintf",  L"sub",      L"gsub",
        L"match",   L"sin",     L"cos",      L"atan2",   L"exp",      L"log",      L"sqrt",
        L"int",     L"rand",    L"srand",    L"tolower", L"toupper",  L"system",   L"close",
        L"fflush",  L"gensub",  L"and",      L"or",      L"xor",      L"compl",    L"lshift",
        L"rshift",  L"strtonum", L"systime", L"strftime", L"mktime",  L"isarray",  L"typeof",
        L"asort",   L"asorti",  L"patsplit", nullptr};
    return k;
}
inline const wchar_t* const* variableList() {
    static const wchar_t* const k[] = {
        L"NF",      L"NR",          L"FNR",      L"FS",         L"OFS",     L"ORS",     L"RS",
        L"RT",      L"SUBSEP",      L"CONVFMT",  L"OFMT",       L"FILENAME", L"RSTART", L"RLENGTH",
        L"IGNORECASE", L"ARGIND",   L"ERRNO",    L"FPAT",       L"FIELDWIDTHS", L"ARGC", L"ARGV",
        L"ENVIRON", L"PROCINFO",    L"BINMODE",  L"LINT",       L"TEXTDOMAIN", nullptr};
    return k;
}

// Keywords after which an operand (and so possibly a regexp) comes next.
inline bool keywordTakesOperand(const std::wstring& w) {
    static const wchar_t* const k[] = {L"print", L"printf", L"return", L"case", L"in",
                                       L"if", L"while", L"do", L"else", nullptr};
    return inList(w, k);
}

// Classifies one line.  `s' need not be NUL-terminated; `n' is its length.
// Plain text gets no span.
inline void lexLine(const wchar_t* s, int n, std::vector<Span>& out) {
    out.clear();
    int i = 0;
    bool regexAllowed = true;  // a '/' here starts a regexp, not a division
    while (i < n) {
        const wchar_t c = s[i];
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
            ++i;
            continue;
        }
        if (c == L'#') {
            out.push_back(Span{i, n - i, Comment});
            return;
        }
        if (c == L'"') {
            int j = i + 1;
            while (j < n && s[j] != L'"') j += (s[j] == L'\\' && j + 1 < n) ? 2 : 1;
            if (j < n) ++j;  // the closing quote
            out.push_back(Span{i, j - i, String});
            i = j;
            regexAllowed = false;
            continue;
        }
        if (c == L'/' && regexAllowed) {
            // A regexp literal, if it closes on this line; '/' inside a
            // bracket expression does not end it.
            int j = i + 1;
            bool closed = false;
            while (j < n) {
                if (s[j] == L'\\' && j + 1 < n) {
                    j += 2;
                    continue;
                }
                if (s[j] == L'[') {
                    int k = j + 1;
                    if (k < n && s[k] == L'^') ++k;
                    if (k < n && s[k] == L']') ++k;
                    while (k < n && s[k] != L']') {
                        if (s[k] == L'[' && k + 1 < n && (s[k + 1] == L':' || s[k + 1] == L'.' || s[k + 1] == L'=')) {
                            const wchar_t kind = s[k + 1];
                            int m = k + 2;
                            while (m + 1 < n && !(s[m] == kind && s[m + 1] == L']')) ++m;
                            k = (m + 1 < n) ? m + 2 : n;
                            continue;
                        }
                        k += (s[k] == L'\\' && k + 1 < n) ? 2 : 1;
                    }
                    j = (k < n) ? k + 1 : n;
                    continue;
                }
                if (s[j] == L'/') {
                    closed = true;
                    ++j;
                    break;
                }
                ++j;
            }
            if (closed) {
                out.push_back(Span{i, j - i, Regex});
                i = j;
                regexAllowed = false;
                continue;
            }
            // No closing '/': it was an operator after all.
            ++i;
            regexAllowed = true;
            continue;
        }
        if (isDigit(c) || (c == L'.' && i + 1 < n && isDigit(s[i + 1]))) {
            int j = i;
            if (c == L'0' && i + 1 < n && (s[i + 1] == L'x' || s[i + 1] == L'X')) {
                j = i + 2;
                while (j < n && std::iswxdigit(s[j])) ++j;
            } else {
                while (j < n && (isDigit(s[j]) || s[j] == L'.')) ++j;
                if (j < n && (s[j] == L'e' || s[j] == L'E')) {
                    int k = j + 1;
                    if (k < n && (s[k] == L'+' || s[k] == L'-')) ++k;
                    if (k < n && isDigit(s[k])) {
                        j = k;
                        while (j < n && isDigit(s[j])) ++j;
                    }
                }
            }
            out.push_back(Span{i, j - i, Number});
            i = j;
            regexAllowed = false;
            continue;
        }
        if (c == L'$') {
            int j = i + 1;
            if (j < n && isDigit(s[j])) {
                while (j < n && isDigit(s[j])) ++j;
            } else if (j < n && isIdentStart(s[j])) {
                while (j < n && isIdentChar(s[j])) ++j;
            }
            out.push_back(Span{i, j - i, Field});
            i = j;
            regexAllowed = (j == i + 1);  // `$' alone: an operand follows
            continue;
        }
        if (isIdentStart(c)) {
            int j = i;
            while (j < n && isIdentChar(s[j])) ++j;
            const std::wstring w(s + i, s + j);
            Kind k = Plain;
            if (inList(w, patternList()))
                k = Pattern;
            else if (inList(w, keywordList()))
                k = Keyword;
            else if (inList(w, builtinList()))
                k = Builtin;
            else if (inList(w, variableList()))
                k = Variable;
            if (k != Plain) out.push_back(Span{i, j - i, k});
            regexAllowed = (k == Keyword && keywordTakesOperand(w));
            i = j;
            continue;
        }
        // Punctuation: after a closing bracket an operator comes next;
        // after anything else an operand (so a regexp is possible).
        regexAllowed = !(c == L')' || c == L']');
        ++i;
    }
}

// ------------------------------------------------------------ command lines

// Quotes one argument so that CommandLineToArgvW (and the C runtime of any
// Windows program) reads it back unchanged.
inline std::wstring quoteArg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring r = L"\"";
    for (size_t i = 0;; ++i) {
        size_t backslashes = 0;
        while (i < a.size() && a[i] == L'\\') {
            ++i;
            ++backslashes;
        }
        if (i == a.size()) {
            r.append(backslashes * 2, L'\\');  // they precede the closing quote
            break;
        }
        if (a[i] == L'"') {
            r.append(backslashes * 2 + 1, L'\\');
            r.push_back(L'"');
        } else {
            r.append(backslashes, L'\\');
            r.push_back(a[i]);
        }
    }
    r.push_back(L'"');
    return r;
}

// ------------------------------------------------------------ diagnostics

// The program line an interpreter's error message refers to, or -1.  Knows
// the forms used by mawk ("syntax error at line 3", "line 3: ..."), gawk
// ("prog.awk:3: ...", "cmd. line:3:") and the one-true-awk ("source line
// number 3").
inline int errorLine(const std::wstring& s) {
    auto number = [&s](size_t p) -> int {
        int v = 0;
        bool any = false;
        while (p < s.size() && isDigit(s[p]) && v < 100000000) {
            v = v * 10 + (s[p] - L'0');
            ++p;
            any = true;
        }
        return any ? v : -1;
    };
    size_t p = s.find(L".awk:");
    if (p != std::wstring::npos) {
        int v = number(p + 5);
        if (v > 0) return v;
    }
    p = s.find(L"cmd. line:");
    if (p != std::wstring::npos) {
        int v = number(p + 10);
        if (v > 0) return v;
    }
    static const wchar_t* const keys[] = {L" at line ", L"source line number ", L"line ", nullptr};
    for (const wchar_t* const* k = keys; *k; ++k) {
        const size_t len = std::wcslen(*k);
        for (p = s.find(*k); p != std::wstring::npos; p = s.find(*k, p + 1)) {
            // "line " must start a word: not the tail of "pipeline ".
            if (**k == L'l' && p > 0 && isIdentChar(s[p - 1])) continue;
            int v = number(p + len);
            if (v > 0) return v;
        }
    }
    return -1;
}

}  // namespace awklex
