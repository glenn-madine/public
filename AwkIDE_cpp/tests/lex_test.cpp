#include "../AwkLex.h"
#include <cstdio>
using namespace awklex;
static int fails = 0, total = 0;
static const char* kn(Kind k) { static const char* n[] = {"Plain","Keyword","Pattern","Builtin","Variable","String","Regex","Number","Comment","Field"}; return n[k]; }
static std::string render(const std::wstring& line) {
    std::vector<Span> sp; lexLine(line.c_str(), (int)line.size(), sp); std::string r;
    for (auto& s : sp) { r += kn(s.kind); r += "("; for (int i = 0; i < s.len; ++i) r += (char)line[s.start + i]; r += ") "; }
    if (!r.empty()) r.pop_back();
    return r;
}
static void lex(const wchar_t* line, const char* want) { ++total; std::string got = render(line); if (got != want) { ++fails; printf("FAIL lex: %ls\n  want: %s\n  got:  %s\n", line, want, got.c_str()); } }
static void q(const wchar_t* in, const wchar_t* want) { ++total; std::wstring got = quoteArg(in); if (got != want) { ++fails; printf("FAIL quote [%ls] -> [%ls] want [%ls]\n", in, got.c_str(), want); } }
static void el(const wchar_t* msg, int want) { ++total; int got = errorLine(msg); if (got != want) { ++fails; printf("FAIL errorLine [%ls] -> %d want %d\n", msg, got, want); } }
int main() {
    lex(L"BEGIN { print \"hi\" }", "Pattern(BEGIN) Keyword(print) String(\"hi\")");
    lex(L"$1 ~ /ab+c/ { n++ }", "Field($1) Regex(/ab+c/)");
    lex(L"x = a / b / c", "");
    lex(L"x = (a) / 2 / 4", "Number(2) Number(4)");
    lex(L"print /re/ ? 1 : 0 # note", "Keyword(print) Regex(/re/) Number(1) Number(0) Comment(# note)");
    lex(L"gsub(/[/]x/, \"y\")", "Builtin(gsub) Regex(/[/]x/) String(\"y\")");
    lex(L"/[[:alpha:]/]+/", "Regex(/[[:alpha:]/]+/)");
    lex(L"s = \"a\\\"b\" # c", "String(\"a\\\"b\") Comment(# c)");
    lex(L"s = \"#notcomment\"", "String(\"#notcomment\")");
    lex(L"x = 0x1F + 1.5e-3 + .5", "Number(0x1F) Number(1.5e-3) Number(.5)");
    lex(L"NR == 1 && $NF > 3", "Variable(NR) Number(1) Field($NF) Number(3)");
    lex(L"function f(a,   b) { return a / 2 }", "Keyword(function) Keyword(return) Number(2)");
    lex(L"$(i+1) / 2", "Field($) Number(1) Number(2)");
    lex(L"if (x ~ /y/) next", "Keyword(if) Regex(/y/) Keyword(next)");
    lex(L"a[i] / 2 / 3", "Number(2) Number(3)");
    lex(L"unterminated / here", "");
    lex(L"split($0, p, /,/)", "Builtin(split) Field($0) Regex(/,/)");
    lex(L"printf \"%d\\n\", NR", "Keyword(printf) String(\"%d\\n\") Variable(NR)");
    lex(L"x = \"unterminated", "String(\"unterminated)");
    lex(L"END{print length()}", "Pattern(END) Keyword(print) Builtin(length)");
    q(L"simple", L"simple"); q(L"", L"\"\""); q(L"a b", L"\"a b\"");
    q(L"C:\\Program Files\\x\\", L"\"C:\\Program Files\\x\\\\\"");
    q(L"say \"hi\"", L"\"say \\\"hi\\\"\""); q(L"a\\\\\"b", L"\"a\\\\\\\\\\\"b\""); q(L"\t", L"\"\t\"");
    q(L"C:\\no\\space", L"C:\\no\\space");
    el(L"mawk: syntax error at line 3: expected ')' (at newline)", 3);
    el(L"mawk: line 12: function `foo' called with space", 12);
    el(L"gawk: C:\\Users\\g\\AwkIDE_Storage\\run\\prog.awk:7: { print $ }", 7);
    el(L"gawk: cmd. line:2: error", 2);
    el(L"awk: syntax error at source line number 5", 5);
    el(L"mawk: division by zero", -1);
    el(L"mawk: line 3: division by zero", 3);
    el(L"mawk: line 14: warning: log: received negative argument -1", 14);
    el(L"mawk.exe: line 2: invalid regexp: unbalanced (: /(/", 2);
    el(L"mawk: cannot open file `x' for reading: No such file", -1);
    el(L"mawk: warning: command line argument `d' is a directory: skipped", -1);
    el(L"broken pipeline 4 x", -1);
    printf("%d/%d passed\n", total - fails, total);
    return fails != 0;
}
