// ============================================================================
//  COB64 - a COBOL compiler that writes 64-bit Microsoft Assembly (MASM)
//
//  Build (x64 Native Tools Command Prompt for VS):
//      cl /nologo /EHsc /std:c++17 /O2 COB64.cpp
//  Use:
//      COB64 PAYROLL.CBL        PAYROLL.CBL -> PAYROLL.EXE (PAYROLL.ASM is deleted afterwards)
//      COB64 -S PAYROLL.CBL     the same, but PAYROLL.ASM is kept
//      COB64 -A PAYROLL.CBL     stop after PAYROLL.ASM
//  ml64.exe and link.exe must be on the PATH, as they are in that prompt.
//
//  How it works: source lines -> tokens -> data description and statement
//  tree -> MASM. The run-time library was written in Pascal (COBRT.PAS) and
//  compiled to MASM with TPC64; it is stored at the end of this file, and only
//  the routines a program needs are copied into its .ASM file.
// ============================================================================
#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using std::string;
using std::vector;
typedef long long i64;

struct RtEntry { const char* name; const char* text; };
extern const RtEntry kRtProcs[];
extern const RtEntry kRtData[];

static string upper(string s) { for (char& c : s) c = (char)toupper((unsigned char)c); return s; }
static string lower(string s) { for (char& c : s) c = (char)tolower((unsigned char)c); return s; }
static string num(i64 v) { return std::to_string(v); }
static string dirOf(const string& p) { size_t i = p.find_last_of("/\\"); return i == string::npos ? "" : p.substr(0, i + 1); }
static string nameOf(const string& p) { size_t i = p.find_last_of("/\\"); return i == string::npos ? p : p.substr(i + 1); }

// ------------------------------------------------------------------ source --
struct SrcFile { string name; vector<string> lines; bool free = false; };
struct CompileError { string msg; const SrcFile* f; int line, col; };

enum class T { Eof, Word, Num, Str, Pic, Op, Dot };
struct Tok {
    T k = T::Eof; string s, raw;          // s: upper-case word, literal value, operator
    const SrcFile* f = nullptr; int line = 1, col = 1;
};
[[noreturn]] static void fail(const Tok& t, const string& m) { throw CompileError{ m, t.f, t.line, t.col }; }

static struct { bool asmOnly = false, keepAsm = false, run = false, keep = false, checks = true; int format = 0; vector<string> dirs; } opt;   // format: 0 detect, 1 fixed, 2 free
static int gLines = 0;

static SrcFile* loadFile(const string& p) {
    std::ifstream in(p, std::ios::binary); if (!in) return nullptr;
    std::stringstream ss; ss << in.rdbuf(); string t = ss.str();
    if (t.compare(0, 3, "\xEF\xBB\xBF") == 0) t.erase(0, 3);
    size_t z = t.find('\x1A'); if (z != string::npos) t.resize(z);
    SrcFile* f = new SrcFile; f->name = p; std::istringstream is(t); string l;
    while (std::getline(is, l)) {
        while (!l.empty() && l.back() == '\r') l.pop_back();
        string x; for (char c : l) if (c == '\t') do x += ' '; while (x.size() % 8); else x += c;
        f->lines.push_back(x);
    }
    gLines += (int)f->lines.size(); return f;
}
static SrcFile* findFile(const string& name, const string& from, const vector<string>& ext) {
    vector<string> dirs{ dirOf(from) }; dirs.insert(dirs.end(), opt.dirs.begin(), opt.dirs.end());
    for (const string& d : dirs) for (const string& e : ext) for (const string& n : { name + e, upper(name + e), lower(name + e) })
        if (SrcFile* f = loadFile(d + n)) return f;
    return nullptr;
}

// Turns source text into tokens. Fixed format uses columns 7-72, free format whole lines.
class Lexer {
    SrcFile* f; bool fixed; vector<Tok>& out;
    string s; vector<int> ln, cl;                        // characters with the line and column they came from
    size_t p = 0;
public:
    static bool comma;                                   // DECIMAL-POINT IS COMMA
    Lexer(SrcFile* file, vector<Tok>& o, bool fx) : f(file), fixed(fx), out(o) {}
    static bool looksFixed(const SrcFile* f) {
        for (const string& l : f->lines) {
            string u = upper(l); size_t a = u.find_first_not_of(" "); if (a == string::npos) continue;
            size_t q = u.find("FORMAT"); if (q != string::npos && (u.find(">>") != string::npos || u.find("$SET") != string::npos)) return u.find("FREE", q) == string::npos;
            if (l.size() > 6 && (l[6] == '*' || l[6] == '/')) return true;
            if (l.compare(a, 2, "*>") == 0 || l[a] == '*') { if (a < 6) return false; continue; }
            bool seq = true; for (size_t i = 0; i < 6 && i < l.size(); i++) if (l[i] != ' ' && !isdigit((unsigned char)l[i])) seq = false;
            return seq && a >= 6 ? true : seq && l.size() > 7 && isdigit((unsigned char)l[0]) && l[6] == ' ';
        }
        return false;
    }
    void run() {
        build(); while (next()) {}
    }
private:
    void add(char c, int line, int col) { s += c; ln.push_back(line); cl.push_back(col); }
    void build() {
        bool open = false; char q = 0;                   // inside a literal at the end of the previous line
        for (size_t i = 0; i < f->lines.size(); i++) {
            string l = f->lines[i]; int no = (int)i + 1; size_t a = 0, b = l.size();
            string u = upper(l); size_t n0 = u.find_first_not_of(" ");
            if (n0 != string::npos && (u.compare(n0, 2, ">>") == 0 || u.compare(n0, 4, "$SET") == 0)) {
                if (u.find("FORMAT") != string::npos) fixed = u.find("FREE") == string::npos; continue;
            }
            bool cont = false;
            if (fixed) {
                char ind = l.size() > 6 ? l[6] : ' ';
                if (ind == '*' || ind == '/' || ind == 'D' || ind == 'd' || ind == '$') continue;
                cont = ind == '-'; a = std::min<size_t>(7, l.size()); b = std::min<size_t>(72, l.size());
            }
            else if (n0 != string::npos && l[n0] == '*' ) continue;
            if (cont) {
                while (!s.empty() && s.back() == '\n') { s.pop_back(); ln.pop_back(); cl.pop_back(); }
                size_t k = a; while (k < b && l[k] == ' ') k++;
                if (open) { if (k < b && (l[k] == '\'' || l[k] == '"')) k++; }
                else while (!s.empty() && s.back() == ' ') { s.pop_back(); ln.pop_back(); cl.pop_back(); }
                a = k;
            }
            else { open = false; }
            for (size_t k = a; k < b; k++) {
                char c = l[k];
                if (open) { if (c == q) open = false; }
                else if (c == '\'' || c == '"') { open = true; q = c; }
                else if (c == '*' && k + 1 < b && l[k + 1] == '>') { b = k; break; }
                add(c, no, (int)k + 1);
            }
            if (open && fixed) for (size_t k = b; k < 72; k++) add(' ', no, (int)k + 1);       // a literal runs on to column 72
            add('\n', no, (int)b + 1);
        }
    }
    char at(size_t i) const { return i < s.size() ? s[i] : '\n'; }
    Tok mk(T k) const { Tok t; t.k = k; t.f = f; t.line = p < ln.size() ? ln[p] : (int)f->lines.size(); t.col = p < cl.size() ? cl[p] : 1; return t; }
    static bool wordCh(char c) { return isalnum((unsigned char)c) || c == '-' || c == '_'; }
    size_t tagAt(size_t i) const { if (at(i) != ':') return 0; size_t e = i + 1; while (wordCh(at(e))) e++; return e > i + 1 && at(e) == ':' ? e + 1 : 0; }    // :TAG: for COPY REPLACING
    bool next() {
        while (p < s.size()) {
            char c = s[p];
            if (isspace((unsigned char)c)) { p++; continue; }
            if ((c == ',' || c == ';') && !(comma && c == ',' && isdigit((unsigned char)at(p + 1)))) { p++; continue; }
            break;
        }
        if (p >= s.size()) return false;
        char c = s[p], dp = comma ? ',' : '.'; Tok t = mk(T::Op);
        if (c == '"' || c == '\'') { str(t, c); return true; }
        if ((c == 'X' || c == 'x' || c == 'Z' || c == 'z' || c == 'N' || c == 'n') && (at(p + 1) == '"' || at(p + 1) == '\'')) {
            bool hex = toupper((unsigned char)c) == 'X', z = toupper((unsigned char)c) == 'Z'; p++; str(t, s[p]); Tok& x = out.back();
            if (z) x.s += '\0';
            if (hex) { string r; if (x.s.size() % 2) fail(t, "a hexadecimal literal needs an even number of digits"); for (size_t i = 0; i < x.s.size(); i += 2) { char* e; string h = x.s.substr(i, 2); long v = strtol(h.c_str(), &e, 16); if (*e) fail(t, "bad hexadecimal literal"); r += (char)v; } x.s = r; }
            return true;
        }
        if (isdigit((unsigned char)c) || (c == dp && isdigit((unsigned char)at(p + 1)))) {
            size_t e = p; bool letter = false; while (wordCh(at(e))) { if (isalpha((unsigned char)at(e)) || at(e) == '_') letter = true; e++; }
            if (letter && c != dp) { word(t, e); return true; }
            e = p; while (isdigit((unsigned char)at(e))) e++;
            if (at(e) == dp && isdigit((unsigned char)at(e + 1))) { e++; while (isdigit((unsigned char)at(e))) e++; }
            t.k = T::Num; t.raw = s.substr(p, e - p); t.s = t.raw; for (char& x : t.s) if (x == ',') x = '.';
            if (t.s.find('.') != string::npos && (at(e) == 'E' || at(e) == 'e')) {   // 1.5E3: rewritten as an ordinary number
                size_t q = e + 1; bool neg = at(q) == '-'; if (neg || at(q) == '+') q++; size_t d = q; while (isdigit((unsigned char)at(q))) q++;
                if (q > d && q - d <= 2 && !wordCh(at(q))) { int x = atoi(s.substr(d, q - d).c_str()); size_t dot = t.s.find('.'); string g = t.s.substr(0, dot) + t.s.substr(dot + 1); i64 pos = (i64)dot + (neg ? -x : x); if (pos <= 0) { g = string((size_t)(1 - pos), '0') + g; pos = 1; } if (pos >= (i64)g.size()) g.append((size_t)(pos - (i64)g.size()), '0'); else g.insert((size_t)pos, "."); t.s = g; e = q; t.raw = s.substr(p, e - p); }
            }
            p = e; out.push_back(t); return true;
        }
        if (isalpha((unsigned char)c) || tagAt(p)) { size_t e = p; while (wordCh(at(e)) || tagAt(e)) e = tagAt(e) ? tagAt(e) : e + 1; word(t, e); return true; }
        if (c == '.') { t.k = T::Dot; t.s = "."; p++; out.push_back(t); return true; }
        static const char* two[] = { "**", "<=", ">=", "<>", "==" };
        for (const char* o : two) if (c == o[0] && at(p + 1) == o[1]) { t.s = o; p += 2; out.push_back(t); return true; }
        if (!strchr("()+-*/=<>:&", c)) fail(t, string("unexpected character '") + c + "'");
        t.s = string(1, c); p++; out.push_back(t); return true;
    }
    void str(Tok& t, char q) {
        t.k = T::Str; p++;
        for (;;) {
            if (p >= s.size() || s[p] == '\n') fail(t, "the literal has no closing quote");
            if (s[p] == q) { if (at(p + 1) == q) { t.s += q; p += 2; continue; } p++; break; }
            t.s += s[p++];
        }
        t.raw = t.s; out.push_back(t);
    }
    void word(Tok& t, size_t e) {
        while (e > p + 1 && s[e - 1] == '-') e--;
        t.k = T::Word; t.raw = s.substr(p, e - p); t.s = upper(t.raw); p = e; out.push_back(t);
        if (t.s != "PIC" && t.s != "PICTURE") return;
        for (;;) {                                       // the picture string is one token
            while (p < s.size() && isspace((unsigned char)s[p])) p++;
            if (upper(s.substr(p, 3)) == "IS " || upper(s.substr(p, 3)) == "IS\n") { p += 2; continue; }
            break;
        }
        Tok q = mk(T::Pic); size_t b = p; while (p < s.size() && !isspace((unsigned char)s[p])) p++;
        string x = s.substr(b, p - b); while (!x.empty() && (x.back() == '.' || x.back() == ',' || x.back() == ';')) { x.pop_back(); p--; }
        q.s = upper(x); q.raw = x; if (x.empty()) fail(q, "picture string expected"); out.push_back(q);
    }
};
bool Lexer::comma = false;

static vector<Tok> tokenize(SrcFile* f, int depth, int fixedHint);
struct Repl { vector<Tok> from, to; int mode = 0; };     // mode: 0 whole words, 1 LEADING, 2 TRAILING, 3 a :TAG: inside words
static void replaceIn(const vector<Tok>& c, const vector<Repl>& rep, vector<Tok>& r) {
    for (size_t k = 0; k < c.size();) {
        bool hit = false;
        for (const Repl& q : rep) {
            size_t n = q.from.size(); if (!n) continue;
            if (q.mode) {
                if (c[k].k != T::Word && c[k].k != T::Pic) continue; const string& a = q.from[0].s; string w = c[k].s, b = q.to.empty() ? string() : q.to[0].s; bool any = false;
                if (q.mode == 1) { if (w.size() > a.size() && w.compare(0, a.size(), a) == 0) { w = b + w.substr(a.size()); any = true; } }
                else if (q.mode == 2) { if (w.size() > a.size() && w.compare(w.size() - a.size(), a.size(), a) == 0) { w = w.substr(0, w.size() - a.size()) + b; any = true; } }
                else for (size_t z = 0; (z = w.find(a, z)) != string::npos; z += b.size()) { w.replace(z, a.size(), b); any = true; }
                if (!any) continue; if (q.mode == 3 && c[k].s == a && !q.to.empty()) { for (Tok x : q.to) { x.f = c[k].f; x.line = c[k].line; x.col = c[k].col; r.push_back(x); } k++; hit = true; break; }
                Tok x = c[k++]; x.s = x.raw = w; r.push_back(x); hit = true; break;
            }
            if (k + n > c.size()) continue; bool same = true;
            for (size_t m = 0; m < n; m++) if (c[k + m].k != q.from[m].k || c[k + m].s != q.from[m].s) same = false;
            if (!same) continue;
            for (Tok x : q.to) { x.f = c[k].f; x.line = c[k].line; x.col = c[k].col; r.push_back(x); } k += n; hit = true; break;
        }
        if (!hit) r.push_back(c[k++]);
    }
}
static void replPairs(const vector<Tok>& t, size_t& i, vector<Repl>& rep, const Tok& at) {
    auto text = [&](vector<Tok>& v) {
        if (i < t.size() && t[i].k == T::Op && t[i].s == "==") { i++; while (i < t.size() && !(t[i].k == T::Op && t[i].s == "==")) v.push_back(t[i++]); i++; }
        else if (i < t.size()) v.push_back(t[i++]);
    };
    while (i < t.size() && t[i].k != T::Dot) {
        Repl q; if (t[i].s == "LEADING" && t[i].k == T::Word) { q.mode = 1; i++; } else if (t[i].s == "TRAILING" && t[i].k == T::Word) { q.mode = 2; i++; }
        text(q.from); if (i >= t.size() || t[i].s != "BY") fail(at, "BY expected after REPLACING"); i++; text(q.to);
        if (!q.mode && q.from.size() == 1 && q.from[0].k == T::Word && q.from[0].s.find(':') != string::npos) q.mode = 3;
        if (q.mode && q.from.empty()) fail(at, "text to replace expected"); rep.push_back(q);
    }
}
// COPY name [REPLACING ==a== BY ==b== ...].   REPLACE ==a== BY ==b== ... .   REPLACE OFF.
static void expandCopies(vector<Tok>& t, int depth, int fixedHint) {
    vector<Tok> r;
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i].k != T::Word || t[i].s != "COPY") { r.push_back(t[i]); continue; }
        Tok at = t[i++]; if (depth > 20) fail(at, "COPY nested too deeply");
        if (i >= t.size() || (t[i].k != T::Word && t[i].k != T::Str)) fail(at, "COPY needs a name");
        string name = t[i].raw; i++;
        if (i + 1 < t.size() && (t[i].s == "OF" || t[i].s == "IN")) i += 2;
        if (i < t.size() && t[i].s == "SUPPRESS") i++;
        vector<Repl> rep; if (i < t.size() && t[i].s == "REPLACING") { i++; replPairs(t, i, rep, at); }
        if (i >= t.size() || t[i].k != T::Dot) fail(at, "COPY must end with a period");
        SrcFile* f = findFile(name, at.f->name, { "", ".CPY", ".CBL", ".COB", ".cpy", ".cbl", ".cob" });
        if (!f) fail(at, "copy file " + name + " not found");
        replaceIn(tokenize(f, depth + 1, fixedHint), rep, r);
    }
    t.swap(r); if (depth) return;
    bool any = false; for (const Tok& q : t) if (q.k == T::Word && q.s == "REPLACE") any = true; if (!any) return;
    vector<Tok> out, part; vector<Repl> rep; 
    for (size_t i = 0; i <= t.size(); i++) {
        bool end = i == t.size(); if (!end && !(t[i].k == T::Word && t[i].s == "REPLACE")) { part.push_back(t[i]); continue; }
        replaceIn(part, rep, out); part.clear(); if (end) break; Tok at = t[i++]; rep.clear(); if (i < t.size() && t[i].s == "OFF") i++; else replPairs(t, i, rep, at);
    }
    t.swap(out);
}
static vector<Tok> tokenize(SrcFile* f, int depth, int fixedHint) {
    vector<Tok> t; bool fx = opt.format ? opt.format == 1 : depth && fixedHint >= 0 ? fixedHint == 1 : Lexer::looksFixed(f); f->free = !fx;
    for (const string& l : f->lines) { string u = upper(l); size_t q = u.find("DECIMAL-POINT"); if (q != string::npos && u.find("COMMA", q) != string::npos && !(l.size() > 6 && l[6] == '*')) Lexer::comma = true; }
    Lexer(f, t, fx).run(); expandCopies(t, depth, fx ? 1 : 0); return t;
}

// -------------------------------------------------------- data description --
struct Ex; struct Item; struct Prog; struct FileD;
enum class U { Display, Comp, Comp5, Pack, Float, Double, Index, Pointer };
struct Lit { bool isNum = false; string s; int scale = 0; bool neg = false, all = false; int fig = 0; };   // fig: 1 zero 2 space 3 high 4 low 5 quote
struct Cond { string name; Item* of = nullptr; vector<std::pair<Lit, Lit>> v; vector<bool> thru; bool hasFalse = false; Lit falseV; };
struct Item {
    string name; int level = 0; Tok at; Item* parent = nullptr; vector<Item*> kids; vector<Cond*> conds;
    U usage = U::Display; bool usageSet = false; string pic, picx;
    int kind = 0;                                        // as in COBRT.PAS: 0 alnum 1 display 2 binary 3 packed 4/5 float 6 numeric edited 7 alnum edited 9 group
    int digits = 0, scale = 0; bool sign = false, lead = false, sep = false, blankZ = false, just = false, native = false;
    i64 off = 0, size = 0; int occurs = 0, occMin = 0; Item* dep = nullptr; string depName; vector<string> idx; vector<std::pair<string, bool>> keys;
    Item* redef = nullptr; bool hasValue = false, global = false, external = false, byValue = false, isPtr = false, based = false; Lit value;
    Item* root = nullptr; string label; bool linkage = false; Prog* prog = nullptr; bool isIndex = false;
    FileD* file = nullptr; string reg;                   // reg: a run-time variable such as RETURN-CODE
    bool group() const { return kind == 9; }
    bool numeric() const { return kind >= 1 && kind <= 5; }
    i64 total() const { return size * (occurs ? occurs : 1); }
};
struct Key { string name; Item* it = nullptr; bool dup = false; };
struct FileD { bool global = false; vector<string> reports;
    string name, label; Tok at; bool sd = false, optional = false, lineSeq = false; int org = 0, access = 0; i64 recLen = 0, minLen = 0;
    bool assignLit = false; string assign; Item* assignIt = nullptr; Tok assignAt; string status; vector<Key> keys; string relKey, varDep; Item* statusIt = nullptr, * relIt = nullptr, * varIt = nullptr; vector<Item*> recs; int decl = -1;
};

// ------------------------------------------------- expressions, statements --
enum class X { Num, Str, Fig, Ref, Neg, Bin, Func, Tmp, Len, Addr };    // Addr: ADDRESS OF a[0], or ENTRY fn
struct Ex { X k; Tok at; Lit l; Item* it = nullptr; vector<Ex*> subs; Ex* rp = nullptr, * rl = nullptr; vector<Ex*> a; char op = 0; string fn; int tmp = 0, td = 0, ts = 0; };
enum class C { Rel, Num, Alpha, Upper, Lower, Class, Sign, And, Or, Not, True, Code };
struct Cn { C k; Tok at; string chars; Ex* l = nullptr, * r = nullptr; int op = 0; Cn* a = nullptr, * b = nullptr; };   // op: 0 = 1 <> 2 < 3 <= 4 > 5 >=
struct SField { Tok at; int flags = 0, lh = 0, ch = 0, div = 0; Ex* l = nullptr, * c = nullptr, * fg = nullptr, * bg = nullptr, * src = nullptr, * dst = nullptr; Item* buf = nullptr; };   // an item of a screen
struct Para { string name, label; int id = 0; bool section = false, exits = false, altered = false; int sect = -1; Tok at; int first = 0, last = 0; };
struct St;
typedef vector<St*> Body;
struct St {
    string k; Tok at; vector<Ex*> e, t; vector<bool> flag; Cn* c = nullptr; vector<Cn*> cs; vector<Body> b; int n = 0, m = 0; bool f1 = false, f2 = false, f3 = false;
    string s, s2; FileD* file = nullptr; vector<St*> sub; vector<FileD*> files, files2; vector<std::pair<Item*, bool>> keys; Prog* prog = nullptr;
    vector<SField> scr; string p1, p2, p3, p4; Tok pat1, pat2;               // paragraph names
};
struct Sentence { Body b; int para = 0; };
struct Prog {
    string name, label; Tok at; Prog* outer = nullptr; bool initial = false, main = false; vector<Item*> all, top; vector<FileD*> files; std::multimap<string, Item*> names; std::multimap<string, Cond*> conds;
    vector<Item*> params; vector<Para> paras; vector<Sentence> body; std::map<string, string> mnem, classes; int declEnd = -1; bool reportsDone = false; vector<SField> screen; std::map<string, std::pair<size_t, size_t>> screens; vector<Item*> hidden; string crt;
};
static vector<Prog*> gProgs;
static char gCur = '$';

// ------------------------------------------------------------------ parser --
static const std::set<string>& verbs() {
    static const std::set<string> v = { "ACCEPT","ADD","ALLOCATE","ALTER","CALL","CANCEL","CLOSE","COMPUTE","CONTINUE","DELETE","DISPLAY","DIVIDE","EVALUATE","EXIT","FREE","GO","GENERATE","GOBACK","IF","INITIALIZE","INITIATE","INSPECT",
        "MERGE","MOVE","MULTIPLY","NEXT","OPEN","PERFORM","READ","RELEASE","RETURN","REWRITE","SEARCH","SET","SORT","START","STOP","STRING","SUBTRACT","SUPPRESS","TERMINATE","UNSTRING","WRITE" };
    return v;
}
struct FnInfo { char type; int code; int lo, hi; };      // type: 1 one number, n several numbers, s text, x special number
static const std::map<string, FnInfo>& functions() {
    static const std::map<string, FnInfo> f = {
        {"ABS",{'1',1,1,1}},{"INTEGER",{'1',2,1,1}},{"INTEGER-PART",{'1',3,1,1}},{"FRACTION-PART",{'1',4,1,1}},{"SQRT",{'1',5,1,1}},{"SIN",{'1',6,1,1}},{"COS",{'1',7,1,1}},{"TAN",{'1',8,1,1}},
        {"ATAN",{'1',9,1,1}},{"ASIN",{'1',10,1,1}},{"ACOS",{'1',11,1,1}},{"LOG",{'1',12,1,1}},{"LOG10",{'1',13,1,1}},{"EXP",{'1',14,1,1}},{"EXP10",{'1',15,1,1}},{"FACTORIAL",{'1',20,1,1}},
        {"INTEGER-OF-DATE",{'1',21,1,1}},{"DATE-OF-INTEGER",{'1',22,1,1}},{"INTEGER-OF-DAY",{'1',23,1,1}},{"DAY-OF-INTEGER",{'1',24,1,1}},
        {"MAX",{'n',0,1,30}},{"MIN",{'n',1,1,30}},{"SUM",{'n',2,1,30}},{"MEAN",{'n',3,1,30}},{"MOD",{'n',4,2,2}},{"REM",{'n',5,2,2}},{"ORD-MAX",{'n',6,1,30}},{"ORD-MIN",{'n',7,1,30}},{"RANGE",{'n',8,1,30}},{"MEDIAN",{'n',9,1,30}},
        {"LENGTH",{'x',0,1,1}},{"BYTE-LENGTH",{'x',0,1,1}},{"ORD",{'x',1,1,1}},{"NUMVAL",{'x',2,1,1}},{"NUMVAL-C",{'x',2,1,2}},{"RANDOM",{'x',3,0,1}},{"PI",{'x',4,0,0}},{"E",{'x',5,0,0}},
        {"UPPER-CASE",{'s',0,1,1}},{"LOWER-CASE",{'s',1,1,1}},{"REVERSE",{'s',2,1,1}},{"TRIM",{'s',3,1,1}},{"CHAR",{'s',4,1,1}},{"CURRENT-DATE",{'s',5,0,0}},{"CONCATENATE",{'s',6,1,30}},{"CONCAT",{'s',6,1,30}} };
    return f;
}

class Parser {
    vector<Tok> t; size_t p = 0; Prog* P = nullptr;
public:
    int errors = 0;
    static void report(const CompileError& x) {
        std::cerr << (x.f ? x.f->name : string("?")) << "(" << x.line << "): Error: " << x.msg << ".\n";
        if (x.f && x.line >= 1 && x.line <= (int)x.f->lines.size()) std::cerr << x.f->lines[(size_t)x.line - 1] << "\n" << string((size_t)std::max(0, x.col - 1), ' ') << "^\n";
        if (x.f && !x.f->free) for (int n = x.line; n >= 1 && n >= x.line - 1; n--) if (n <= (int)x.f->lines.size()) { const string& l = x.f->lines[(size_t)n - 1]; if (l.size() > 72 && l[6 < l.size() ? 6 : 0] != '*' && l.find_first_not_of(" 0123456789", 72) != string::npos) { std::cerr << "(Line " << n << " goes past column 72, and fixed format ignores that part: \"" << l.substr(72) << "\")\n"; break; } }
    }
    void parseFile(SrcFile* f) {
        t = tokenize(f, 0, -1); Tok e; e.f = f; e.line = std::max(1, (int)f->lines.size()); e.col = 1; t.push_back(e); p = 0;
        while (tk().k != T::Eof) { program(nullptr); if (errors) return; }
    }
private:
    // ---- tokens
    const Tok& tk(size_t n = 0) const { return t[std::min(p + n, t.size() - 1)]; }
    bool is(const char* w, size_t n = 0) const { return tk(n).k == T::Word && tk(n).s == w; }
    bool op(const char* o, size_t n = 0) const { return tk(n).k == T::Op && tk(n).s == o; }
    bool acc(const char* w) { if (is(w)) { p++; return true; } return false; }
    bool accOp(const char* o) { if (op(o)) { p++; return true; } return false; }
    [[noreturn]] void err(const string& m) const { fail(tk(), m + (tk().k == T::Eof ? ", but the source ends here" : "")); }
    void need(const char* w) { if (!acc(w)) err(string(w) + " expected"); }
    void needOp(const char* o) { if (!accOp(o)) err(string("\"") + o + "\" expected"); }
    void dot() { if (tk().k == T::Dot) { p++; return; } err("a period is expected"); }
    Tok word(const char* what) { if (tk().k != T::Word) err(string(what) + " expected"); return t[p++]; }
    void skipDots() { while (tk().k == T::Dot) p++; }
    bool division(const char* d) const { return is(d) && is("DIVISION", 1); }

    // ---------------------------------------------------------- divisions --
    void guard(const std::function<void()>& f) {           // report an error and carry on after the next period
        inArgs = false;
        size_t start = p;
        try { f(); }
        catch (const CompileError& x) { report(x); if (++errors >= 15) throw 1; if (p == start) p++; while (tk().k != T::Eof && tk().k != T::Dot) p++; if (tk().k == T::Dot) p++; }
    }
    void program(Prog* outer) {
        Prog* g = new Prog; Prog* saved = P; P = g; g->outer = outer; g->at = tk();
        if (is("IDENTIFICATION") || is("ID")) { p++; need("DIVISION"); dot(); }
        need("PROGRAM-ID"); if (tk().k == T::Dot) p++;
        Tok n = tk(); if (n.k != T::Word && n.k != T::Str && n.k != T::Num) err("program name expected"); p++; g->name = upper(n.raw); g->at = n; acc("IS");
        if (acc("INITIAL")) g->initial = true; if (acc("COMMON") || acc("RECURSIVE")) {} acc("PROGRAM"); if (tk().k == T::Dot) p++;
        for (Prog* q : gProgs) if (q->name == g->name) fail(n, "there are two programs named " + g->name);
        string l; for (char c : g->name) l += isalnum((unsigned char)c) ? c : '_'; g->label = "G_" + l; g->main = gProgs.empty(); gProgs.push_back(g);
        static const std::set<string> rem = { "AUTHOR","INSTALLATION","DATE-WRITTEN","DATE-COMPILED","SECURITY","REMARKS" };
        while (tk().k == T::Word && rem.count(tk().s)) {    // comment paragraphs run to the next header
            int line = tk().line; p++; while (tk().k != T::Eof && tk().line == line) p++;
            while (tk().k != T::Eof && !(tk().k == T::Word && (rem.count(tk().s) || division("ENVIRONMENT") || division("DATA") || division("PROCEDURE")))) p++;
        }
        builtin();
        if (division("ENVIRONMENT")) environment();
        if (division("DATA")) dataDivision();
        else layoutFiles();
        if (division("PROCEDURE")) procedure();
        else if (tk().k != T::Eof && !is("END") && !is("IDENTIFICATION") && !is("ID") && !is("PROGRAM-ID")) err("PROCEDURE DIVISION expected");
        while (is("IDENTIFICATION") || is("ID") || is("PROGRAM-ID")) { if (outer == nullptr && !endsLater(g->name)) break; program(g); }
        if (is("END") && is("PROGRAM", 1)) {
            p += 2; Tok e = tk(); if (upper(e.raw) != g->name) fail(e, "END PROGRAM " + g->name + " expected"); p++; dot();
        }
        P = saved;
    }
    bool endsLater(const string& n) const { for (size_t i = p; i + 2 < t.size(); i++) if (t[i].k == T::Word && t[i].s == "END" && t[i + 1].s == "PROGRAM" && upper(t[i + 2].raw) == n) return true; return false; }
    void builtin() {
        auto reg = [&](const char* n, const char* l, int dig) { Item* i = new Item; i->name = n; i->reg = l; i->label = l; i->kind = 2; i->digits = dig; i->sign = true; i->native = false; i->usage = U::Comp5; i->size = 4; i->level = 77; i->root = i; i->prog = P; i->external = true; P->names.insert({ n, i }); };
        reg("RETURN-CODE", "RV_ReturnCode", 9); reg("TALLY", "RV_Tally", 5);
    }
    void environment() {
        p += 2; dot();
        while (!division("DATA") && !division("PROCEDURE") && tk().k != T::Eof) {
            if (is("SELECT")) { guard([&] { select(); }); continue; }
            if (is("DECIMAL-POINT")) { p++; acc("IS"); need("COMMA"); continue; }
            if (is("CURRENCY")) { p++; acc("SIGN"); acc("IS"); if (tk().k != T::Str || tk().s.size() != 1) err("a one-character literal is expected"); gCur = tk().s[0]; p++; continue; }
            if (is("CLASS") && tk(1).k == T::Word) { guard([&] { className(); }); continue; }
            if (is("SYMBOLIC")) { guard([&] { symbolic(); }); continue; }
            if (is("CRT") && is("STATUS", 1)) { p += 2; acc("IS"); P->crt = word("data name").s; continue; }
            if (is("CURSOR")) err("CURSOR IS is not supported");
            if (is("C01") || is("CSP")) { p++; acc("IS"); if (tk().k == T::Word) P->mnem[t[p++].s] = "PAGE"; continue; }
            p++;
        }
    }
    void className() {                                    // CLASS name IS "A" THRU "F" "x" ...
        p++; string n = word("class name").s, c; acc("IS"); auto one = [&] { if (tk().k == T::Num) { int v = atoi(t[p++].s.c_str()); if (v < 1 || v > 256) fail(t[p - 1], "a character number is 1 to 256"); return string(1, (char)(v - 1)); } if (tk().k != T::Str) err("a literal is expected"); return t[p++].s; };
        while (tk().k == T::Str || tk().k == T::Num) { string a = one(); if (acc("THRU") || acc("THROUGH")) { string b = one(); if (a.size() != 1 || b.size() != 1) err("THRU needs one-character literals"); for (int x = (unsigned char)a[0]; x <= (unsigned char)b[0]; x++) c += (char)x; } else c += a; }
        if (c.empty()) err("a literal is expected"); P->classes[n] = c;
    }
    void symbolic() {                                     // SYMBOLIC CHARACTERS name ... IS number ...
        p++; acc("CHARACTERS"); acc("CHARACTER"); vector<Tok> n; while (tk().k == T::Word && !is("IS") && !is("ARE")) n.push_back(t[p++]); if (!acc("IS")) acc("ARE"); for (const Tok& q : n) { if (tk().k != T::Num) err("a character number is expected"); int v = atoi(tk().s.c_str()); if (v < 1 || v > 256) err("a character number is 1 to 256"); Tok x = t[p++]; x.k = T::Str; x.s = x.raw = string(1, (char)(v - 1)); replaceName(q.s, { x }); }
    }
    void replaceName(const string& name, const vector<Tok>& v) {
        vector<Tok> r(t.begin(), t.begin() + (long)p); bool on = true;
        for (size_t i = p; i < t.size(); i++) { if (t[i].k == T::Word && t[i].s == "PROGRAM-ID") on = false; if (!on || t[i].k != T::Word || t[i].s != name) { r.push_back(t[i]); continue; } for (Tok x : v) { x.f = t[i].f; x.line = t[i].line; x.col = t[i].col; r.push_back(x); } }
        t.swap(r);
    }
    void select() {
        p++; FileD* f = new FileD; if (acc("OPTIONAL")) f->optional = true; f->at = tk(); f->name = word("file name").s; f->label = "FD_" + num((i64)gProgs.size()) + "_" + id(f->name);
        for (FileD* q : P->files) if (q->name == f->name) fail(f->at, "file " + f->name + " is already selected");
        while (tk().k != T::Dot) {
            if (acc("ASSIGN")) {
                acc("TO"); static const std::set<string> dev = { "DISK","EXTERNAL","DYNAMIC","PRINTER","KEYBOARD","LINE","ADVANCING","FILE","SYSTEM" };
                while (tk().k == T::Word && dev.count(tk().s) && (tk(1).k == T::Str || tk(1).k == T::Word) && !is("ORGANIZATION", 1) && !is("FILE", 1) && !is("ACCESS", 1) && !is("LINE", 1)) p++;
                f->assignAt = tk(); if (tk().k == T::Str) { f->assignLit = true; f->assign = tk().s; p++; } else f->assign = word("file assignment").raw;
            }
            else if (acc("ORGANIZATION") || is("SEQUENTIAL") || is("INDEXED") || is("RELATIVE") || is("LINE")) {
                acc("IS"); if (is("RELATIVE") && (is("KEY", 1) || (is("IS", 1)) || tk(1).k == T::Word) && !is("ACCESS", 1) && !is("FILE", 1) && !is("STATUS", 1)) { p++; acc("KEY"); acc("IS"); f->relKey = word("data name").s; f->org = 2; continue; }
                if (acc("LINE")) { need("SEQUENTIAL"); f->org = 1; } else if (acc("SEQUENTIAL")) f->org = 0; else if (acc("INDEXED")) f->org = 3; else if (acc("RELATIVE")) f->org = 2; else if (acc("RECORD")) { acc("BINARY"); need("SEQUENTIAL"); f->org = 0; } else err("file organization expected");
            }
            else if (acc("ACCESS")) { acc("MODE"); acc("IS"); if (acc("SEQUENTIAL")) f->access = 0; else if (acc("RANDOM")) f->access = 1; else if (acc("DYNAMIC")) f->access = 2; else err("SEQUENTIAL, RANDOM or DYNAMIC expected"); if (f->org == 2 && tk().k == T::Word && !is("FILE") && !is("STATUS") && !is("ORGANIZATION") && !is("RELATIVE") && !is("RECORD")) f->relKey = word("data name").s; }
            else if (is("RECORD") || is("ALTERNATE")) {
                bool alt = acc("ALTERNATE"); acc("RECORD"); if (acc("DELIMITER")) { acc("IS"); p++; continue; } acc("KEY"); acc("IS"); Key k; k.name = word("key name").s; if (is("OF") || is("IN")) p += 2;
                if (acc("WITH")) {} if (acc("DUPLICATES")) { k.dup = true; acc("ALLOWED"); } if (alt) f->keys.push_back(k); else f->keys.insert(f->keys.begin(), k);
            }
            else if (is("FILE") || is("STATUS")) { acc("FILE"); need("STATUS"); acc("IS"); f->status = word("data name").s; if (is("OF") || is("IN")) p += 2; }
            else if (acc("RESERVE")) { p++; if (is("AREA") || is("AREAS")) p++; }
            else if (acc("PADDING")) { acc("CHARACTER"); acc("IS"); p++; }
            else if (acc("LOCK")) { acc("MODE"); acc("IS"); p++; }
            else if (acc("SHARING")) { acc("WITH"); while (is("ALL") || is("NO") || is("READ") || is("OTHER") || is("ONLY")) p++; }
            else err("\"" + tk().raw + "\" is not a SELECT clause that COB64 knows");
        }
        dot(); if (f->assign.empty()) { f->assign = f->name; f->assignLit = true; } P->files.push_back(f);
    }
public:
    static string id(const string& n) { string r; for (char c : n) r += isalnum((unsigned char)c) ? c : '_'; return r; }
private:
    void dataDivision() {
        p += 2; dot();
        while (!division("PROCEDURE") && tk().k != T::Eof && !(is("END") && is("PROGRAM", 1)) && !is("IDENTIFICATION") && !is("PROGRAM-ID")) {
            if (is("FILE") && is("SECTION", 1)) { p += 2; dot(); while (is("FD") || is("SD")) fileDesc(); }
            else if ((is("WORKING-STORAGE") || is("LOCAL-STORAGE")) && is("SECTION", 1)) { p += 2; dot(); records(nullptr, false); }
            else if (is("LINKAGE") && is("SECTION", 1)) { p += 2; dot(); records(nullptr, true); }
            else if (is("REPORT") && is("SECTION", 1)) reportSection();
            else if (is("SCREEN") && is("SECTION", 1)) screenSection();
            else if (is("SCREEN") || is("REPORT") || is("COMMUNICATION")) err("the " + tk().s + " SECTION is not supported");
            else err("a DATA DIVISION section is expected");
        }
        layoutFiles();
    }
    void fileDesc() {
        bool sd = is("SD"); p++; Tok n = word("file name"); FileD* f = nullptr; for (FileD* q : P->files) if (q->name == n.s) f = q;
        if (!f) fail(n, n.s + " has no SELECT entry"); f->sd = sd;
        guard([&] {
            while (tk().k != T::Dot) {
                if (acc("RECORD")) {
                    acc("IS"); if (acc("VARYING")) { acc("IN"); acc("SIZE"); acc("FROM"); if (tk().k == T::Num) { f->minLen = atoll(tk().s.c_str()); p++; } if (acc("TO")) p++; acc("CHARACTERS"); if (acc("DEPENDING")) { acc("ON"); f->varDep = word("data name").s; } continue; }
                    acc("CONTAINS"); if (tk().k == T::Num) { i64 a = atoll(tk().s.c_str()); p++; if (acc("TO")) { f->minLen = a; p++; } } acc("CHARACTERS"); continue;
                }
                if (is("GLOBAL")) { p++; f->global = true; continue; }
                if (is("REPORT") || is("REPORTS")) { p++; if (!acc("IS")) acc("ARE"); do f->reports.push_back(word("report name").s); while (tk().k == T::Word && !is("RECORD") && !is("LABEL") && !is("BLOCK") && !is("DATA")); continue; }
                if (tk().k == T::Eof || is("01")) err("the FD entry needs a period"); p++;
            }
            dot();
        });
        size_t before = P->top.size(); records(f, false);
        for (size_t i = before; i < P->top.size(); i++) { f->recs.push_back(P->top[i]); f->recLen = std::max(f->recLen, P->top[i]->size); }
        if (f->recs.empty() && f->reports.empty()) fail(n, "file " + n.s + " has no record description");
        for (Item* r : f->recs) setRoot(r, f->recs[0]->root, 0);
    }
    static void setRoot(Item* i, Item* root, i64) { i->root = root; for (Item* k : i->kids) setRoot(k, root, 0); }

    // level numbers, names and clauses; builds the tree and the layout
    void records(FileD* f, bool linkage) {
        vector<Item*> stack; static int filler = 0;
        auto finish = [&] { if (!stack.empty()) { Item* r = stack[0]; stack.clear(); size_t e = p; try { layout(r, 0); fixNames(r); } catch (const CompileError& x) { report(x); errors++; p = e; } } };
        while (tk().k == T::Num && (tk(1).k == T::Word || tk(1).k == T::Dot)) {
            guard([&] {
                Tok lv = tk(); int level = atoi(lv.s.c_str()); p++;
                if (level == 78 || (level == 1 && is("CONSTANT", 1))) { constant(); return; }
                if (!((level >= 1 && level <= 49) || level == 66 || level == 77 || level == 88)) fail(lv, "level number must be 01 to 49, 66, 77, 78 or 88");
                if (level == 88) { if (stack.empty() && P->top.empty()) fail(lv, "88 needs an item before it"); condEntry(stack.empty() ? P->top.back() : stack.back()); return; }
                if (level == 66) { renames(stack); return; }
                Item* i = new Item; i->level = level; i->at = lv; i->prog = P; i->linkage = linkage; i->file = f; if (f && f->global) i->global = true;
                if (level == 1 || level == 77) finish();
                else { while (!stack.empty() && stack.back()->level >= level) stack.pop_back(); if (stack.empty()) fail(lv, "level " + lv.s + " has no group above it"); }
                static const std::set<string> cl = { "PIC","PICTURE","REDEFINES","VALUE","VALUES","USAGE","OCCURS","COMP","BINARY","DISPLAY","INDEX","COMP-1","COMP-2","COMP-3","COMP-4","COMP-5","PACKED-DECIMAL","COMPUTATIONAL","SIGN","IS","GLOBAL","EXTERNAL","POINTER","PROCEDURE-POINTER","PROGRAM-POINTER","BASED" };
                if (tk().k == T::Word && !cl.count(tk().s)) { i->at = tk(); i->name = t[p++].s; }
                if (i->name == "FILLER") i->name.clear();
                if (level == 1 || level == 77) { i->root = i; i->label = (linkage ? "LK_" : f ? "R_" : "W_") + (gProgs.size() > 1 ? num((i64)gProgs.size()) + "_" : string()) + (i->name.empty() ? "FILLER_" + num(++filler) : id(i->name)); for (Item* q : P->top) if (!i->name.empty() && q->label == i->label) i->label += "_" + num(++filler); P->top.push_back(i); }
                else { i->parent = stack.back(); i->root = i->parent->root; if (!i->parent->pic.empty()) fail(i->at, i->parent->name + " has a PICTURE, so it cannot be a group"); i->parent->kids.push_back(i); }
                stack.push_back(i); P->all.push_back(i);
                clauses(i); dot();
                if (!i->name.empty()) P->names.insert({ i->name, i });
                for (const string& x : i->idx) { Item* q = new Item; q->name = x; q->level = 77; q->at = i->at; q->kind = 2; q->digits = 9; q->sign = true; q->native = true; q->usage = U::Index; q->isIndex = true; q->size = 4; q->root = q; q->prog = P; q->label = "X_" + (gProgs.size() > 1 ? num((i64)gProgs.size()) + "_" : string()) + id(x); q->hasValue = true; q->value.isNum = true; q->value.s = "1"; P->names.insert({ x, q }); P->top.push_back(q); }
            });
            if (!stack.empty() && !stack[0]->idx.empty()) {}
        }
        finish();
    }
    void renames(vector<Item*>& stack) {
        if (stack.empty()) err("66 needs a record before it");
        Item* r = stack[0]; size_t n0 = r->kids.size(); (void)n0; Item* i = new Item; i->level = 66; i->at = tk(); i->name = word("data name").s; i->prog = P; need("RENAMES"); string a = word("data name").s, b = a; if (acc("THRU") || acc("THROUGH")) b = word("data name").s; dot();
        i->depName = a; i->pic = ""; i->picx = b; i->root = r->root; i->parent = nullptr; i->kind = 9; pend66.push_back({ i, r });
    }
    vector<std::pair<Item*, Item*>> pend66;
    static Item* inTree(Item* r, const string& n) { if (r->name == n) return r; for (Item* k : r->kids) if (Item* q = inTree(k, n)) return q; return nullptr; }
    void fixNames(Item* r) {
        for (auto& q : pend66) if (q.second == r) { Item* a = inTree(r, q.first->depName), * b = inTree(r, q.first->picx); if (!a || !b) fail(q.first->at, "RENAMES names an item that is not in this record"); Item* i = q.first; i->off = a->off; if (a == b) { i->kind = a->kind; i->digits = a->digits; i->scale = a->scale; i->sign = a->sign; i->size = a->size; i->picx = a->picx; i->usage = a->usage; } else { i->size = b->off + b->total() - a->off; i->picx.clear(); } i->label = r->label; i->linkage = r->linkage; P->names.insert({ i->name, i }); }
        pend66.erase(std::remove_if(pend66.begin(), pend66.end(), [&](std::pair<Item*, Item*>& q) { return q.second == r; }), pend66.end());
    }
    Lit literal() {
        Lit l; bool neg = false; if (acc("ALL")) l.all = true;
        if (op("-") || op("+")) { neg = op("-"); p++; }
        if (tk().k == T::Num) { string s = t[p++].s; size_t d = s.find('.'); l.isNum = true; if (d != string::npos) { l.scale = (int)(s.size() - d - 1); s.erase(d, 1); } while (s.size() > 1 && s[0] == '0' && (int)s.size() > l.scale) s.erase(0, 1); l.s = s; l.neg = neg; if (s.size() > 38) fail(t[p - 1], "the number has too many digits"); return l; }
        if (neg) err("a number is expected");
        if (tk().k == T::Str) { l.s = t[p++].s; while (accOp("&")) { if (tk().k != T::Str) err("a literal is expected"); l.s += t[p++].s; } return l; }
        static const std::map<string, int> fig = { {"ZERO",1},{"ZEROS",1},{"ZEROES",1},{"SPACE",2},{"SPACES",2},{"HIGH-VALUE",3},{"HIGH-VALUES",3},{"LOW-VALUE",4},{"LOW-VALUES",4},{"QUOTE",5},{"QUOTES",5},{"NULL",4},{"NULLS",4} };
        auto it = tk().k == T::Word ? fig.find(tk().s) : fig.end(); if (it != fig.end()) { p++; l.fig = it->second; return l; }
        err("a literal is expected");
    }
    bool isLit() const { static const std::set<string> w = { "ZERO","ZEROS","ZEROES","SPACE","SPACES","HIGH-VALUE","HIGH-VALUES","LOW-VALUE","LOW-VALUES","QUOTE","QUOTES","ALL","NULL","NULLS" }; return tk().k == T::Num || tk().k == T::Str || ((op("-") || op("+")) && tk(1).k == T::Num) || (tk().k == T::Word && w.count(tk().s)); }
    void condEntry(Item* of) {
        Cond* c = new Cond; c->of = of; c->name = word("condition name").s; if (!acc("VALUE") && !acc("VALUES")) err("VALUE expected"); if (!acc("IS")) acc("ARE");
        do { Lit a = literal(), b = a; bool th = acc("THRU") || acc("THROUGH"); if (th) b = literal(); c->v.push_back({ a, b }); c->thru.push_back(th); } while (isLit());
        acc("WHEN"); if (acc("SET")) acc("TO"); if (acc("FALSE")) { acc("IS"); c->hasFalse = true; c->falseV = literal(); }
        dot(); of->conds.push_back(c); P->conds.insert({ c->name, c });
    }
    void clauses(Item* i) {
        auto usage = [&]() -> bool {
            if (acc("COMP") || acc("COMPUTATIONAL") || acc("BINARY") || acc("COMP-4") || acc("COMPUTATIONAL-4")) i->usage = U::Comp;
            else if (acc("COMP-5") || acc("COMPUTATIONAL-5") || acc("COMP-X")) i->usage = U::Comp5; else if (acc("COMP-3") || acc("COMPUTATIONAL-3") || acc("PACKED-DECIMAL")) i->usage = U::Pack;
            else if (acc("COMP-1") || acc("COMPUTATIONAL-1") || acc("FLOAT-SHORT")) i->usage = U::Float; else if (acc("COMP-2") || acc("COMPUTATIONAL-2") || acc("FLOAT-LONG")) i->usage = U::Double;
            else if (acc("BINARY-LONG") || acc("SIGNED-INT")) { i->usage = U::Index; if (acc("UNSIGNED")) {} acc("SIGNED"); } else if (acc("INDEX")) i->usage = U::Index; else if (acc("DISPLAY")) i->usage = U::Display;
            else if (acc("POINTER") || acc("PROCEDURE-POINTER") || acc("PROGRAM-POINTER") || acc("FUNCTION-POINTER")) { i->usage = U::Pointer; i->isPtr = true; } else return false;
            i->usageSet = true; return true;
        };
        while (tk().k != T::Dot) {
            if (is("PIC") || is("PICTURE")) { p++; if (tk().k != T::Pic) err("picture string expected"); i->pic = tk().s; i->at = i->name.empty() ? tk() : i->at; Tok at = tk(); p++; picture(i, at); }
            else if (acc("USAGE")) { acc("IS"); if (!usage()) err("a USAGE is expected"); }
            else if (usage()) {}
            else if (acc("VALUE") || acc("VALUES")) { if (!acc("IS")) acc("ARE"); i->hasValue = true; i->value = literal(); }
            else if (acc("REDEFINES")) { Tok n = word("data name"); vector<Item*>& v = i->parent ? i->parent->kids : P->top; Item* r = nullptr; for (Item* q : v) if (q != i && q->name == n.s) r = q; if (!r) fail(n, n.s + " is not an item at the same level just before this one"); i->redef = r; if (!i->parent) i->label = r->root->label; }
            else if (acc("OCCURS")) {
                if (i->level == 1 || i->level == 77) fail(t[p - 1], "OCCURS is not allowed at level 01 or 77"); if (tk().k != T::Num) err("a number is expected"); i->occMin = i->occurs = atoi(t[p++].s.c_str());
                if (acc("TO")) { if (tk().k != T::Num) err("a number is expected"); i->occurs = atoi(t[p++].s.c_str()); } acc("TIMES"); if (i->occurs < 1) fail(t[p - 1], "OCCURS must be at least 1");
                for (;;) {
                    if (acc("DEPENDING")) { acc("ON"); i->depName = word("data name").s; if (is("OF") || is("IN")) p += 2; }
                    else if (is("ASCENDING") || is("DESCENDING")) { bool d = is("DESCENDING"); p++; acc("KEY"); acc("IS"); while (tk().k == T::Word && !is("INDEXED") && !is("ASCENDING") && !is("DESCENDING") && !is("PIC") && !is("VALUE") && !is("DEPENDING") && !is("USAGE")) i->keys.push_back({ t[p++].s, d }); }
                    else if (acc("INDEXED")) { acc("BY"); i->idx.push_back(word("index name").s); while (tk().k == T::Word && !is("ASCENDING") && !is("DESCENDING") && !is("PIC") && !is("PICTURE") && !is("VALUE") && !is("DEPENDING") && !is("USAGE") && !is("COMP") && !is("COMP-3")) i->idx.push_back(t[p++].s); }
                    else break;
                }
            }
            else if (acc("SIGN") || is("LEADING") || is("TRAILING")) { acc("IS"); if (acc("LEADING")) i->lead = true; else need("TRAILING"); if (acc("SEPARATE")) { i->sep = true; acc("CHARACTER"); } }
            else if (acc("BLANK")) { acc("WHEN"); if (!acc("ZERO") && !acc("ZEROS")) need("ZEROES"); i->blankZ = true; }
            else if (acc("JUSTIFIED") || acc("JUST")) { acc("RIGHT"); i->just = true; }
            else if (acc("SYNCHRONIZED") || acc("SYNC")) { if (!acc("LEFT")) acc("RIGHT"); }
            else if (acc("BASED")) { if (i->parent || i->file) err("BASED belongs on an 01 or 77 item in WORKING-STORAGE"); if (!i->linkage) i->label = "LK_" + i->label; i->linkage = i->based = true; }
            else if (acc("IS")) {} else if (acc("GLOBAL")) i->global = true; else if (acc("EXTERNAL")) { if (i->parent || i->level != 1 || i->name.empty() || i->file || i->linkage) err("EXTERNAL belongs on a named 01 item in WORKING-STORAGE"); i->external = true; i->label = "EX_" + id(i->name); }
            else err("\"" + tk().raw + "\" is not a clause that belongs here");
        }
    }
    void picture(Item* i, const Tok& at) {
        string x; const string& s = i->pic; char dp = Lexer::comma ? ',' : '.';
        for (size_t k = 0; k < s.size(); k++) {
            if (s[k] != '(') { x += s[k]; continue; }
            size_t e = s.find(')', k); if (e == string::npos || x.empty()) fail(at, "bad picture string"); int n = atoi(s.substr(k + 1, e - k - 1).c_str()); if (n < 1 || n > 1000000) fail(at, "bad repeat count in the picture");
            x.append((size_t)n - 1, x.back()); k = e;
        }
        i->picx = x; bool al = false, ed = false, num9 = false; int dig = 0, dec = 0, pp = 0; bool pt = false; size_t cur = 0, plus = 0, minus = 0;
        for (size_t k = 0; k < x.size(); k++) { char c = x[k]; if (c == gCur) cur++; if (c == '+') plus++; if (c == '-') minus++; }
        char fl = cur > 1 ? gCur : plus > 1 ? '+' : minus > 1 ? '-' : 0; int fc = 0; bool pLead = false;
        for (size_t k = 0; k < x.size(); k++) {
            char c = x[k];
            if ((c == '+' || c == '-') && c != fl && k && k + 1 < x.size()) fail(at, string("'") + c + "' must come first or last in the picture");
            if (c == 'X' || c == 'A') al = true; else if (c == '9') { num9 = true; dig++; if (pt) dec++; }
            else if (c == 'S') { if (k) fail(at, "S must be the first character of the picture"); i->sign = true; }
            else if (c == 'V') pt = true; else if (c == 'P') { if (!dig) pLead = true; pp++; }
            else if (c == 'Z' || c == '*') { ed = true; dig++; if (pt) dec++; } else if (c == dp) { ed = true; pt = true; }
            else if (c == gCur || c == '+' || c == '-') { ed = true; if (c == fl && fc++ > 0) { dig++; if (pt) dec++; } }
            else if (c == ',' || c == '.' || c == 'B' || c == '0' || c == '/') ed = true;
            else if ((c == 'C' && k + 1 < x.size() && x[k + 1] == 'R') || (c == 'D' && k + 1 < x.size() && x[k + 1] == 'B')) { ed = true; k++; }
            else fail(at, string("'") + c + "' is not allowed in a picture");
        }
        i->size = 0; for (char c : x) if (c != 'S' && c != 'V' && c != 'P') i->size++;
        if (al) { i->kind = ed || num9 ? 7 : 0; if (!ed) { i->kind = 0; } if (i->sign || pt) fail(at, "S, V and a decimal point cannot be used with X or A"); return; }
        if (!dig) fail(at, "the picture has no digit or character positions"); if (dig > 38) fail(at, "a number can have at most 38 digits");
        i->digits = dig; i->scale = dec; if (pp) i->scale = pLead ? dig + pp : -pp;
        i->kind = ed ? 6 : 1; if (ed && i->sign) fail(at, "S cannot be used in an edited picture");
    }
    void layout(Item* i, i64 off) {
        i->off = off;
        if (i->parent) { if (!i->usageSet && i->parent->usageSet) { i->usage = i->parent->usage; i->usageSet = true; } i->linkage = i->parent->linkage; if (i->parent->global) i->global = true; }
        if (!i->depName.empty()) deps.push_back(i);
        if (!i->kids.empty()) {
            i->kind = 9; i64 o = off, mx = off;
            for (Item* k : i->kids) { if (k->redef) { layout(k, k->redef->off); if (k->off + k->total() > mx) mx = k->off + k->total(); } else { layout(k, mx); mx = mx + k->total(); } }
            (void)o; i->size = mx - off; return;
        }
        if (i->usage == U::Index) { i->kind = 2; i->digits = 9; i->sign = true; i->native = true; i->size = 4; return; }
        if (i->usage == U::Pointer) { i->isPtr = true; i->kind = 2; i->digits = 18; i->native = i->sign = true; i->size = 8; if (i->hasValue) { i->value = Lit(); i->value.isNum = true; i->value.s = "0"; } return; }
        if (i->usage == U::Float || i->usage == U::Double) { i->kind = i->usage == U::Float ? 4 : 5; i->size = i->usage == U::Float ? 4 : 8; i->sign = true; i->digits = 18; if (!i->pic.empty()) fail(i->at, "COMP-1 and COMP-2 items have no picture"); return; }
        if (i->pic.empty()) { if (i->hasValue && !i->value.isNum && !i->value.fig) { i->size = (i64)i->value.s.size(); i->kind = 0; return; } fail(i->at, (i->name.empty() ? string("FILLER") : i->name) + " needs a PICTURE"); }
        if (i->usage != U::Display) {
            if (i->kind != 1) fail(i->at, i->name + ": this USAGE needs a numeric picture"); if (i->sep) fail(i->at, "SIGN SEPARATE only works with USAGE DISPLAY");
            if (i->usage == U::Pack) { i->kind = 3; i->size = i->digits / 2 + 1; }
            else { i->kind = 2; if (i->digits > 18) fail(i->at, "a binary item can have at most 18 digits"); i->native = i->usage == U::Comp5; i->size = i->digits <= 4 ? 2 : i->digits <= 9 ? 4 : 8; }
        }
        else if (i->kind == 1 && i->sep) i->size++;
        if (i->sep && !i->sign) fail(i->at, "SIGN needs an S in the picture");
    }
    vector<Item*> deps;
    void layoutFiles() {
        for (Item* i : deps) { Item* d = lookup(i->depName, i->at); if (!d->numeric()) fail(i->at, i->depName + " must be numeric"); i->dep = d; } deps.clear();
        for (FileD* f : P->files) {
            if (f->recs.empty()) { fail(f->at, "file " + f->name + " has no FD entry"); }
            if (!f->status.empty()) { f->statusIt = lookup(f->status, f->at); if (f->statusIt->size < 2) fail(f->at, "FILE STATUS needs a two-character item"); }
            if (!f->relKey.empty()) { f->relIt = lookup(f->relKey, f->at); if (!f->relIt->numeric()) fail(f->at, "the relative key must be numeric"); }
            if (!f->varDep.empty()) f->varIt = lookup(f->varDep, f->at);
            if (!f->assignLit) { auto r = P->names.equal_range(upper(f->assign)); if (r.first != r.second) f->assignIt = r.first->second; else f->assignLit = true; }
            if (f->org == 3 && f->keys.empty()) fail(f->at, "an INDEXED file needs a RECORD KEY"); if (f->keys.size() > 8) fail(f->at, "a file can have at most 8 keys");
            for (Key& k : f->keys) { for (Item* r : f->recs) if (!k.it) k.it = inTree(r, k.name); if (!k.it) fail(f->at, "key " + k.name + " is not in the record of " + f->name); }
        }
    }
    Item* lookup(const string& n, const Tok& at) { for (Prog* q = P; q; q = q->outer) { auto r = q->names.equal_range(n); for (auto i = r.first; i != r.second; ++i) if (q == P || i->second->global || i->second->root->global) return i->second; } fail(at, n + " is not defined"); }

    // ------------------------------------------------- references, expressions --
    static bool under(Item* i, const string& q) { for (Item* a = i->parent; a; a = a->parent) if (a->name == q) return true; return i->file && i->file->name == q; }
    bool known(const string& n) const { for (Prog* q = P; q; q = q->outer) if (q->names.count(n)) return true; return false; }
    Cond* condName() {                                    // a level 88 name, possibly qualified; p is not moved
        if (tk().k != T::Word) return nullptr; vector<string> qs; for (size_t k = 1; (is("OF", k) || is("IN", k)) && tk(k + 1).k == T::Word; k += 2) qs.push_back(tk(k + 1).s);
        for (Prog* q = P; q; q = q->outer) { auto r = q->conds.equal_range(tk().s); for (auto i = r.first; i != r.second; ++i) { bool ok = true; for (auto& s : qs) if (i->second->of->name != s && !under(i->second->of, s)) ok = false; if (ok) return i->second; } }
        return nullptr;
    }
    Ex* mkEx(X k) const { Ex* e = new Ex; e->k = k; e->at = tk(); return e; }
    Ex* numEx(i64 v) const { Ex* e = mkEx(X::Num); e->l.isNum = true; e->l.neg = v < 0; e->l.s = num(v < 0 ? -v : v); return e; }
    Ex* refTo(Item* i) const { Ex* e = mkEx(X::Ref); e->it = i; return e; }
    int dims(Item* i) const { int n = 0; for (Item* a = i; a; a = a->parent) if (a->occurs) n++; return n; }
    Ex* reference(bool table = false) {
        Tok at = tk(); if (at.k != T::Word) err("a data name is expected"); Ex* e = mkEx(X::Ref); p++;
        vector<string> qs; while ((is("OF") || is("IN")) && tk(1).k == T::Word) { qs.push_back(tk(1).s); p += 2; }
        vector<Item*> c; for (Prog* q = P; q && c.empty(); q = q->outer) { auto r = q->names.equal_range(at.s); for (auto i = r.first; i != r.second; ++i) { if (q != P && !i->second->global && !i->second->root->global) continue; bool ok = true; for (auto& s : qs) if (!under(i->second, s)) ok = false; if (ok) c.push_back(i->second); } }
        if (c.empty()) fail(at, at.s + (qs.empty() ? "" : " OF " + qs[0]) + " is not defined"); if (c.size() > 1) fail(at, at.s + " is not unique; qualify it with OF");
        e->it = c[0]; int n = dims(e->it); subscripts(e, n, table); return e;
    }
    void subscripts(Ex* e, int n, bool table) {
        if (op("(")) {
            size_t save = p; int depth = 0; bool colon = false; for (size_t k = p;; k++) { if (t[k].k == T::Eof || t[k].k == T::Dot) break; if (t[k].k == T::Op) { if (t[k].s == "(") depth++; else if (t[k].s == ")") { if (--depth == 0) break; } else if (t[k].s == ":" && depth == 1) colon = true; } } (void)save;
            if (!colon) { p++; while (!op(")")) { if (tk().k == T::Eof) err("\")\" expected"); e->subs.push_back(subscript()); } p++; }
        }
        if (op("(")) { p++; e->rp = expr(); needOp(":"); if (!op(")")) e->rl = expr(); needOp(")"); }
        int want = n - (table ? 1 : 0);
        if ((int)e->subs.size() != want && !(table && (int)e->subs.size() == n)) fail(e->at, e->at.s + (want == 0 ? " is not a table item, so it takes no subscripts" : " needs " + num(want) + (want == 1 ? " subscript" : " subscripts")));
        for (Ex* s : e->subs) if (!isNumeric(s)) fail(s->at, "a subscript must be numeric");
    }
    Ex* subscript() {                                     // any whole-number expression
        if (inArgs && is("ALL")) { Ex* e = mkEx(X::Tmp); e->fn = "ALL"; p++; alls++; return e; }     // FUNCTION SUM(AMOUNT(ALL))
        return expr();
    }
    int alls = 0;
    Ex* numLit() { Ex* e = mkEx(X::Num); e->l = literal(); return e; }
public:
    static bool isNumeric(const Ex* e) {
        switch (e->k) { case X::Num: case X::Neg: case X::Bin: case X::Tmp: case X::Len: case X::Addr: return true; case X::Ref: return e->it->numeric() && !e->rp; case X::Func: return functions().at(e->fn).type != 's'; default: return false; }
    }
private:
    // 78 NAME VALUE literal.  01 NAME CONSTANT AS literal.  From here on the name stands for the literal.
    void constant() {
        Tok n = tk(); string name = word("constant name").s; acc("CONSTANT"); acc("AS"); acc("VALUE"); acc("IS"); vector<Tok> v; if (op("-")) v.push_back(t[p++]);
        if (tk().k != T::Num && (tk().k != T::Str || !v.empty())) err("a literal is expected"); v.push_back(t[p++]); dot(); replaceName(name, v); (void)n;
    }
    bool inArgs = false;                                  // in FUNCTION X(2 -4) the "-4" is a second argument
    bool signedArg() const { if (!inArgs || !p || tk(1).k != T::Num || tk(1).line != tk().line || tk(1).col != tk().col + 1) return false; const Tok& b = t[p - 1]; return b.line != tk().line || b.col + (int)std::max(b.raw.size(), b.s.size()) < tk().col; }
    Ex* primary() {
        Tok at = tk();
        if (accOp("(")) { bool a = inArgs; inArgs = false; Ex* e = expr(); needOp(")"); inArgs = a; return e; }
        if (op("-") || op("+")) { bool n = op("-"); p++; Ex* q = primary(); if (!n) return q; if (q->k == X::Num) { q->l.neg = !q->l.neg; return q; } Ex* e = mkEx(X::Neg); e->at = at; e->a = { q }; return e; }
        if (is("LENGTH") && !known("LENGTH")) { p++; acc("OF"); Ex* e = mkEx(X::Len); e->at = at; e->a = { tk().k == T::Str ? operand() : reference(true) }; return e; }
        if (acc("FUNCTION")) return function();
        if (is("ADDRESS") && is("OF", 1)) return address();
        if (isLit()) { Ex* e = mkEx(X::Str); e->l = literal(); e->k = e->l.isNum ? X::Num : e->l.fig || e->l.all ? X::Fig : X::Str; return e; }
        if (at.k != T::Word) err("a value is expected");
        if (verbs().count(at.s) && !known(at.s)) err("a value is expected");
        if (!known(at.s) && functions().count(at.s) && (op("(", 1) || functions().at(at.s).hi == 0)) return function();
        return reference();
    }
    Ex* function() {
        Tok n = word("function name"); auto it = functions().find(n.s); if (it == functions().end()) fail(n, "FUNCTION " + n.s + " is not supported"); Ex* e = mkEx(X::Func); e->at = n; e->fn = n.s; const FnInfo& f = it->second;
        if (f.hi && op("(")) {
            bool was = inArgs; inArgs = true; p++; while (!op(")")) { if (tk().k == T::Eof || tk().k == T::Dot) err("\")\" expected"); if (n.s == "TRIM" && (is("LEADING") || is("TRAILING"))) { e->tmp = is("LEADING") ? 1 : 2; p++; continue; } int had = alls; Ex* q = expr(); e->a.push_back(q); if (alls > had) { int n2 = 0; if (q->k == X::Ref && f.type == 'n') for (Ex* z : q->subs) if (z->k == X::Tmp) n2++; if (n2 != alls - had) fail(q->at, "the subscript ALL can only be used directly in an argument of SUM, MAX, MEAN and the like"); } } p++; inArgs = was;
        }
        if ((int)e->a.size() < f.lo || (int)e->a.size() > f.hi) fail(n, "FUNCTION " + n.s + " needs " + (f.lo == f.hi ? num(f.lo) : num(f.lo) + " to " + num(f.hi)) + " argument" + (f.hi == 1 ? "" : "s"));
        bool wantNum = f.type == '1' || f.type == 'n' || n.s == "RANDOM" || n.s == "CHAR"; if (wantNum) for (Ex* q : e->a) needNum(q);
        if (op("(") && f.type == 's') { p++; Ex* r = mkEx(X::Ref); r->k = X::Func; *r = *e; r->rp = expr(); needOp(":"); if (!op(")")) r->rl = expr(); needOp(")"); return r; }
        return e;
    }
    void needNum(Ex* e) const { if (e->k == X::Fig && e->l.fig == 1 && !e->l.all) { e->k = X::Num; e->l = Lit(); e->l.isNum = true; e->l.s = "0"; return; } if (!isNumeric(e)) fail(e->at, (e->k == X::Ref ? e->it->name.empty() ? string("FILLER") : e->it->name : string("this value")) + " is not numeric"); }
    Ex* bin(char o, Ex* l, Ex* r, const Tok& at) const { needNum(l); needNum(r); Ex* b = mkEx(X::Bin); b->op = o; b->a = { l, r }; b->at = at; return b; }
    Ex* power() { Ex* l = primary(); while (op("**")) { Tok at = tk(); p++; l = bin('^', l, primary(), at); } return l; }
    Ex* termE() { Ex* l = power(); while (op("*") || op("/")) { Tok at = tk(); p++; l = bin(at.s[0], l, power(), at); } return l; }
    Ex* expr() { Ex* l = termE(); while ((op("+") || op("-")) && !signedArg()) { Tok at = tk(); p++; l = bin(at.s[0], l, termE(), at); } return l; }
    Ex* numExpr() { Ex* e = expr(); needNum(e); return e; }
    Ex* operand() { return primary(); }                   // one identifier, literal or function
    Ex* numOperand() { Ex* e = primary(); needNum(e); return e; }
    Ex* target(bool numeric) { Ex* e = reference(); if (numeric && !(e->it->numeric() && !e->rp) && !(e->it->kind == 6 && !e->rp)) fail(e->at, e->at.s + " is not numeric"); return e; }

    // ---------------------------------------------------------- conditions --
    Cn* mkC(C k) const { Cn* c = new Cn; c->k = k; c->at = tk(); return c; }
    Ex* lastSubj = nullptr; int lastOp = -1;
    Cn* condition() { Ex* s = lastSubj; int o = lastOp; lastSubj = nullptr; lastOp = -1; Cn* c = orC(); lastSubj = s; lastOp = o; return c; }
    Cn* orC() { Cn* l = andC(); while (is("OR")) { Cn* c = mkC(C::Or); p++; c->a = l; c->b = andC(); l = c; } return l; }
    Cn* andC() { Cn* l = notC(); while (is("AND")) { Cn* c = mkC(C::And); p++; c->a = l; c->b = notC(); l = c; } return l; }
    Cn* notC() {
        if (is("NOT") && !(lastSubj && relAhead(1))) { Cn* c = mkC(C::Not); p++; c->a = notC(); return c; }
        return primaryC();
    }
    bool relAhead(size_t n) const { return op("=", n) || op("<", n) || op(">", n) || op("<=", n) || op(">=", n) || op("<>", n) || is("EQUAL", n) || is("EQUALS", n) || is("GREATER", n) || is("LESS", n); }
    bool relation(int& o) {                               // [IS] [NOT] relational operator
        size_t save = p; acc("IS"); bool n = acc("NOT"); int r = -1;
        if (accOp("=")) r = 0; else if (accOp("<>")) r = 1; else if (accOp("<=")) r = 3; else if (accOp(">=")) r = 5; else if (accOp("<")) r = 2; else if (accOp(">")) r = 4;
        else if (acc("EQUAL") || acc("EQUALS")) { acc("TO"); r = 0; }
        else if (is("GREATER") || is("LESS")) { bool g = is("GREATER"); p++; acc("THAN"); r = g ? 4 : 2; if (is("OR") && is("EQUAL", 1)) { p += 2; acc("TO"); r++; } }
        if (r < 0) { p = save; return false; }
        if (n) { static const int inv[] = { 1, 0, 5, 4, 3, 2 }; r = inv[r]; } o = r; return true;
    }
    static bool isPtr(const Ex* e) { return e->k == X::Addr || (e->k == X::Ref && e->it->isPtr && !e->rp); }
    void ptrValue(Ex* e) const {                          // NULL is address zero; only a pointer goes with a pointer
        if (e->k == X::Fig && (e->l.fig == 4 || e->l.fig == 1)) { e->k = X::Num; e->l = Lit(); e->l.isNum = true; e->l.s = "0"; return; }
        if (!isPtr(e) && !(e->k == X::Num && e->l.s == "0") && !(e->k == X::Ref && e->it->kind == 2)) fail(e->at, "a pointer, ADDRESS OF an item or NULL is expected");
    }
    Ex* address() {                                       // ADDRESS OF item, at the word ADDRESS
        Ex* e = mkEx(X::Addr); need("ADDRESS"); need("OF"); e->a.push_back(reference()); return e;
    }
    Cn* rel(Ex* l, int o, Ex* r, const Tok& at) {
        if (isPtr(l)) ptrValue(r); if (isPtr(r)) ptrValue(l);
        Cn* c = mkC(C::Rel); c->at = at; c->l = l; c->r = r; c->op = o; lastSubj = l; lastOp = o;
        if (l->k != X::Ref && l->k != X::Func && l->k != X::Bin && l->k != X::Neg && l->k != X::Len && l->k != X::Addr && r->k != X::Ref && r->k != X::Func && r->k != X::Bin && r->k != X::Len) fail(at, "one side of a comparison must be a data item");
        if ((l->k == X::Bin || l->k == X::Neg) && !isNumeric(r)) needNum(r); if ((r->k == X::Bin || r->k == X::Neg) && !isNumeric(l)) needNum(l); return c;
    }
    Cn* primaryC() {
        Tok at = tk(); int o;
        if (lastSubj && relation(o)) { Ex* s = lastSubj; return rel(s, o, expr(), at); }
        if (op("(")) {                                    // a condition in parentheses, or arithmetic that starts with one
            size_t save = p; Ex* ls = lastSubj; int lo = lastOp; int e0 = errors;
            try { p++; Cn* c = orC(); needOp(")"); if (!(op("+") || op("-") || op("*") || op("/") || op("**") || relAhead(0) || (is("IS") || (is("NOT") && relAhead(1))))) return c; }
            catch (const CompileError& x) { size_t far = p; p = save; lastSubj = ls; lastOp = lo; errors = e0; try { return afterExpr(at); } catch (const CompileError& y) { if (far > p) throw x; throw y; } }
            p = save; lastSubj = ls; lastOp = lo;
        }
        if (Cond* c = condName()) { Tok n = tk(); if (!(known(n.s))) { Ex* e = mkEx(X::Ref); p++; while ((is("OF") || is("IN")) && tk(1).k == T::Word) p += 2; e->it = c->of; subscripts(e, dims(c->of), false); return cond88(c, e, n); } }
        return afterExpr(at);
    }
    Cn* cond88(Cond* c, Ex* e, const Tok& at) {
        Cn* r = nullptr; Ex* ss = lastSubj; int so = lastOp;
        for (size_t i = 0; i < c->v.size(); i++) {
            auto lit = [&](const Lit& l) { Ex* x = mkEx(l.isNum ? X::Num : l.fig || l.all ? X::Fig : X::Str); x->l = l; x->at = at; return x; }; Cn* q;
            if (c->thru[i]) { q = mkC(C::And); q->a = rel(e, 5, lit(c->v[i].first), at); q->b = rel(e, 3, lit(c->v[i].second), at); } else q = rel(e, 0, lit(c->v[i].first), at);
            if (!r) r = q; else { Cn* o = mkC(C::Or); o->a = r; o->b = q; r = o; }
        }
        lastSubj = ss; lastOp = so; return r;
    }
    const string* classOf(const string& n) const { for (Prog* q = P; q; q = q->outer) { auto i = q->classes.find(n); if (i != q->classes.end()) return &i->second; } return nullptr; }
    Cn* afterExpr(const Tok& at) {
        Ex* l = expr(); int o; if (relation(o)) return rel(l, o, expr(), at);
        size_t save = p; acc("IS"); bool n = acc("NOT"); Cn* c = nullptr; static const std::map<string, C> cls = { {"NUMERIC",C::Num},{"ALPHABETIC",C::Alpha},{"ALPHABETIC-UPPER",C::Upper},{"ALPHABETIC-LOWER",C::Lower} };
        auto it = tk().k == T::Word ? cls.find(tk().s) : cls.end();
        if (it != cls.end()) { c = mkC(it->second); p++; c->l = l; if (l->k != X::Ref && l->k != X::Func) fail(l->at, "a data item is expected before the class test"); }
        else if (tk().k == T::Word && classOf(tk().s)) { c = mkC(C::Class); c->chars = *classOf(t[p++].s); c->l = l; if (l->k != X::Ref && l->k != X::Func) fail(l->at, "a data item is expected before the class test"); }
        else if (is("POSITIVE") || is("NEGATIVE") || ((is("ZERO") || is("ZEROS")) )) { c = mkC(C::Sign); c->op = is("POSITIVE") ? 4 : is("NEGATIVE") ? 2 : 0; p++; needNum(l); c->l = l; }
        if (c) { c->at = at; if (n) { Cn* q = mkC(C::Not); q->a = c; return q; } return c; }
        p = save; if (lastSubj && lastOp >= 0) return rel(lastSubj, lastOp, l, at);
        err("a comparison is expected");
    }

    // ------------------------------------------------------ REPORT SECTION --
    // A report becomes ordinary COBOL: a hidden record (counters, sums, the line
    // being built, old control values) and hidden paragraphs that follow the
    // program. INITIATE, GENERATE and TERMINATE turn into PERFORMs of those.
    struct RField { bool printed = false; int col = 0, size = 0; vector<Tok> src, cond, upon; vector<vector<Tok>> sums; string pic, extra, sum; int dig = 0, dec = 0; bool group = false, round = false, isSum = false; string reset; Tok at; };
    struct RLine { int how = 0; int n = 0; vector<RField> f; vector<Tok> cond; };     // how: 0 absolute, 1 PLUS, 2 NEXT PAGE
    struct RGroup { string name; int type = 0, level = 0; vector<RLine> lines; vector<RField> loose; int next = 0, nextN = 0; vector<Tok> cond; Tok at; };   // next: 1 absolute, 2 PLUS, 3 NEXT PAGE
    struct Report { string name, q; Tok at; FileD* f = nullptr; vector<vector<Tok>> ctl; vector<int> csize; bool final = false; int limit = 0, head = 0, first = 0, last = 0, foot = 0, cols = 0; vector<RGroup> g; string rec; bool global = false; };
    vector<Report*> reps; std::map<string, string> before; // group -> section of USE BEFORE REPORTING
    std::ostringstream gen; vector<vector<Tok>> spl;       // generated text; a marked number stands for tokens of the source

    string splice(const vector<Tok>& v) { spl.push_back(v); return " \x01" + num((i64)spl.size() - 1) + "\x01 "; }
    vector<Tok> generated(const Tok& at) {
        vector<Tok> r; string s = gen.str(); gen.str(""); size_t i = 0;
        auto text = [&](const string& x) { if (x.find_first_not_of(" \n") == string::npos) return; SrcFile* f = new SrcFile; f->name = at.f->name; f->free = true; std::istringstream is(x); string l; while (std::getline(is, l)) f->lines.push_back(l); for (Tok q : tokenize(f, 1, 0)) { if (q.k == T::Eof) continue; q.f = at.f; q.line = at.line; q.col = at.col; r.push_back(q); } };
        while (i < s.size()) { size_t a = s.find('\x01', i); if (a == string::npos) { text(s.substr(i)); break; } size_t b = s.find('\x01', a + 1); text(s.substr(i, a - i)); for (const Tok& q : spl[(size_t)atoi(s.substr(a + 1, b - a - 1).c_str())]) r.push_back(q); i = b + 1; }
        return r;
    }
    void insertHere(const vector<Tok>& v) { t.insert(t.begin() + (long)p, v.begin(), v.end()); }
    Report* report(const string& n) const { for (Report* r : reps) if (r->name == n) return r; return nullptr; }

    vector<Tok> phrase(const std::set<string>& stop) {    // the tokens of an operand or condition
        vector<Tok> v; int depth = 0; while (tk().k != T::Dot && tk().k != T::Eof && !(depth == 0 && tk().k == T::Word && stop.count(tk().s))) { if (op("(")) depth++; if (op(")")) depth--; v.push_back(t[p++]); } if (v.empty()) err("an operand is expected"); return v;
    }
    int whole(const char* what) { if (tk().k != T::Num || tk().s.find('.') != string::npos) err(string(what) + " expected"); return atoi(t[p++].s.c_str()); }
    void reportSection() {
        p += 2; dot(); static const std::set<string> stop = { "LINE","COLUMN","COL","COLUMNS","PIC","PICTURE","SOURCE","VALUE","SUM","GROUP","BLANK","JUST","JUSTIFIED","RESET","UPON","PRESENT","ROUNDED","SIGN","USAGE","TYPE","NEXT","IS","DISPLAY" };
        vector<Report*> mine;
        while (is("RD")) guard([&] {
            p++; Report* r = new Report; r->at = tk(); r->name = word("report name").s; r->q = "CB-RW" + num((i64)gProgs.size()) + "-" + num((i64)reps.size() + 1) + "-"; for (FileD* f : P->files) for (const string& x : f->reports) if (x == r->name) r->f = f; if (!r->f) fail(r->at, "no FD has REPORT IS " + r->name); reps.push_back(r); mine.push_back(r);
            while (tk().k != T::Dot) {
                if (acc("IS")) {} else if (acc("GLOBAL")) r->global = true; else if (acc("CONTROL") || acc("CONTROLS")) { if (!acc("IS")) acc("ARE"); if (acc("FINAL")) r->final = true; while (tk().k == T::Word && !is("PAGE") && !is("CODE") && !is("CONTROL")) { Tok a = tk(); Ex* e = reference(); size_t k = p; while (t[--k].line != a.line || t[k].col != a.col) {} r->ctl.push_back(vector<Tok>(t.begin() + (long)k, t.begin() + (long)p)); r->csize.push_back((int)e->it->size); } }
                else if (acc("PAGE") || is("LIMIT")) { if (acc("LIMIT") || acc("LIMITS")) { if (!acc("IS")) acc("ARE"); } int n = whole("number of lines"); if (acc("COLUMNS") || acc("COLS")) { r->cols = n; } else { r->limit = n; if (!acc("LINES")) acc("LINE"); if (tk().k == T::Num) { r->cols = whole("width"); if (!acc("COLUMNS")) acc("COLS"); } } }
                else if (acc("HEADING")) { acc("IS"); r->head = whole("line number"); } else if (acc("FIRST")) { if (!acc("DETAIL")) need("DE"); acc("IS"); r->first = whole("line number"); }
                else if (acc("LAST")) { if (acc("CONTROL") || acc("CH")) { acc("HEADING"); acc("IS"); whole("line number"); } else { if (!acc("DETAIL")) need("DE"); acc("IS"); r->last = whole("line number"); } } else if (acc("FOOTING")) { acc("IS"); r->foot = whole("line number"); }
                else err("\"" + tk().raw + "\" is not an RD clause that COB64 knows");
            }
            dot();
            if (r->limit) { if (!r->head) r->head = 1; if (!r->first) r->first = r->head; if (!r->last) r->last = r->foot ? r->foot : r->limit; if (!r->foot) r->foot = r->last; if (r->head > r->first || r->first > r->last || r->last > r->foot || r->foot > r->limit) fail(r->at, "the line numbers must go up: HEADING, FIRST DETAIL, LAST DETAIL, FOOTING, PAGE LIMIT"); }
            else if (r->head || r->first || r->last || r->foot) fail(r->at, "HEADING, DETAIL and FOOTING lines need a PAGE LIMIT");
            while (tk().k == T::Num) { bool bad = false; guard([&] { bad = true; entry(r, stop); bad = false; }); if (bad && errors >= 15) break; }
        });
        for (Report* r : mine) if (!errors) reportData(r);
    }
    void entry(Report* r, const std::set<string>& stop) {
        Tok lv = t[p++]; int level = atoi(lv.s.c_str()); if (level < 1 || level > 49) fail(lv, "level number must be 01 to 49"); string name; Tok at = tk(); if (tk().k == T::Word && !stop.count(tk().s)) name = t[p++].s;
        if (level == 1) { r->g.push_back(RGroup()); r->g.back().name = name; r->g.back().at = at; } else if (r->g.empty()) fail(lv, "a report group starts with level 01");
        RGroup& g = r->g.back(); RField f; f.at = at; bool field = false, newLine = false; RLine ln; f.sum = name; bool plus = false; vector<Tok> cond;
        while (tk().k != T::Dot) {
            if (acc("IS")) {}
            else if (is("TYPE") && level == 1) {
                p++; acc("IS"); static const std::map<string, int> ty = { {"RH",1},{"PH",2},{"CH",3},{"DETAIL",4},{"DE",4},{"CF",5},{"PF",6},{"RF",7} }; auto q = tk().k == T::Word ? ty.find(tk().s) : ty.end();
                if (q != ty.end()) { g.type = q->second; p++; } else { bool rp = is("REPORT"), pg = is("PAGE"); if (!rp && !pg && !is("CONTROL")) err("the TYPE of a report group is expected"); p++; bool h = is("HEADING"); if (!h && !is("FOOTING")) err("HEADING or FOOTING expected"); p++; g.type = rp ? (h ? 1 : 7) : pg ? (h ? 2 : 6) : h ? 3 : 5; }
                if (g.type == 3 || g.type == 5) { acc("ON"); acc("FOR"); size_t base = r->final ? 1 : 0; if (acc("FINAL")) { if (!r->final) fail(at, "FINAL is not in the CONTROLS of " + r->name); g.level = 1; } else if (tk().k == T::Word && !stop.count(tk().s)) { Tok c = tk(); string cn = t[p++].s; while (is("OF") || is("IN")) p += 2; for (size_t i = 0; i < r->ctl.size(); i++) if (r->ctl[i][0].s == cn) g.level = (int)(i + base + 1); if (!g.level) fail(c, cn + " is not in the CONTROLS of " + r->name); } else if (r->ctl.size() + base == 1) g.level = 1; else err("the name of a control item is expected"); }
                if (!r->limit && (g.type == 2 || g.type == 6)) fail(at, "PAGE HEADING and PAGE FOOTING need a PAGE LIMIT");
            }
            else if (acc("LINE")) { acc("NUMBER"); acc("NUMBERS"); acc("IS"); newLine = true; if (acc("NEXT")) { need("PAGE"); ln.how = 2; } else { if (acc("PLUS") || accOp("+")) ln.how = 1; ln.n = whole("line number"); if (is("NEXT") && is("PAGE", 1)) { p += 2; ln.how = 2; } else if (acc("ON")) { need("NEXT"); need("PAGE"); ln.how = 2; } } }
            else if (acc("NEXT")) { need("GROUP"); acc("IS"); if (acc("NEXT")) { need("PAGE"); g.next = 3; } else { g.next = acc("PLUS") || accOp("+") ? 2 : 1; g.nextN = whole("number of lines"); } }
            else if (acc("COLUMN") || acc("COL")) { acc("NUMBER"); acc("IS"); if (is("RIGHT") || is("CENTER") || is("CENTRE")) err("COLUMN RIGHT and CENTER are not supported"); acc("LEFT"); f.printed = true; plus = acc("PLUS") || accOp("+"); f.col = whole("column number"); if (tk().k == T::Num) err("only one COLUMN per item is supported"); }
            else if (is("PIC") || is("PICTURE")) { p++; if (tk().k != T::Pic) err("picture string expected"); f.pic = tk().raw; Item i; i.pic = tk().s; Tok pa = tk(); p++; picture(&i, pa); f.size = (int)i.size; f.dig = i.digits - std::max(0, i.scale); f.dec = std::max(0, i.scale); field = true; }
            else if (acc("SOURCE")) { acc("IS"); f.src = phrase(stop); field = true; for (size_t i = 0; i < f.src.size(); i++) if (f.src[i].k == T::Word && (f.src[i].s == "PAGE-COUNTER" || f.src[i].s == "LINE-COUNTER") && (i + 1 == f.src.size() || (f.src[i + 1].s != "OF" && f.src[i + 1].s != "IN"))) { Tok a = f.src[i], b = a; a.s = a.raw = "OF"; b.s = b.raw = r->name; f.src.insert(f.src.begin() + (long)i + 1, { a, b }); } }
            else if (acc("ROUNDED")) f.round = true;
            else if (acc("VALUE")) { acc("IS"); size_t a = p; Lit l = literal(); f.src.assign(t.begin() + (long)a, t.begin() + (long)p); if (f.pic.empty() && !l.isNum && !l.fig && !l.all) f.size = std::max(f.size, (int)l.s.size()); field = true; }
            else if (acc("SUM")) { acc("OF"); field = f.isSum = true; do { vector<Tok> v; v.push_back(tk()); word("data name"); while ((is("OF") || is("IN")) && tk(1).k == T::Word) { v.push_back(t[p++]); v.push_back(t[p++]); } if (op("(")) { int d = 0; do { if (op("(")) d++; if (op(")")) d--; v.push_back(t[p++]); } while (d && tk().k != T::Eof); } f.sums.push_back(v); acc("SUM"); } while (tk().k == T::Word && !stop.count(tk().s)); }
            else if (acc("UPON")) { while (tk().k == T::Word && !stop.count(tk().s)) f.upon.push_back(t[p++]); }
            else if (acc("RESET")) { acc("ON"); f.reset = word("control item").s; while (is("OF") || is("IN")) p += 2; }
            else if (acc("GROUP")) { acc("INDICATE"); f.group = true; }
            else if (acc("PRESENT")) { need("WHEN"); cond = phrase(stop); }
            else if (acc("BLANK")) { acc("WHEN"); if (!acc("ZERO") && !acc("ZEROS")) need("ZEROES"); f.extra += " BLANK WHEN ZERO"; }
            else if (acc("JUSTIFIED") || acc("JUST")) { acc("RIGHT"); f.extra += " JUSTIFIED RIGHT"; }
            else if (acc("SIGN")) { acc("IS"); bool l = acc("LEADING"); if (!l) need("TRAILING"); f.extra += l ? " SIGN LEADING" : " SIGN TRAILING"; if (acc("SEPARATE")) { acc("CHARACTER"); f.extra += " SEPARATE"; f.size++; } }
            else if (acc("USAGE")) { acc("IS"); need("DISPLAY"); } else if (acc("DISPLAY")) {}
            else err("\"" + tk().raw + "\" is not a clause of a report entry that COB64 knows");
        }
        dot(); if (level == 1 && !g.type) fail(at, "a report group needs a TYPE"); if (level == 1) { g.cond = cond; cond.clear(); }
        if (newLine) { ln.cond = field ? vector<Tok>() : cond; if (!field) cond.clear(); if (g.lines.size() && ln.how == 2) fail(at, "NEXT PAGE belongs on the first LINE of a group"); g.lines.push_back(ln); }
        if (!field) { if (f.printed) fail(at, "a printed item needs SOURCE, VALUE or SUM"); return; }
        if (f.src.empty() && !f.isSum) fail(at, "a printed item needs SOURCE, VALUE or SUM"); f.cond = cond; if (f.isSum && g.type != 5) fail(at, "SUM belongs in a CONTROL FOOTING group");
        if (f.isSum && f.sum.empty()) f.sum = r->q + "S" + num(++rserial);
        if (!f.printed) { g.loose.push_back(f); return; } if (!f.size) fail(at, "this item needs a PICTURE"); if (g.lines.empty()) fail(at, "COLUMN needs a LINE before it");
        if (plus) { int e = 0; for (const RField& x : g.lines.back().f) e = std::max(e, x.col + x.size - 1); f.col += e; } if (f.col < 1) fail(at, "COLUMN must be 1 or more"); g.lines.back().f.push_back(f);
    }
    int rserial = 0;
    template <class F> static void fields(RGroup& g, F f) { for (RLine& l : g.lines) for (RField& x : l.f) f(x); for (RField& x : g.loose) f(x); }

    void reportData(Report* r) {                          // the hidden record; field names are Q-Fn in order of appearance
        const string& q = r->q; int w = r->cols, fn = 0, gi = 0; for (RGroup& g : r->g) for (RLine& l : g.lines) for (RField& x : l.f) w = std::max(w, x.col + x.size - 1); if (!w) w = 1; r->cols = w;
        gen << "01 " << r->name << (r->global ? " GLOBAL" : "") << ". 05 PAGE-COUNTER PIC S9(6) COMP VALUE 0. 05 LINE-COUNTER PIC S9(6) COMP VALUE 0.\n01 " << q << "W. 05 " << q << "ON PIC 9 VALUE 0. 05 " << q << "T PIC S9(6) COMP VALUE 0. 05 " << q << "PL PIC S9(6) COMP VALUE 0. 05 " << q << "FR PIC 9 VALUE 1. 05 " << q << "FF PIC 9 VALUE 0. 05 " << q << "US PIC 9 VALUE 0. 05 " << q << "B PIC S9(4) COMP VALUE 0. 05 " << q << "NG PIC 9 VALUE 0. 05 " << q << "SUP PIC 9 VALUE 0. 05 " << q << "OUT PIC X(" << w << ").\n";
        for (size_t i = 0; i < r->ctl.size(); i++) gen << "05 " << q << "P" << i << " PIC X(" << r->csize[i] << "). 05 " << q << "N" << i << " PIC X(" << r->csize[i] << ").\n";
        for (RGroup& g : r->g) { gen << "05 " << q << "GI" << ++gi << " PIC 9 VALUE 1.\n"; fields(g, [&](RField& x) { if (x.printed) gen << "05 " << q << "F" << ++fn << " PIC " << (x.pic.empty() ? "X(" + num(x.size) + ")" : x.pic) << x.extra << ".\n"; if (x.isSum) { int d = std::min(x.pic.empty() ? 15 : std::max(x.dig, 1), 31); gen << "05 " << x.sum << " PIC S9(" << d << ")" << (x.dec ? "V9(" + num(x.dec) + ")" : string()) << " COMP-3 VALUE 0.\n"; } }); }
        vector<Tok> v = generated(r->at); insertHere(v); records(nullptr, false);
        r->rec = q + "REC"; gen << "01 " << r->rec << " PIC X(" << std::max<i64>(w + 1, r->f->recLen) << ").\n"; insertHere(generated(r->at)); size_t n0 = P->top.size(); records(r->f, false); r->f->org = 1;
        for (size_t i = n0; i < P->top.size(); i++) { r->f->recs.push_back(P->top[i]); r->f->recLen = std::max(r->f->recLen, P->top[i]->size); } for (Item* i : r->f->recs) setRoot(i, r->f->recs[0]->root, 0);
    }
    static bool same(const vector<Tok>& a, const string& n) { return a.size() >= 1 && a[0].s == n; }

    // ---- hidden paragraphs
    void place(Report* r, RGroup& g, int gno) {          // sets Q-T for the first line of a body group
        const string& q = r->q; string T = q + "T", LC = " LINE-COUNTER OF " + r->name + " ", np = " PERFORM " + q + "NP "; const RLine& a = g.lines[0]; int rest = 0, top = 0; (void)gno;
        for (size_t i = 1; i < g.lines.size(); i++) { if (g.lines[i].how == 1) rest += g.lines[i].n; else top = std::max(top, g.lines[i].n); }
        if (!r->limit) { if (a.how == 0) fail(g.at, "without a PAGE LIMIT only LINE PLUS can be used"); gen << "COMPUTE " << T << " =" << LC << "+ " << std::max(a.n, a.how == 2 ? 1 : a.n) << "\n"; return; }
        int lim = g.type == 5 ? r->foot : r->last;
        gen << "IF " << q << "NG = 1 MOVE 0 TO " << q << "NG IF " << q << "FR = 0" << np << "END-IF END-IF\n"; if (a.how == 2) gen << "IF " << q << "FR = 0" << np << "END-IF\n";
        if (a.how == 0 || (a.how == 2 && a.n)) { gen << "IF" << LC << ">= " << a.n << np << "END-IF MOVE " << a.n << " TO " << T << "\n"; return; }
        int k = a.how == 2 ? 1 : a.n; auto calc = [&] { gen << "IF " << q << "FR = 1 AND" << LC << "< " << r->first << " MOVE " << r->first << " TO " << T << " ELSE COMPUTE " << T << " =" << LC << "+ " << k << " END-IF\n"; }; calc();
        gen << "IF " << q << "FR = 0 AND " << T << " + " << rest << " > " << lim; if (top) gen << " OR " << T << " >= " << top; gen << np; calc(); gen << "END-IF\n";
    }
    void groupCode(Report* r, RGroup& g, int gno, int& fn) {
        const string& q = r->q; string T = q + "T", LC = " LINE-COUNTER OF " + r->name + " "; gen << q << "G" << gno << ".\n"; auto bf = g.name.empty() ? before.end() : before.find(g.name);
        gen << "MOVE 0 TO " << q << "SUP\n"; if (bf != before.end()) gen << "PERFORM " << bf->second << "\n"; 
        gen << "IF " << q << "SUP = 0\n"; if (!g.cond.empty()) gen << "IF" << splice(g.cond) << "\n";
        bool body = g.type >= 3 && g.type <= 5;
        for (size_t i = 0; i < g.lines.size(); i++) {
            const RLine& l = g.lines[i];
            if (i == 0) {
                if (body) place(r, g, gno);
                else if (l.how == 2) { gen << "PERFORM " << q << "NPX COMPUTE " << T << " = " << (l.n ? l.n : std::max(1, r->head)) << "\n"; }
                else if (l.how == 0) gen << "MOVE " << l.n << " TO " << T << "\n";
                else { int base = g.type <= 2 ? std::max(0, r->head - 1) : r->foot; gen << "IF" << LC << "< " << base << " COMPUTE " << T << " = " << base + l.n << " ELSE COMPUTE " << T << " =" << LC << "+ " << l.n << " END-IF\n"; }
            }
            else if (l.how == 1) gen << "ADD " << l.n << " TO " << T << "\n"; else gen << "MOVE " << l.n << " TO " << T << "\n";
            if (!l.cond.empty()) gen << "IF" << splice(l.cond) << "\n"; gen << "MOVE SPACES TO " << q << "OUT\n";
            for (const RField& x : l.f) {
                string F = q + "F" + num(++fn); bool calc = false; int d = 0; for (const Tok& y : x.src) { if (y.k == T::Op) { if (y.s == "(") d++; else if (y.s == ")") d--; else if (d == 0 && y.s != "&") calc = true; } } if (x.src.size() && x.src[0].k == T::Op && x.src[0].s == "(") calc = true; if (x.src.size() == 2 && x.src[1].k == T::Num) calc = false;
                if (x.group) gen << "IF " << q << "GI" << gno << " = 1\n"; if (!x.cond.empty()) gen << "IF" << splice(x.cond) << "\n";
                if (x.isSum) gen << "MOVE " << x.sum << " OF " << q << "W TO " << F << "\n"; else if (calc || x.round) gen << "COMPUTE " << F << (x.round ? " ROUNDED" : "") << " =" << splice(x.src) << "\n"; else gen << "MOVE" << splice(x.src) << "TO " << F << "\n";
                gen << "MOVE " << F << "(1:" << x.size << ") TO " << q << "OUT(" << x.col << ":" << x.size << ")\n"; if (!x.cond.empty()) gen << "END-IF\n"; if (x.group) gen << "END-IF\n";
            }
            gen << "PERFORM " << q << "PUT\n"; if (!l.cond.empty()) gen << "END-IF\n";
        }
        if (body && !g.lines.empty()) gen << "MOVE 0 TO " << q << "FR\n"; gen << "MOVE 0 TO " << q << "GI" << gno << "\n";
        if (g.next) {
            if (g.type == 5) gen << "IF " << q << "B = " << g.level << "\n";
            if (g.next == 3) gen << (g.type == 1 ? "PERFORM " + q + "NPX\n" : g.type == 7 || g.type == 2 || g.type == 6 ? string("CONTINUE\n") : "MOVE 1 TO " + q + "NG\n");
            else if (g.next == 2) gen << "ADD " << g.nextN << " TO" << LC << "\n"; else gen << "IF " << g.nextN << " >" << LC << "MOVE " << g.nextN << " TO" << LC << "ELSE MOVE 1 TO " << q << "NG END-IF\n";
            if (g.type == 5) gen << "END-IF\n";
        }
        if (!g.cond.empty()) gen << "END-IF\n"; gen << "END-IF.\n";
    }
    RField* counter(Report* r, const string& n, int& g) { RField* h = nullptr; for (size_t i = 0; i < r->g.size(); i++) fields(r->g[i], [&](RField& x) { if (x.isSum && x.sum == n) { h = &x; g = (int)i; } }); return h; }
    void reportCode(Report* r) {
        const string& q = r->q; string LC = " LINE-COUNTER OF " + r->name + " ", PC = " PAGE-COUNTER OF " + r->name + " "; int base = r->final ? 1 : 0, nc = (int)r->ctl.size() + base, fn = 0; auto of = [&](int ty) { for (size_t i = 0; i < r->g.size(); i++) if (r->g[i].type == ty) return (int)i + 1; return 0; };
        int rh = of(1), ph = of(2), pf = of(6), rf = of(7); auto run = [&](int g) { if (g) gen << "PERFORM " << q << "G" << g << "\n"; }; auto cg = [&](int ty, int lv) { int k = 0; for (size_t i = 0; i < r->g.size(); i++) if (r->g[i].type == ty && r->g[i].level == lv) k = (int)i + 1; return k; }; string sumOf = " OF " + q + "W";
        auto all = [&](const string& w) { for (size_t i = 0; i < r->g.size(); i++) gen << "MOVE " << w << " TO " << q << "GI" << i + 1 << "\n"; };
        gen << q << "I. MOVE 1 TO " << q << "ON " << PC << q << "FR MOVE 0 TO" << LC << q << "PL " << q << "B " << q << "NG MOVE " << q << "US TO " << q << "FF\n"; all("1"); for (RGroup& g : r->g) fields(g, [&](RField& x) { if (x.isSum) gen << "MOVE 0 TO " << x.sum << sumOf << "\n"; }); gen << ".\n";
        // one line: blank lines up to it, then the text. The first line of a later page starts with a form feed.
        gen << q << "PUT. PERFORM UNTIL " << q << "PL >= " << q << "T - 1 MOVE SPACES TO " << r->rec << " PERFORM " << q << "WR END-PERFORM IF " << q << "FF = 1 MOVE " << q << "OUT TO " << r->rec << "(2:) ELSE MOVE " << q << "OUT TO " << r->rec << " END-IF PERFORM " << q << "WR MOVE " << q << "T TO" << LC << ".\n";
        gen << q << "WR. IF " << q << "FF = 1 MOVE X\"0C\" TO " << r->rec << "(1:1) MOVE 0 TO " << q << "FF END-IF WRITE " << r->rec << " MOVE 1 TO " << q << "US ADD 1 TO " << q << "PL.\n";
        gen << q << "NP.\n"; run(pf); gen << "PERFORM " << q << "NPX\n"; run(ph); gen << ".\n" << q << "NPX. ADD 1 TO" << PC << "MOVE 0 TO" << LC << q << "PL MOVE 1 TO " << q << "FF " << q << "FR\n"; all("1"); gen << ".\n";
        gen << q << "ST. MOVE 2 TO " << q << "ON\n"; run(rh); run(ph); for (size_t i = 0; i < r->ctl.size(); i++) gen << "MOVE" << splice(r->ctl[i]) << "(1:" << r->csize[i] << ") TO " << q << "P" << i << "\n"; for (int i = 1; i <= nc; i++) run(cg(3, i)); gen << ".\n";
        // level n of a control break: roll its sums forward, print, clear
        for (int i = 1; i <= nc; i++) {
            gen << q << "C" << i << ".\n"; int g = cg(5, i);
            if (g) { RGroup& G = r->g[(size_t)g - 1]; fields(G, [&](RField& x) { if (x.isSum) for (auto& v : x.sums) { int h = -1; if (v.size() == 1 && counter(r, v[0].s, h) && h == g - 1) gen << "ADD " << v[0].s << sumOf << " TO " << x.sum << sumOf << "\n"; } });
                for (size_t k = 0; k < r->g.size(); k++) if ((int)k != g - 1) fields(r->g[k], [&](RField& x) { if (x.isSum) for (auto& v : x.sums) { int h = -1; if (v.size() == 1 && counter(r, v[0].s, h) && h == g - 1) gen << "ADD " << v[0].s << sumOf << " TO " << x.sum << sumOf << "\n"; } }); run(g); }
            for (RGroup& G : r->g) fields(G, [&](RField& x) { if (!x.isSum) return; int lv = G.level; if (!x.reset.empty()) { lv = 0; if (x.reset == "FINAL") lv = 1; for (size_t k = 0; k < r->ctl.size(); k++) if (same(r->ctl[k], x.reset)) lv = (int)k + base + 1; if (!lv) fail(x.at, x.reset + " is not in the CONTROLS of " + r->name); } if (lv == i) gen << "MOVE 0 TO " << x.sum << sumOf << "\n"; }); gen << ".\n";
        }
        auto old = [&] { for (size_t i = 0; i < r->ctl.size(); i++) { string c = splice(r->ctl[i]), z = "(1:" + num(r->csize[i]) + ")"; gen << "MOVE" << c << z << " TO " << q << "N" << i << " MOVE " << q << "P" << i << " TO" << c << z << "\n"; } };
        gen << q << "CK. MOVE 0 TO " << q << "B\n"; for (size_t i = 0; i < r->ctl.size(); i++) gen << "IF " << q << "B = 0 AND" << splice(r->ctl[i]) << "(1:" << r->csize[i] << ") NOT = " << q << "P" << i << " MOVE " << (int)i + base + 1 << " TO " << q << "B END-IF\n";
        gen << "IF " << q << "B > 0\n"; old(); for (int i = nc; i > base; i--) gen << "IF " << q << "B <= " << i << " PERFORM " << q << "C" << i << " END-IF\n"; for (size_t i = 0; i < r->ctl.size(); i++) gen << "MOVE " << q << "N" << i << " TO" << splice(r->ctl[i]) << "(1:" << r->csize[i] << ") " << q << "P" << i << "\n"; all("1");
        for (int i = base + 1; i <= nc; i++) if (cg(3, i)) { gen << "IF " << q << "B <= " << i << "\n"; run(cg(3, i)); gen << "END-IF\n"; } gen << "END-IF.\n";
        for (size_t k = 0; k <= r->g.size(); k++) {       // GENERATE detail; the last round is GENERATE report
            bool rep = k == r->g.size(); if (!rep && r->g[k].type != 4) continue; gen << q << (rep ? string("D0") : "D" + num((i64)k + 1)) << ". IF " << q << "ON = 0 DISPLAY \"GENERATE before INITIATE " << r->name << "\" MOVE 1 TO RETURN-CODE STOP RUN END-IF IF " << q << "ON = 1 PERFORM " << q << "ST ELSE PERFORM " << q << "CK END-IF\n";
            for (RGroup& G : r->g) fields(G, [&](RField& x) { if (!x.isSum) return; if (!x.upon.empty()) { bool on = false; for (const Tok& u : x.upon) if (!rep && r->g[k].name == u.s) on = true; if (!on) return; } for (auto& v : x.sums) { int h = -1; if (v.size() == 1 && counter(r, v[0].s, h)) continue; gen << "ADD" << splice(v) << "TO " << x.sum << sumOf << "\n"; } }); if (!rep) run((int)k + 1); gen << ".\n";
        }
        gen << q << "E. IF " << q << "ON = 2\n"; old(); gen << "MOVE 1 TO " << q << "B\n"; for (int i = nc; i > 0; i--) gen << "PERFORM " << q << "C" << i << "\n"; run(pf); run(rf); for (size_t i = 0; i < r->ctl.size(); i++) gen << "MOVE " << q << "N" << i << " TO" << splice(r->ctl[i]) << "(1:" << r->csize[i] << ")\n"; gen << "END-IF MOVE 0 TO " << q << "ON.\n";
        for (size_t i = 0; i < r->g.size(); i++) groupCode(r, r->g[i], (int)i + 1, fn);
    }
    bool reportEnd() {                                    // at the end of the PROCEDURE DIVISION; true if code was added
        vector<Report*> mine; for (Report* r : reps) if (r->f && std::find(P->files.begin(), P->files.end(), r->f) != P->files.end()) mine.push_back(r); if (mine.empty() || P->reportsDone) return false; P->reportsDone = true;
        gen << "CB-RW-END SECTION. CB-RW-STOP. GOBACK.\n"; for (Report* r : mine) { reportCode(r); } insertHere(generated(mine[0]->at)); return true;
    }
    St* reportStmt(const string& k, St* s) {              // INITIATE, GENERATE, TERMINATE
        vector<Tok> names; do names.push_back(word("report name")); while (k != "GENERATE" && tk().k == T::Word && report(tk().s));
        for (const Tok& n : names) {
            Report* r = report(n.s); string what;
            if (k == "GENERATE") { if (r) what = "D0"; else for (Report* x : reps) for (size_t i = 0; i < x->g.size(); i++) if (x->g[i].type == 4 && x->g[i].name == n.s) { r = x; what = "D" + num((i64)i + 1); } if (!r) fail(n, n.s + " is not a DETAIL group or a report"); }
            else { if (!r) fail(n, n.s + " is not a report"); what = k == "INITIATE" ? "I" : "E"; } gen << " PERFORM " << r->q << what;
        }
        s->k = "CONTINUE"; insertHere(generated(s->at)); return s;
    }

    // ------------------------------------------------------ SCREEN SECTION --
    enum { sHigh = 1, sLow = 2, sRev = 4, sUnder = 8, sBlink = 16, sBlankScr = 32, sBlankLine = 64, sEOL = 128, sEOS = 256, sBell = 512, sSecure = 1024, sAuto = 2048, sReq = 4096, sFull = 8192, sInput = 16384, sUpper = 32768, sLower = 65536, sUpdate = 1 << 20 };
    Item* hiddenItem(Item* i, i64 size) { static int serial = 0; i->name = "SCREEN-FIELD"; i->level = 77; i->root = i; i->prog = P; i->label = "SF_" + num(++serial); i->size = size; P->hidden.push_back(i); return i; }
    Item* picBuf(const string& pic, const Tok& at, bool just, bool blankZ) { Item* i = new Item; i->pic = pic; i->at = at; picture(i, at); i->just = just; i->blankZ = blankZ; i64 n = i->size; if (i->kind == 1 && i->sign) { i->sep = i->lead = true; n++; } return hiddenItem(i, n); }
    Item* likeBuf(Item* o, const Tok& at) {               // room to show and type a value of item o
        if (!o->numeric()) { Item* i = new Item; i->at = at; i->kind = 0; return hiddenItem(i, std::min<i64>(o->size, 255)); }
        int d = std::max(0, o->scale), n = std::max(1, std::min(o->digits, 18) - o->scale); if (o->kind >= 4) { n = 10; d = 4; } if (!o->sign && !d) return picBuf("9(" + num(n) + ")", at, false, false);
        string p = o->sign ? "-(" + num(n) + ")9" : n > 1 ? "Z(" + num(n - 1) + ")9" : "9"; if (d) p += string(1, Lexer::comma ? ',' : '.') + "9(" + num(d) + ")"; return picBuf(p, at, false, false);
    }
    bool attribute(SField& f) {                           // one attribute of a screen item or of WITH
        static const std::map<string, int> a = { {"HIGHLIGHT",sHigh},{"BOLD",sHigh},{"HIGH",sHigh},{"LOWLIGHT",sLow},{"LOW",sLow},{"REVERSE-VIDEO",sRev},{"REVERSED",sRev},{"REVERSE",sRev},{"UNDERLINE",sUnder},{"UNDERLINED",sUnder},{"BLINK",sBlink},{"BLINKING",sBlink},{"BELL",sBell},{"BEEP",sBell},
            {"SECURE",sSecure},{"NO-ECHO",sSecure},{"PASSWORD",sSecure},{"AUTO",sAuto},{"AUTO-SKIP",sAuto},{"AUTOTERMINATE",sAuto},{"REQUIRED",sReq},{"EMPTY-CHECK",sReq},{"FULL",sFull},{"LENGTH-CHECK",sFull},{"UPPER",sUpper},{"LOWER",sLower},{"UPDATE",sUpdate},{"OVERLINE",0},{"PROMPT",0} };
        if (tk().k != T::Word) return false; auto q = a.find(tk().s); if (q != a.end()) { p++; f.flags |= q->second; if (q->first == "PROMPT") { acc("CHARACTER"); acc("IS"); if (tk().k == T::Str) p++; } return true; }
        if (is("BLANK") && (is("SCREEN", 1) || is("LINE", 1))) { f.flags |= is("SCREEN", 1) ? sBlankScr : sBlankLine; p += 2; return true; }
        if (is("ERASE")) { p++; acc("TO"); acc("END"); acc("OF"); if (acc("EOL") || acc("LINE")) f.flags |= sEOL; else if (acc("EOS") || acc("SCREEN")) f.flags |= sEOS; else err("EOL or EOS expected"); return true; }
        bool fg = is("FOREGROUND-COLOR") || is("FOREGROUND-COLOUR"), bg = is("BACKGROUND-COLOR") || is("BACKGROUND-COLOUR"); if (fg || bg) { p++; acc("IS"); Ex* e = tk().k == T::Num ? numLit() : reference(); needNum(e); if (e->k == X::Num && e->l.s.size() > 1) fail(e->at, "a colour is 0 to 7"); (fg ? f.fg : f.bg) = e; return true; }
        return false;
    }
    bool position(SField& f) {                            // LINE ... and COLUMN ...
        bool l = is("LINE") || is("LINES"); if (!l && !is("COLUMN") && !is("COL") && !is("POSITION") && !is("POS")) return false; p++; acc("NUMBER"); acc("IS"); int how = 1; if (acc("PLUS") || accOp("+")) how = 2;
        Ex* e = tk().k == T::Num ? numLit() : tk().k == T::Word && known(tk().s) ? reference() : nullptr; if (!e) { if (how == 1) err("a number is expected"); e = numEx(1); } needNum(e); if (l) { f.lh = how; f.l = e; } else { f.ch = how; f.c = e; } return true;
    }
    void screenSection() {
        p += 2; dot(); struct Node { int level; size_t start; string name; SField f; }; vector<Node> st; auto close = [&](int level) { while (!st.empty() && st.back().level >= level) { if (!st.back().name.empty()) P->screens[st.back().name] = { st.back().start, P->screen.size() }; st.pop_back(); } };
        while (tk().k == T::Num) guard([&] {
            Tok lv = t[p++]; int level = atoi(lv.s.c_str()); if (level < 1 || level > 49) fail(lv, "level number must be 01 to 49"); close(level); if (level > 1 && st.empty()) fail(lv, "a screen starts with level 01"); SField f; f.at = tk(); string name;
            static const int pass = sHigh | sLow | sRev | sUnder | sBlink | sSecure | sAuto | sReq | sFull | sUpper | sLower; if (!st.empty()) { const SField& u = st.back().f; f.flags = u.flags & pass; f.fg = u.fg; f.bg = u.bg; }
            static const std::set<string> cl = { "LINE","COLUMN","COL","BLANK","ERASE","BELL","BEEP","HIGHLIGHT","LOWLIGHT","REVERSE-VIDEO","UNDERLINE","BLINK","FOREGROUND-COLOR","BACKGROUND-COLOR","VALUE","PIC","PICTURE","FROM","TO","USING","SECURE","AUTO","REQUIRED","FULL","JUST","JUSTIFIED","SIGN","USAGE","PROMPT","OCCURS","FILLER" };
            if (tk().k == T::Word && !cl.count(tk().s)) { name = t[p++].s; if (P->screens.count(name) || known(name)) fail(f.at, name + " is already defined"); P->screens[name] = { 0, 0 }; } else acc("FILLER");
            string pic; Tok pat; bool just = false, bz = false;
            while (tk().k != T::Dot) {
                if (position(f) || (!(is("BLANK") && (is("WHEN", 1) || is("ZERO", 1))) && attribute(f))) continue;
                if (is("PIC") || is("PICTURE")) { p++; if (tk().k != T::Pic) err("picture string expected"); pat = tk(); pic = t[p++].s; }
                else if (acc("VALUE")) { acc("IS"); f.src = operand(); if (f.src->k != X::Str && f.src->k != X::Num && f.src->k != X::Fig) fail(f.at, "VALUE needs a literal"); }
                else if (acc("FROM")) f.src = operand(); else if (acc("TO")) { f.dst = reference(); f.flags |= sInput; } else if (acc("USING")) { f.src = f.dst = reference(); f.flags |= sInput; }
                else if (acc("JUST") || acc("JUSTIFIED")) { acc("RIGHT"); just = true; } else if (acc("BLANK")) { acc("WHEN"); if (!acc("ZERO") && !acc("ZEROS")) need("ZEROES"); bz = true; }
                else if (acc("SIGN")) { acc("IS"); if (!acc("LEADING")) need("TRAILING"); if (acc("SEPARATE")) acc("CHARACTER"); } else if (acc("USAGE")) { acc("IS"); need("DISPLAY"); } else if (is("OCCURS")) err("OCCURS is not supported in the SCREEN SECTION");
                else err("\"" + tk().raw + "\" is not a screen clause that COB64 knows");
            }
            dot(); if (!pic.empty()) { if (!f.src && !f.dst) fail(f.at, "an item with a PICTURE needs FROM, TO, USING or VALUE"); f.buf = picBuf(pic, pat, just, bz); } else if (f.dst) f.buf = likeBuf(f.dst->it, f.at);
            if (f.buf && f.buf->size > 255 && f.dst) fail(f.at, "an input field can have at most 255 characters");
            size_t start = P->screen.size(); bool leaf = f.src || f.dst; if (leaf || f.lh || f.ch || (f.flags & (sBlankScr | sBlankLine | sEOL | sEOS | sBell))) P->screen.push_back(f);
            if (leaf) { if (!name.empty()) P->screens[name] = { start, P->screen.size() }; } else st.push_back({ level, start, name, f });
        });
        close(0);
    }
    const std::pair<size_t, size_t>* screenName(const string& n, Prog** own = nullptr) const { for (Prog* q = P; q; q = q->outer) { auto i = q->screens.find(n); if (i != q->screens.end()) { if (own) *own = q; return &i->second; } } return nullptr; }
    bool takeScreen(St* s) { Prog* o = P; if (tk().k != T::Word || known(tk().s)) return false; const std::pair<size_t, size_t>* r = screenName(tk().s, &o); if (!r) return false; p++; for (size_t i = r->first; i < r->second; i++) s->scr.push_back(o->screen[i]); s->f1 = true; return true; }
    // LINE n COLUMN m | AT llcc, and WITH attributes, after an operand of DISPLAY or ACCEPT
    bool placed(SField& f) {
        bool any = false; for (;;) {
            if (acc("AT")) { if (is("LINE") || is("COLUMN") || is("COL")) continue; Ex* e = tk().k == T::Num ? numLit() : reference(); needNum(e); int d = e->k == X::Num ? (int)e->l.s.size() : e->it->digits; f.l = e; f.lh = f.ch = 1; f.div = d > 4 ? 1000 : 100; any = true; continue; }
            if (position(f)) { any = true; continue; } if (is("WITH") && !is("NO", 1)) { p++; if (!attribute(f)) err("a screen attribute is expected"); any = true; continue; } if (attribute(f)) { any = true; continue; } return any;
        }
    }
    void crtStatus(St* s) { for (Prog* q = P; q; q = q->outer) if (!q->crt.empty()) { Item* i = lookup(q->crt, s->at); if (!i->numeric() && i->size < 4) fail(s->at, "the CRT STATUS item " + q->crt + " needs 4 positions"); s->t.push_back(refTo(i)); return; } }

    // ---------------------------------------------------- procedure division --
    void procedure() {
        p += 2;
        if (acc("USING")) { bool val = false; do { acc("BY"); if (acc("REFERENCE")) val = false; else if (acc("VALUE")) val = true; Tok n = word("parameter name"); Item* i = lookup(n.s, n); if (!i->linkage || i->parent) fail(n, n.s + " must be an 01 or 77 item in the LINKAGE SECTION"); if (val && i->kind != 2) fail(n, "a BY VALUE parameter must be a COMP or COMP-5 item"); i->byValue = val; P->params.push_back(i); } while (tk().k == T::Word && !is("RETURNING")); }
        if (acc("RETURNING")) err("RETURNING is not supported");
        dot(); int section = -1; bool decl = false; newPara("", false, -1);
        if (is("DECLARATIVES")) { p++; dot(); decl = true; }
        for (;;) {
            if (tk().k == T::Eof) { if (reportEnd()) continue; break; }
            if (is("END") && is("DECLARATIVES", 1)) { p += 2; dot(); decl = false; P->declEnd = (int)P->paras.size(); section = -1; newPara("", false, -1); continue; }
            if ((is("END") && is("PROGRAM", 1)) || is("IDENTIFICATION") || is("ID") || (is("PROGRAM-ID") )) { if (reportEnd()) continue; break; }
            if (tk().k == T::Dot) { p++; continue; }
            if ((tk().k == T::Word || tk().k == T::Num) && is("SECTION", 1)) {
                section = newPara(tk().s, true, -1); p += 2; if (tk().k == T::Num) p++; dot();
                if (decl && is("USE")) { p++; acc("GLOBAL"); if (acc("BEFORE")) { need("REPORTING"); before[word("report group").s] = P->paras[(size_t)section].name; dot(); continue; } acc("AFTER"); acc("STANDARD"); if (!acc("EXCEPTION")) need("ERROR"); need("PROCEDURE"); acc("ON"); while (tk().k == T::Word) { if (acc("INPUT") || acc("OUTPUT") || acc("I-O") || acc("EXTEND")) { for (FileD* f : P->files) if (f->decl < 0) f->decl = section; } else file(word("file name"))->decl = section; } dot(); }
                continue;
            }
            if ((tk().k == T::Word && !verbs().count(tk().s)) || tk().k == T::Num) { if (tk(1).k == T::Dot) { newPara(tk().s, false, section); p += 2; continue; } }
            guard([&] { Sentence s; s.para = (int)P->paras.size() - 1; s.b = stmts(); if (s.b.empty()) err("\"" + tk().raw + "\" is not a statement"); if (tk().k != T::Dot && tk().k != T::Eof) err("\"" + tk().raw + "\" was not expected here"); if (tk().k == T::Dot) p++; P->body.push_back(s); });
        }
        resolve();
    }
    int newPara(const string& n, bool sec, int sect) {
        Para q; q.name = n; q.section = sec; q.sect = sect; q.at = tk(); static int serial = 0; q.id = ++serial;
        for (Para& o : P->paras) if (!n.empty() && o.name == n && o.sect == sect && o.section == sec) fail(tk(), n + " is already defined");
        q.label = "P" + num(q.id) + (n.empty() ? "" : "_" + id(n)); P->paras.push_back(q); return (int)P->paras.size() - 1;
    }
    vector<St*> perf;                                     // statements with paragraph names to look up
    int findPara(const string& n, const string& sec, const Tok& at, int from) {
        int hit = -1, cnt = 0, cs = -1; if (from >= 0) cs = P->paras[(size_t)from].section ? from : P->paras[(size_t)from].sect;
        for (size_t i = 0; i < P->paras.size(); i++) { Para& q = P->paras[i]; if (q.name != n) continue; if (!sec.empty() && (q.sect < 0 || P->paras[(size_t)q.sect].name != sec)) continue; if (sec.empty() && q.sect >= 0 && q.sect == cs) return (int)i; hit = (int)i; cnt++; }
        if (!cnt) fail(at, "there is no paragraph or section named " + n); if (cnt > 1) fail(at, n + " is in more than one section; qualify it with OF"); return hit;
    }
    void resolve() {
        for (size_t i = 0; i < P->paras.size(); i++) { P->paras[i].first = (int)i; P->paras[i].last = (int)i; if (P->paras[i].section) for (size_t k = i + 1; k < P->paras.size() && P->paras[k].sect == (int)i; k++) P->paras[i].last = (int)k; }
        for (FileD* f : P->files) if (f->decl >= 0) P->paras[(size_t)P->paras[(size_t)f->decl].last].exits = true;
        for (St* s : perf) if (s->k == "GO" && s->p1.empty()) s->n = -1; else try {
            auto ends = [&](const string& a, const string& as, const Tok& at, const string& b, const string& bs, const Tok& bt, int& from, int& to) { from = findPara(a, as, at, s->m); to = b.empty() ? from : findPara(b, bs, bt, s->m); to = P->paras[(size_t)to].last; if (s->k != "GO") P->paras[(size_t)to].exits = true; };
            int a, b; ends(s->p1, s->p2, s->pat1, s->p3, s->p4, s->pat2, a, b); s->n = a; s->m = b;
        } catch (const CompileError& x) { report(x); errors++; }
        perf.clear();
    }
    void paraName(St* s, string& n, string& sec, Tok& at) { at = tk(); if (tk().k != T::Word && tk().k != T::Num) err("paragraph name expected"); n = t[p++].s; if (is("OF") || is("IN")) { p++; sec = word("section name").s; } (void)s; }
    void paraRange(St* s) { s->m = (int)P->paras.size() - 1; paraName(s, s->p1, s->p2, s->pat1); if (acc("THRU") || acc("THROUGH")) paraName(s, s->p3, s->p4, s->pat2); perf.push_back(s); }

    FileD* file(const Tok& n) { for (Prog* q = P; q; q = q->outer) for (FileD* f : q->files) if (f->name == n.s) return f; fail(n, n.s + " is not a file"); }
    St* mk(const char* k) const { St* s = new St; s->k = k; s->at = tk(); return s; }
    Body stmts() {
        Body b; while (tk().k == T::Word && verbs().count(tk().s)) { b.push_back(statement()); } return b;
    }
    Body some(const char* where) { Body b = stmts(); if (b.empty()) err(string("a statement is expected after ") + where); return b; }

    // ON SIZE ERROR, AT END and the like: b[0] when it happened, b[1] when it did not
    bool notAhead(const char* a, const char* b = nullptr) const { if (!is("NOT")) return false; size_t n = 1; if (is("ON", n) || is("AT", n)) n++; return is(a, n) || (b && is(b, n)); }
    void twoWays(St* s, const char* w1, const char* w2, const char* text) {
        s->b.resize(2);
        for (;;) {
            bool no = notAhead(w1); size_t n = no ? 1 : 0; if (is("ON", n) || is("AT", n)) n++;
            if (!is(w1, n) || (w2 && !is(w2, n + 1))) break;
            p += n + 1 + (w2 ? 1 : 0); if (!w2 && string(w1) == "INVALID") acc("KEY"); (no ? s->f3 : s->f2) = true; s->b[no ? 1 : 0] = some(text);
        }
    }
    void sizeError(St* s) { twoWays(s, "SIZE", "ERROR", "SIZE ERROR"); }
    void targets(St* s, bool gv) { do { Ex* e = target(true); if (!gv && e->it->kind == 6) fail(e->at, e->at.s + " is an edited item; use GIVING"); s->t.push_back(e); s->flag.push_back(acc("ROUNDED")); if (s->flag.back() && is("MODE")) { p++; acc("IS"); p++; } } while (tk().k == T::Word && !verbs().count(tk().s) && known(tk().s) && !is("GIVING")); }
    bool operandAhead() const { return isLit() || op("(") || op("-") || is("FUNCTION") || ((is("LENGTH") || is("ADDRESS")) && is("OF", 1)) || (tk().k == T::Word && !verbs().count(tk().s) && known(tk().s)); }

    St* statement() {
        Tok v = tk(); St* s = mk(v.s.c_str()); p++; const string& k = v.s;
        if (k == "CONTINUE") return s;
        if (k == "NEXT") { need("SENTENCE"); return s; }
        if (k == "GOBACK") return s;
        if (k == "STOP") { if (!acc("RUN")) { if (tk().k == T::Str || tk().k == T::Num) { s->k = "PAUSE"; s->e.push_back(operand()); return s; } need("RUN"); } if (acc("RETURNING") || acc("GIVING") || tk().k == T::Num) s->e.push_back(numOperand()); return s; }
        if (k == "EXIT") { s->s = "PARA0"; if (acc("PROGRAM")) s->s = "PROGRAM"; else if (acc("PERFORM")) s->s = acc("CYCLE") ? "CYCLE" : "PERFORM"; else if (acc("PARAGRAPH")) s->s = "PARAGRAPH"; else if (acc("SECTION")) s->s = "SECTION"; return s; }
        if (k == "MOVE") return move(s);
        if (k == "DISPLAY") return display(s);
        if (k == "ACCEPT") return accept(s);
        if (k == "ADD" || k == "SUBTRACT" || k == "MULTIPLY" || k == "DIVIDE" || k == "COMPUTE") return arithmetic(s);
        if (k == "IF") {
            s->c = condition(); acc("THEN"); s->b.resize(2); s->b[0] = some("IF"); if (acc("ELSE")) s->b[1] = some("ELSE"); acc("END-IF"); return s;
        }
        if (k == "EVALUATE") return evaluate(s);
        if (k == "PERFORM") return perform(s);
        if (k == "GO") {
            acc("TO"); s->k = "GO"; s->n = -1; if (tk().k == T::Dot) { s->m = (int)P->paras.size() - 1; return s; } paraRange(s); St* f = s; while (tk().k == T::Num || (tk().k == T::Word && !verbs().count(tk().s) && !is("DEPENDING") && !is("ELSE") && !is("END-IF") && !is("WHEN") && !is("OR"))) { if (tk().k == T::Word && tk().s.compare(0, 4, "END-") == 0) break; St* g = mk("GO"); paraRange(g); f->sub.push_back(g); }
            if (acc("DEPENDING")) { acc("ON"); s->e.push_back(numOperand()); } else if (!s->sub.empty()) err("DEPENDING ON expected"); return s;
        }
        if (k == "INITIATE" || k == "GENERATE" || k == "TERMINATE") return reportStmt(k, s);
        if (k == "SUPPRESS") { acc("PRINTING"); s->k = "CONTINUE"; for (Report* r : reps) gen << " MOVE 1 TO " << r->q << "SUP"; insertHere(generated(s->at)); return s; }
        if (k == "ALTER") {
            do { St* q = mk("ALTER1"); q->sub.push_back(mk("GO")); q->sub.push_back(mk("GO")); paraRange(q->sub[0]); need("TO"); if (acc("PROCEED")) need("TO"); paraRange(q->sub[1]); s->sub.push_back(q); } while (tk().k == T::Num || (tk().k == T::Word && !verbs().count(tk().s) && !is("ELSE") && !is("WHEN") && tk().s.compare(0, 4, "END-") != 0)); return s;
        }
        if (k == "ALLOCATE") {
            if (tk().k == T::Word && known(tk().s) && !is("CHARACTERS", 1)) { Ex* r = reference(); if (!r->it->linkage || r->it->parent) fail(r->at, r->at.s + " must be BASED or a LINKAGE SECTION item"); s->t.push_back(r); Ex* l = mkEx(X::Len); l->a = { r }; s->e.push_back(l); }
            else { s->t.push_back(nullptr); s->e.push_back(numExpr()); need("CHARACTERS"); }
            s->f1 = acc("INITIALIZED"); if (acc("RETURNING")) s->t.push_back(pointer()); else if (!s->t[0]) err("RETURNING expected"); return s;
        }
        if (k == "FREE") { do { if (is("ADDRESS")) { Ex* a = address(); s->t.push_back(a->a[0]); s->flag.push_back(true); } else { s->t.push_back(pointer()); s->flag.push_back(false); } } while (operandAhead()); return s; }
        if (k == "INITIALIZE") { do s->t.push_back(target(false)); while (operandAhead()); if (acc("WITH")) { need("FILLER"); s->f1 = true; }
            if (acc("REPLACING")) do {
                static const char* cat[] = { "ALPHABETIC", "ALPHANUMERIC", "NUMERIC", "ALPHANUMERIC-EDITED", "NUMERIC-EDITED" }; int c = -1; for (int n = 0; n < 5; n++) if (acc(cat[n])) { c = n; break; } if (c < 0) err("NUMERIC, ALPHANUMERIC or another kind of data is expected");
                acc("DATA"); need("BY"); St* q = mk("BY"); q->n = c; q->e.push_back(operand()); if (c == 2 || c == 4) needNum(q->e[0]); else textEx(q->e[0]); s->sub.push_back(q);
            } while (is("ALPHABETIC") || is("ALPHANUMERIC") || is("NUMERIC") || is("ALPHANUMERIC-EDITED") || is("NUMERIC-EDITED"));
            return s; }
        if (k == "SET") return setStmt(s);
        if (k == "STRING") return stringStmt(s);
        if (k == "UNSTRING") return unstring(s);
        if (k == "INSPECT") return inspect(s);
        if (k == "SEARCH") return search(s);
        if (k == "CALL") return call(s);
        if (k == "CANCEL") { do s->e.push_back(operand()); while (tk().k == T::Str || operandAhead()); return s; }
        if (k == "OPEN") {
            int m = 0; do { if (acc("INPUT")) m = 1; else if (acc("OUTPUT")) m = 2; else if (acc("I-O")) m = 3; else if (acc("EXTEND")) m = 4; else if (!m) err("INPUT, OUTPUT, I-O or EXTEND expected"); St* o = mk("OPEN1"); o->file = file(word("file name")); o->n = m; if (o->file->sd) fail(o->at, "a sort file cannot be opened"); s->sub.push_back(o); if (acc("WITH")) { acc("NO"); acc("LOCK"); acc("REWIND"); } } while (tk().k == T::Word && (is("INPUT") || is("OUTPUT") || is("I-O") || is("EXTEND") || isFile()));
            return s;
        }
        if (k == "CLOSE") { do { St* o = mk("CLOSE1"); o->file = file(word("file name")); s->sub.push_back(o); if (acc("WITH")) { acc("NO"); acc("LOCK"); acc("REWIND"); } } while (isFile()); return s; }
        if (k == "READ") {
            s->file = file(word("file name")); if (acc("NEXT")) s->n = 1; else if (acc("PREVIOUS")) s->n = 2; acc("RECORD"); if (acc("WITH")) { acc("NO"); acc("LOCK"); }
            if (acc("INTO")) s->t.push_back(target(false)); if (acc("KEY")) { acc("IS"); s->p1 = word("key name").s; if (is("OF") || is("IN")) p += 2; } if (acc("WITH")) { acc("NO"); acc("LOCK"); }
            fileEnds(s); acc("END-READ"); return s;
        }
        if (k == "WRITE" || k == "REWRITE" || k == "RELEASE") {
            Tok n = tk(); Ex* r = target(false); s->t.push_back(r); s->file = r->it->file; if (!s->file) fail(n, n.s + " is not the record of a file"); if (acc("FROM")) s->e.push_back(operand());
            if (k == "RELEASE") return s;
            s->n = -1; if (is("BEFORE") || is("AFTER") || is("ADVANCING")) { s->f1 = is("BEFORE"); if (!is("ADVANCING")) p++; acc("ADVANCING"); if (acc("PAGE") || (tk().k == T::Word && P->mnem.count(tk().s) && (p++, true))) s->n = 1000; else { s->e.resize(2); s->e[1] = numOperand(); s->n = 0; if (!acc("LINE")) acc("LINES"); } }
            fileEnds(s); acc(k == "WRITE" ? "END-WRITE" : "END-REWRITE"); return s;
        }
        if (k == "DELETE") { s->file = file(word("file name")); acc("RECORD"); fileEnds(s); acc("END-DELETE"); return s; }
        if (k == "START") {
            s->file = file(word("file name")); s->n = 0; if (acc("KEY")) { int o = 0; if (!relation(o)) err("a comparison is expected"); s->n = o == 0 ? 0 : o == 4 ? 1 : o == 5 ? 2 : o == 2 ? 3 : o == 3 ? 4 : -1; if (s->n < 0) err("that comparison cannot be used with START"); s->p1 = word("key name").s; if (is("OF") || is("IN")) p += 2; } fileEnds(s); acc("END-START"); return s;
        }
        if (k == "SORT" || k == "MERGE") return sort(s);
        if (k == "RETURN") { s->file = file(word("file name")); acc("RECORD"); if (acc("INTO")) s->t.push_back(target(false)); twoWays(s, "END", nullptr, "AT END"); acc("END-RETURN"); return s; }
        fail(v, k + " is not supported");
    }
    bool isFile() const { if (tk().k != T::Word) return false; for (Prog* q = P; q; q = q->outer) for (FileD* f : q->files) if (f->name == tk().s) return true; return false; }
    void fileEnds(St* s) { s->b.resize(2); for (;;) { size_t n = is("NOT") ? 1 : 0; if (is("AT", n)) n++; if (is("INVALID", n)) { twoWays(s, "INVALID", nullptr, "INVALID KEY"); continue; } if (is("END", n) && !is("PROGRAM", n + 1)) { twoWays(s, "END", nullptr, "AT END"); continue; } if (is("END-OF-PAGE", n) || is("EOP", n)) err("AT END-OF-PAGE is not supported"); break; } }

    St* move(St* s) {
        if (acc("CORRESPONDING") || acc("CORR")) { s->k = "MOVECORR"; Ex* a = reference(); need("TO"); Ex* b = reference(); if (!a->it->group() || !b->it->group()) fail(a->at, "MOVE CORRESPONDING needs two groups"); s->sub = corr(a, b, "MOVE"); return s; }
        s->e.push_back(operand()); need("TO"); do s->t.push_back(target(false)); while (operandAhead()); for (Ex* q : s->t) checkMove(s->e[0], q); return s;
    }
    void checkMove(Ex* a, Ex* b) const { if (b->it->numeric() && !b->rp && a->k == X::Ref && !a->rp && a->it->kind == 0 && a->it->size > 0 && false) fail(a->at, "bad MOVE"); if (b->it->numeric() && !b->rp && a->k == X::Fig && a->l.fig == 2) fail(a->at, "SPACES cannot be moved to a numeric item"); }
    vector<St*> corr(Ex* a, Ex* b, const char* k) const {
        vector<St*> r; std::function<void(Item*, Item*)> go = [&](Item* x, Item* y) { for (Item* i : x->kids) for (Item* j : y->kids) { if (i->name.empty() || i->name != j->name || i->redef || j->redef || i->occurs || j->occurs) continue; if (i->group() && j->group()) { go(i, j); continue; } if (string(k) != "MOVE" && !(i->numeric() && j->numeric())) continue; St* q = mk(k); q->at = a->at; Ex* e = refTo(i); e->subs = a->subs; Ex* f = refTo(j); f->subs = b->subs; q->e.push_back(e); q->t.push_back(f); q->flag.push_back(false); r.push_back(q); } };
        go(a->it, b->it); return r;
    }
    St* display(St* s) {
        if (takeScreen(s)) { while (takeScreen(s)) {} s->k = "SCRSHOW"; acc("END-DISPLAY"); return s; }
        bool at = false; while (operandAhead() || (s->e.size() && acc("ALSO"))) { SField f; f.at = tk(); f.src = operand(); s->e.push_back(f.src); if (placed(f)) at = true; s->scr.push_back(f); } if (s->e.empty()) err("something to display is expected");
        if (at) { s->k = "SCRSHOW"; if (acc("UPON")) p++; if (acc("WITH")) { need("NO"); acc("ADVANCING"); } acc("END-DISPLAY"); return s; }
        for (;;) { if (acc("UPON")) { p++; continue; } if (is("NO") || is("WITH")) { acc("WITH"); need("NO"); acc("ADVANCING"); s->f1 = true; continue; } break; } acc("END-DISPLAY"); return s;
    }
    St* accept(St* s) {
        bool own = takeScreen(s), at = own; if (!own && acc("OMITTED")) at = true; else if (!own) { s->t.push_back(target(false)); SField f; f.at = s->at; f.dst = s->t[0]; f.flags = sInput; at = placed(f); if (at) { f.buf = likeBuf(f.dst->it, f.at); if (f.dst->rp) f.buf->size = 255; if (f.flags & sUpdate) f.src = f.dst; s->scr.push_back(f); s->t.clear(); } }
        if (at) { s->k = "SCRGET"; if (acc("FROM")) p++; crtStatus(s); if (is("ON") && is("ESCAPE", 1)) { p++; } twoWays(s, "EXCEPTION", nullptr, "ON EXCEPTION"); if (is("ESCAPE") || (is("ON") && is("ESCAPE", 1))) twoWays(s, "ESCAPE", nullptr, "ON ESCAPE"); acc("END-ACCEPT"); return s; }
        s->n = -1;
        if (acc("FROM")) { if (acc("DATE")) s->n = acc("YYYYMMDD") ? 1 : 0; else if (acc("DAY")) s->n = acc("YYYYDDD") ? 3 : 2; else if (acc("TIME")) s->n = 4; else if (acc("DAY-OF-WEEK")) s->n = 5; else if (acc("COMMAND-LINE")) s->n = 6; else if (acc("CONSOLE") || acc("SYSIN") || acc("SYSIPT")) {} else err("DATE, TIME, DAY, DAY-OF-WEEK or COMMAND-LINE expected"); }
        acc("END-ACCEPT"); return s;
    }
    Ex* sum(vector<Ex*>& v) const { Ex* r = v[0]; for (size_t i = 1; i < v.size(); i++) r = bin('+', r, v[i], v[i]->at); return r; }
    // every form becomes: target = expression (e[i] for target i, or e[0] for all when f1 is set)
    St* arithmetic(St* s) {
        string k = s->k; s->k = "COMPUTE"; vector<Ex*> a; Tok at = s->at;
        if (k == "COMPUTE") { targets(s, true); if (!accOp("=")) need("EQUAL"); s->e.push_back(numExpr()); s->f1 = true; }
        else if ((k == "ADD" || k == "SUBTRACT") && (is("CORRESPONDING") || is("CORR"))) {
            p++; Ex* x = reference(); need(k == "ADD" ? "TO" : "FROM"); Ex* y = reference(); bool r = acc("ROUNDED"); s->k = "CORR"; s->sub = corr(x, y, "COMPUTE"); for (St* q : s->sub) { q->e[0] = bin(k == "ADD" ? '+' : '-', q->t[0], q->e[0], at); q->f1 = true; q->flag[0] = r; q->b.resize(2); }
        }
        else if (k == "ADD") {
            do a.push_back(numOperand()); while (operandAhead()); bool to = acc("TO");
            if (to) { size_t save = p; vector<Ex*> b; while (operandAhead()) { b.push_back(numOperand()); if (acc("ROUNDED")) {} } if (is("GIVING")) { a.insert(a.end(), b.begin(), b.end()); to = false; } else p = save; }
            if (!to) { need("GIVING"); targets(s, true); s->e.push_back(sum(a)); s->f1 = true; } else { targets(s, false); Ex* v = sum(a); s->f2 = false; for (Ex* q : s->t) s->e.push_back(bin('+', q, v, at)); s->n = a.size() > 1 || s->t.size() > 1 ? 1 : 0; s->cs.clear(); if (s->n) s->s = "SHARED"; shared = v; s->e.push_back(v); }
        }
        else if (k == "SUBTRACT") {
            do a.push_back(numOperand()); while (operandAhead()); need("FROM"); size_t save = p; vector<Ex*> b; while (operandAhead()) { b.push_back(numOperand()); acc("ROUNDED"); }
            if (acc("GIVING")) { targets(s, true); s->e.push_back(bin('-', b[0], sum(a), at)); s->f1 = true; } else { p = save; targets(s, false); Ex* v = sum(a); for (Ex* q : s->t) s->e.push_back(bin('-', q, v, at)); if (a.size() > 1 || s->t.size() > 1) s->s = "SHARED"; s->e.push_back(v); }
        }
        else if (k == "MULTIPLY") {
            Ex* x = numOperand(); need("BY"); size_t save = p; Ex* y = numOperand(); if (acc("GIVING")) { targets(s, true); s->e.push_back(bin('*', x, y, at)); s->f1 = true; } else { p = save; targets(s, false); for (Ex* q : s->t) s->e.push_back(bin('*', q, x, at)); if (s->t.size() > 1) s->s = "SHARED"; s->e.push_back(x); }
        }
        else {
            Ex* x = numOperand(); Ex* l = nullptr, * r = nullptr; bool into = acc("INTO"); if (!into) need("BY"); size_t save = p; Ex* y = numOperand(); acc("ROUNDED");
            if (acc("GIVING")) { targets(s, true); l = into ? y : x; r = into ? x : y; s->e.push_back(bin('/', l, r, at)); s->f1 = true; if (acc("REMAINDER")) { if (s->t.size() != 1) err("REMAINDER needs exactly one GIVING item"); s->k = "DIVREM"; s->e = { l, r }; s->t.push_back(target(true)); s->flag.push_back(false); } }
            else { if (!into) err("GIVING expected"); p = save; targets(s, false); for (Ex* q : s->t) s->e.push_back(bin('/', q, x, at)); if (s->t.size() > 1) s->s = "SHARED"; s->e.push_back(x); }
        }
        sizeError(s); acc(("END-" + k).c_str()); return s;
    }
    Ex* shared = nullptr;
    St* evaluate(St* s) {
        struct Sub { int k; Ex* e; Cn* c; Tok at; }; vector<Sub> subj;    // 0 value, 1 TRUE, 2 FALSE, 3 condition
        do { Sub q{ 0, nullptr, nullptr, tk() }; if (acc("TRUE")) q.k = 1; else if (acc("FALSE")) q.k = 2; else { size_t save = p; int e0 = errors; q.e = nullptr; try { q.e = expr(); if (relAhead(0) || is("IS") || is("NOT")) q.e = nullptr; } catch (const CompileError&) { q.e = nullptr; } if (!q.e) { p = save; errors = e0; q.k = 3; q.c = condition(); } } subj.push_back(q); } while (acc("ALSO"));
        if (!is("WHEN")) err("WHEN expected");
        while (is("WHEN")) {
            Cn* all = nullptr; bool other = false;
            while (acc("WHEN")) {
                if (acc("OTHER")) { other = true; break; } Cn* one = nullptr;
                for (size_t i = 0; i < subj.size(); i++) {
                    if (i) need("ALSO"); Sub& q = subj[i]; Cn* c = nullptr; Tok at = tk();
                    if (acc("ANY")) { c = mkC(C::True); c->op = 1; }
                    else if (q.k == 1 || q.k == 2) { if (is("TRUE") || is("FALSE")) { c = mkC(C::True); c->op = is("TRUE"); p++; } else c = condition(); if (q.k == 2) { Cn* n = mkC(C::Not); n->a = c; c = n; } }
                    else if (q.k == 3) { bool v = is("TRUE"); if (!v && !is("FALSE")) err("TRUE or FALSE expected"); p++; c = q.c; if (!v) { Cn* n = mkC(C::Not); n->a = c; c = n; } }
                    else { bool n = acc("NOT"); int o = -1; if (relation(o)) c = relAny(q.e, o, expr(), at); else { Ex* a = expr(); if (acc("THRU") || acc("THROUGH")) { Ex* b = expr(); c = mkC(C::And); c->a = relAny(q.e, 5, a, at); c->b = relAny(q.e, 3, b, at); } else c = relAny(q.e, 0, a, at); } if (n) { Cn* m = mkC(C::Not); m->a = c; c = m; } }
                    if (!one) one = c; else { Cn* a = mkC(C::And); a->a = one; a->b = c; one = a; }
                }
                if (!all) all = one; else { Cn* o = mkC(C::Or); o->a = all; o->b = one; all = o; }
            }
            if (other) { s->f1 = true; s->b.push_back(some("WHEN OTHER")); break; } s->cs.push_back(all); s->b.push_back(stmts());
        }
        acc("END-EVALUATE"); return s;
    }
    Cn* relAny(Ex* l, int o, Ex* r, const Tok& at) { Ex* a = lastSubj; int b = lastOp; Cn* c = mkC(C::Rel); c->at = at; c->l = l; c->r = r; c->op = o; if (isNumeric(l) && l->k != X::Ref && !isNumeric(r)) needNum(r); lastSubj = a; lastOp = b; return c; }
    St* perform(St* s) {
        bool inl = true;
        auto isPara = [&] { if (tk().k != T::Word && tk().k != T::Num) return false; if (is("UNTIL") || is("VARYING") || is("WITH") || is("TEST") || is("FOREVER") || verbs().count(tk().s)) return false; if (is("TIMES", 1)) return false; if (is("FUNCTION")) return false; if (is("OF", 1) || is("IN", 1)) { for (size_t k = 1; k < 12; k++) { if (is("TIMES", k)) return false; if (tk(k).k == T::Dot) break; } } if (op("(", 1)) return false; return true; };
        if (isPara()) { inl = false; s->sub.push_back(mk("RANGE")); paraRange(s->sub[0]); }
        auto test = [&] { if (acc("WITH") || is("TEST")) { need("TEST"); if (acc("AFTER")) s->f1 = true; else need("BEFORE"); } };
        s->s = "ONCE"; test();
        if (acc("FOREVER")) { s->s = "UNTIL"; s->c = mkC(C::True); s->c->op = 0; }
        else if (acc("UNTIL")) { s->s = "UNTIL"; if (acc("EXIT")) { s->c = mkC(C::True); s->c->op = 0; } else s->c = condition(); }
        else if (acc("VARYING")) {
            s->s = "VARYING"; do { s->t.push_back(target(true)); need("FROM"); s->e.push_back(numExpr()); if (acc("BY")) s->e.push_back(numExpr()); else s->e.push_back(numEx(1)); need("UNTIL"); s->cs.push_back(condition()); } while (acc("AFTER"));
        }
        else if (operandAhead()) { s->s = "TIMES"; s->e.push_back(numExpr()); need("TIMES"); }
        if (inl) { s->b.push_back(stmts()); if (!acc("END-PERFORM")) err(s->b[0].empty() ? "a paragraph name or statement is expected" : "END-PERFORM expected"); }
        return s;
    }
    bool ptrAhead() { if (tk().k != T::Word || !known(tk().s)) return false; size_t save = p; bool r = false; try { r = reference()->it->isPtr; } catch (const CompileError&) {} p = save; return r; }
    Ex* pointer() { Ex* e = reference(); if (!e->it->isPtr || e->rp) fail(e->at, e->at.s + " is not a POINTER"); return e; }
    St* setStmt(St* s) {
        // SET a b TO v   SET i UP|DOWN BY n   SET cond TO TRUE
        if (condName() && !known(tk().s)) {
            s->k = "SETCOND"; do {
                Tok n = tk(); Cond* c = condName(); if (!c) err("condition name expected"); Ex* e = mkEx(X::Ref); p++; while ((is("OF") || is("IN")) && tk(1).k == T::Word) p += 2; e->it = c->of; subscripts(e, dims(c->of), false); s->t.push_back(e); conds.push_back(c); (void)n;
            } while (!is("TO") && tk().k == T::Word);
            need("TO"); bool v = is("TRUE"); if (!v && !is("FALSE")) err("TRUE or FALSE expected"); p++;
            for (size_t i = 0; i < s->t.size(); i++) { Cond* c = conds[i]; if (!v && !c->hasFalse) fail(s->at, c->name + " has no WHEN SET TO FALSE value"); Lit l = v ? c->v[0].first : c->falseV; Ex* x = mkEx(l.isNum ? X::Num : l.fig || l.all ? X::Fig : X::Str); x->l = l; s->e.push_back(x); }
            conds.clear(); return s;
        }
        if (is("ENVIRONMENT")) err("this form of SET is not supported");
        // SET pointer ... TO ADDRESS OF x | pointer | NULL | ENTRY "program".  SET ADDRESS OF linkage-item TO ...
        if (is("ADDRESS") || ptrAhead()) {
            s->k = "SETPTR"; do { if (is("ADDRESS")) { Ex* a = address(); Item* i = a->a[0]->it; if (!i->linkage || i->parent || i->redef) fail(a->at, "SET ADDRESS OF needs an 01 or 77 item of the LINKAGE SECTION, or a BASED item"); s->t.push_back(a); } else s->t.push_back(pointer()); } while (!is("TO") && !is("UP") && !is("DOWN") && tk().k == T::Word);
            if (acc("TO")) { if (acc("ENTRY")) { Ex* q = mkEx(X::Addr); if (tk().k != T::Str) err("a program name in quotes is expected"); q->at = tk(); q->fn = upper(tk().s); callNames.push_back({ q->fn, tk() }); p++; s->e.push_back(q); } else { Ex* q = isLit() ? operand() : expr(); ptrValue(q); s->e.push_back(q); } return s; }
            bool up = is("UP"); if (!up && !is("DOWN")) err("TO expected"); p++; need("BY"); Tok at = tk(); Ex* v = numExpr(); if (s->t.size() != 1 || s->t[0]->k == X::Addr) fail(s->at, "SET ... UP BY takes one pointer"); s->e.push_back(bin(up ? '+' : '-', s->t[0], v, at)); return s;
        }
        do s->t.push_back(target(true)); while (tk().k == T::Word && !is("TO") && !is("UP") && !is("DOWN"));
        Tok at = tk(); s->k = "COMPUTE"; s->b.resize(2);
        if (acc("TO")) { Ex* v = numExpr(); for (size_t i = 0; i < s->t.size(); i++) { s->e.push_back(v); s->flag.push_back(false); } s->e.resize(1); s->f1 = true; }
        else { bool up = is("UP"); if (!up && !is("DOWN")) err("TO, UP BY or DOWN BY expected"); p++; need("BY"); Ex* v = numExpr(); for (Ex* q : s->t) { s->e.push_back(bin(up ? '+' : '-', q, v, at)); s->flag.push_back(false); } s->e.push_back(v); }
        return s;
    }
    vector<Cond*> conds;
    void textEx(Ex* e) const { if (e->k == X::Num) { e->k = X::Str; string d = (e->l.neg ? "-" : "") + e->l.s; e->l.s = d; e->l.isNum = false; } }
    St* stringStmt(St* s) {                               // e: source, delimiter (null = SIZE) pairs
        vector<Ex*> wait; do { Ex* x = operand(); textEx(x); wait.push_back(x); if (acc("DELIMITED")) { acc("BY"); Ex* d = nullptr; if (!acc("SIZE")) { d = operand(); textEx(d); } for (Ex* w : wait) { s->e.push_back(w); s->e.push_back(d); } wait.clear(); } } while (!is("INTO") && operandAhead());
        for (Ex* w : wait) { s->e.push_back(w); s->e.push_back(nullptr); } need("INTO"); s->t.push_back(target(false)); if (acc("WITH") || is("POINTER")) { need("POINTER"); s->t.push_back(target(true)); } twoWays(s, "OVERFLOW", nullptr, "ON OVERFLOW"); acc("END-STRING"); return s;
    }
    St* unstring(St* s) {                                 // e[0] source, then delimiters; sub: targets
        s->e.push_back(operand()); if (acc("DELIMITED")) { acc("BY"); do { s->flag.push_back(acc("ALL")); Ex* d = operand(); textEx(d); s->e.push_back(d); } while (acc("OR")); } need("INTO");
        do { St* q = mk("INTO"); q->t.push_back(target(false)); q->t.push_back(nullptr); q->t.push_back(nullptr); if (acc("DELIMITER")) { acc("IN"); q->t[1] = target(false); } if (acc("COUNT")) { acc("IN"); q->t[2] = target(true); } s->sub.push_back(q); } while (operandAhead());
        s->t.push_back(nullptr); s->t.push_back(nullptr); if (acc("WITH") || is("POINTER")) { need("POINTER"); s->t[0] = target(true); } if (acc("TALLYING")) { acc("IN"); s->t[1] = target(true); } twoWays(s, "OVERFLOW", nullptr, "ON OVERFLOW"); acc("END-UNSTRING"); return s;
    }
    void insRange(St* q) { q->e.resize(4); while (is("BEFORE") || is("AFTER")) { bool b = is("BEFORE"); p++; acc("INITIAL"); Ex* x = operand(); textEx(x); q->e[b ? 2 : 3] = x; } }
    St* inspect(St* s) {                                  // sub items: n = how, t = counter, e = what, by, before, after
        s->t.push_back(target(false));
        if (acc("CONVERTING")) { St* q = mk("CONV"); Ex* a = operand(); need("TO"); Ex* b = operand(); textEx(a); textEx(b); q->e = { a, b }; insRange(q); s->sub.push_back(q); return s; }
        if (acc("TALLYING")) {
            do { Ex* cnt = target(true); need("FOR");
                do {
                    int how = acc("CHARACTERS") ? 0 : acc("ALL") ? 1 : acc("LEADING") ? 2 : acc("TRAILING") ? 4 : -1; if (how < 0) err("CHARACTERS, ALL or LEADING expected");
                    do { St* q = mk("TALLY"); q->n = how; q->t.push_back(cnt); q->e.resize(4); if (how) { q->e[0] = operand(); textEx(q->e[0]); } insRange(q); s->sub.push_back(q); } while (how && (isLit() || (operandAhead() && !is("FOR", 1) && !(op("(", 1)))));
                } while (is("CHARACTERS") || is("ALL") || is("LEADING") || is("TRAILING"));
            } while (operandAhead() );
        }
        if (acc("REPLACING")) {
            s->f1 = true; int how = -1;
            do {
                int h = acc("CHARACTERS") ? 0 : acc("ALL") ? 1 : acc("LEADING") ? 2 : acc("FIRST") ? 3 : acc("TRAILING") ? 4 : how; if (h < 0) err("CHARACTERS, ALL, LEADING or FIRST expected"); how = h;
                St* q = mk("REPL"); q->n = h; q->e.resize(4); if (h) { q->e[0] = operand(); textEx(q->e[0]); } need("BY"); q->e[1] = operand(); textEx(q->e[1]); insRange(q); s->sub.push_back(q);
            } while (is("CHARACTERS") || is("ALL") || is("LEADING") || is("FIRST") || is("TRAILING") || operandAhead());
        }
        if (s->sub.empty()) err("TALLYING, REPLACING or CONVERTING expected"); return s;
    }
    St* search(St* s) {
        bool all = acc("ALL"); Tok n = tk(); Ex* e = reference(true); if (!e->it->occurs) fail(n, n.s + " is not a table (it has no OCCURS)"); if (e->it->idx.empty()) fail(n, "SEARCH needs a table with INDEXED BY"); s->t.push_back(e);
        s->t.push_back(refTo(lookup(e->it->idx[0], n))); if (acc("VARYING")) { Ex* v = target(true); bool own = false; for (auto& x : e->it->idx) if (v->it->name == x) own = true; if (own) s->t[1] = v; else s->t.push_back(v); } s->f1 = all;
        s->b.resize(1); if (acc("AT") || is("END")) { need("END"); s->f2 = true; s->b[0] = some("AT END"); }
        while (acc("WHEN")) { s->cs.push_back(condition()); if (acc("NEXT")) { need("SENTENCE"); St* q = mk("NEXT"); s->b.push_back({ q }); } else s->b.push_back(stmts()); } if (s->cs.empty()) err("WHEN expected"); acc("END-SEARCH"); return s;
    }
    St* call(St* s) {
        Tok n = tk(); s->e.push_back(operand()); if (s->e[0]->k == X::Num) fail(n, "program name expected"); if (s->e[0]->k == X::Str) { s->s = upper(s->e[0]->l.s); callNames.push_back({ s->s, n }); }
        if (acc("USING")) { char how = 'R'; while (operandAhead() || is("BY") || is("REFERENCE") || is("CONTENT") || is("VALUE") || is("OMITTED")) { acc("BY"); if (acc("REFERENCE")) { how = 'R'; continue; } if (acc("CONTENT")) { how = 'C'; continue; } if (acc("VALUE")) { how = 'V'; continue; } if (acc("OMITTED")) { s->e.push_back(nullptr); s->s2 += 'O'; continue; } Ex* a = operand(); if (how == 'V') needNum(a); if (how == 'R' && a->k != X::Ref) how = 'R', s->s2 += 'C'; else s->s2 += how; s->e.push_back(a); } }
        if (acc("RETURNING") || acc("GIVING")) s->t.push_back(target(true)); twoWays(s, "EXCEPTION", nullptr, "ON EXCEPTION"); if (is("ON") && is("OVERFLOW", 1)) twoWays(s, "OVERFLOW", nullptr, "ON OVERFLOW"); acc("END-CALL"); return s;
    }
public:
    vector<std::pair<string, Tok>> callNames;
private:
    St* sort(St* s) {
        Tok n = tk(); bool tab = !isFile(); Ex* te = nullptr; if (tab) { te = reference(true); if (!te->it->occurs) fail(n, n.s + " is neither a sort file nor a table"); s->t.push_back(te); s->k = "SORTTAB"; } else { s->file = file(n); p++; if (!s->file->sd) fail(n, n.s + " needs an SD entry to be sorted"); }
        while (is("ON") || is("ASCENDING") || is("DESCENDING")) { acc("ON"); bool d = is("DESCENDING"); if (!d && !is("ASCENDING")) err("ASCENDING or DESCENDING expected"); p++; acc("KEY"); acc("IS"); while (tk().k == T::Word && !is("ON") && !is("ASCENDING") && !is("DESCENDING") && !is("USING") && !is("INPUT") && !is("WITH") && !is("DUPLICATES") && !is("COLLATING") && !is("SEQUENCE") && !verbs().count(tk().s)) { Tok a = tk(); p++; while (is("OF") || is("IN")) p += 2; Item* k = nullptr; if (tab) k = inTree(te->it, a.s); else for (Item* r : s->file->recs) if (!k) k = inTree(r, a.s); if (!k) fail(a, a.s + " is not in the " + (tab ? "table" : "sort record")); s->keys.push_back({ k, d }); } }
        if (s->keys.empty()) { if (!tab) err("a sort KEY is expected"); for (auto& k : te->it->keys) s->keys.push_back({ inTree(te->it, k.first), k.second }); if (s->keys.empty()) s->keys.push_back({ te->it, false }); }
        for (;;) { if (acc("WITH")) continue; if (acc("DUPLICATES")) { acc("IN"); acc("ORDER"); continue; } if (acc("COLLATING")) { acc("SEQUENCE"); acc("IS"); p++; continue; } break; }
        if (tab) return s;
        if (acc("USING")) while (isFile()) s->files.push_back(file(t[p++])); else if (acc("INPUT")) { need("PROCEDURE"); acc("IS"); St* q = mk("RANGE"); paraRange(q); s->sub.push_back(q); s->f1 = true; } else err("USING or INPUT PROCEDURE expected");
        if (acc("GIVING")) while (isFile()) s->files2.push_back(file(t[p++])); else if (acc("OUTPUT")) { need("PROCEDURE"); acc("IS"); St* q = mk("RANGE"); paraRange(q); s->sub.push_back(q); s->f2 = true; } else err("GIVING or OUTPUT PROCEDURE expected");
        return s;
    }
};

// ---------------------------------------------------------- code generator --
//  Whole numbers and scaled decimals of up to 18 digits are computed in RAX
//  with the decimal point known at compile time. Anything larger goes through
//  the run-time decimal stack (CB_DPush, CB_DAdd ...). Calls use the Microsoft
//  x64 convention and RSP never moves inside a program.
struct Loc { bool st = true, k = true; string label; i64 off = 0; int adr = 0; i64 len = 0; int lenT = 0; string desc; int kind = 0; Item* it = nullptr; string bytes; };

class CodeGen {
    std::ostringstream o; Prog* P = nullptr; int tmpCur = 0, tmpMax = 0, outMax = 0, labels = 0; vector<std::pair<string, string>> loops;
    std::map<string, string> descs, lits; vector<std::pair<string, string>> descOut, litOut, tables; std::set<string> rt; std::set<string> copied;
    const SrcFile* lastF = nullptr; int lastLine = 0; string endL, sentL, paraL, sectL; int curPara = 0; std::ostringstream tail; const SrcFile* mainF; Tok cur;
public:
    explicit CodeGen(const SrcFile* f) : mainF(f) {}
private:
    void e(const string& s) { o << "    " << s << "\n"; }
    void lab(const string& l) { o << l << ":\n"; }
    string newL() { return "C" + num(++labels); }
    int temp(int n = 8) { tmpCur += (n + 7) / 8 * 8; tmpMax = std::max(tmpMax, tmpCur); return -(16 + tmpCur); }
    static string T_(int off) { return "QWORD PTR [rbp" + num(off) + "]"; }
    void use(const string& r) { rt.insert(r); }
    static string plus(i64 v) { return v ? (v > 0 ? "+" : "") + num(v) : ""; }
    static string sz(i64 n) { return n == 1 ? "BYTE PTR " : n == 2 ? "WORD PTR " : n == 4 ? "DWORD PTR " : "QWORD PTR "; }
    void imm(const string& r, i64 v) {
        static const std::map<string, string> d = { {"rax","eax"},{"rcx","ecx"},{"rdx","edx"},{"r8","r8d"},{"r9","r9d"},{"rdi","edi"} };
        if (v == 0) e("xor " + d.at(r) + ", " + d.at(r)); else if (v > 0 && v <= 2147483647) e("mov " + d.at(r) + ", " + num(v)); else e("mov " + r + ", " + num(v));
    }
    // ---- constants
    static string bytesText(const string& s) {            // MASM BYTE operands, several lines if needed
        string r, line; bool q = false; auto endq = [&] { if (q) { line += "'"; q = false; } };
        auto flush = [&] { endq(); if (!line.empty()) { r += (r.empty() ? "" : "\n    BYTE ") + line; line.clear(); } };
        for (size_t i = 0; i < s.size();) {
            size_t j = i; while (j < s.size() && s[j] == s[i]) j++;
            unsigned char c = (unsigned char)s[i]; if (line.size() > 80) flush();
            if (j - i >= 8) { endq(); line += (line.empty() ? "" : ",") + num((i64)(j - i)) + " DUP(" + num(c) + ")"; i = j; continue; }
            if (c >= 32 && c < 127 && c != '\'' && c != '"') { if (!q) { line += (line.empty() ? "'" : ",'"); q = true; } line += (char)c; } else { endq(); line += (line.empty() ? "" : ",") + num(c); }
            i++;
        }
        flush(); return r;
    }
    string lit(const string& b) { string& l = lits[b]; if (l.empty()) { l = "S_" + num((i64)lits.size()); litOut.push_back({ l, b }); } return l; }
    string desc(int kind, int flags, int dig, int scale, i64 size, const string& pic) {
        string k = num(kind) + "," + num(flags) + "," + num(dig) + "," + num(scale) + "," + num(size) + "," + pic; string& l = descs[k]; if (!l.empty()) return l;
        l = "F_" + num((i64)descs.size()); string pl = pic.empty() ? "0" : lit(pic);
        descOut.push_back({ l, "BYTE " + num(kind) + "," + num(flags) + "," + num(dig) + "," + num(scale & 255) + "\n    DWORD " + num(size) + "\n    QWORD " + pl + "\n    DWORD " + num((i64)pic.size()) }); return l;
    }
    static int flagsOf(const Item* i) { return (i->sign ? 1 : 0) | (i->lead ? 2 : 0) | (i->sep ? 4 : 0) | (i->blankZ ? 8 : 0) | (i->just ? 16 : 0) | (i->native ? 32 : 0); }
    string descOf(const Item* i) {
        if (i->kind == 0) return desc(0, i->just ? 16 : 0, 0, 0, 0, ""); if (i->kind == 9) return desc(9, 0, 0, 0, 0, "");
        string pic = i->kind == 6 || i->kind == 7 ? i->picx : ""; return desc(i->kind, flagsOf(i), i->digits, i->scale, i->size, pic);
    }
    string alDesc() { return desc(0, 0, 0, 0, 0, ""); }

    // the stored form of a numeric literal in an item; false if it has to be done at run time
public:
    static bool encode(const Item* i, const Lit& l, string& out) {
        if (!i->numeric() || i->kind == 4 || i->kind == 5) return false;
        string d = l.fig == 1 ? "0" : l.s; int sc = l.fig == 1 ? 0 : l.scale, n = i->digits; string g((size_t)n, '0');
        for (int k = 0; k < n; k++) { int pos = n - 1 - i->scale - k, j = (int)d.size() - 1 - sc - pos; if (j >= 0 && j < (int)d.size()) g[(size_t)k] = d[(size_t)j]; }
        bool neg = l.neg && g.find_first_not_of('0') != string::npos;
        if (i->kind == 1) { if (i->sign) { if (i->sep) { char s = neg ? '-' : '+'; g = i->lead ? s + g : g + s; } else if (neg) { char& c = i->lead ? g[0] : g[g.size() - 1]; c = (char)(c + 64); } } out = g; return true; }
        if (i->kind == 3) { string q = (n % 2 ? "" : "0") + g + (i->sign ? (neg ? "D" : "C") : "F"); out.clear(); for (size_t k = 0; k < q.size(); k += 2) { auto h = [](char c) { return c <= '9' ? c - '0' : c - 'A' + 10; }; out += (char)(h(q[k]) * 16 + h(q[k + 1])); } return true; }
        if (i->native) { g = d; if (sc > i->scale) g = (int)d.size() > sc - i->scale ? d.substr(0, d.size() - (size_t)(sc - i->scale)) : "0"; else g.append((size_t)(i->scale - sc), '0'); if (g.size() > 18) return false; neg = l.neg; }
        unsigned long long v = strtoull(g.c_str(), nullptr, 10); if (neg && i->sign) v = 0 - v; out.clear(); for (i64 k = 0; k < i->size; k++) out += (char)(v >> (8 * k)); return true;
    }
    static char figChar(int f) { return f == 1 ? '0' : f == 2 ? ' ' : f == 3 ? '\xFF' : f == 4 ? '\0' : '"'; }
private:
    string figText(const Lit& l, size_t n) const { string u = l.fig ? string(1, figChar(l.fig)) : l.s; string r; while (r.size() < n) r += u; r.resize(n); return r; }

    // ---- addresses of operands
    static Item* odoIn(Item* i) { for (size_t k = i->kids.size(); k-- > 0;) { Item* c = i->kids[k]; if (c->redef) continue; if (c->dep) return c; return odoIn(c); } return nullptr; }
    void loadLabel(const string& r, const string& l, i64 off) { e("lea " + r + ", " + l + plus(off)); }
    void check(const string& reg, i64 hi, const Tok& at) {       // subscript in reg
        if (!opt.checks) return;
        string bad = newL(); e("cmp " + reg + ", 1"); e("jl " + bad); e("cmp " + reg + ", " + num(hi)); e("jg " + bad);
        std::ostringstream s; s << bad << ":\n    mov rcx, " << reg << "\n    mov edx, 1\n    mov r8d, " << hi << "\n    mov r9d, " << rl(at) << "\n    call CB_Sub\n    int 3\n"; tail << s.str(); use("CB_Sub");
    }
    std::map<const Ex*, Loc> pinned;                      // operands whose address is worked out only once
    void noAddress(Item* i, const Tok& at) {              // a BASED or LINKAGE item that was given no address
        string bad = newL(); e("test rcx, rcx"); e("jz " + bad); string n = (i->name.empty() ? string("this item") : i->name) + " has no address yet"; use("CB_Fatal"); tail << bad << ":\n    lea rcx, " << lit(n) << "\n    mov edx, " << n.size() << "\n    mov r8d, " << rl(at) << "\n    call CB_Fatal\n    int 3\n";
    }
    Loc prep(Ex* x) {                                     // leaves a static address, or one saved in a temporary
        Loc r; cur = x->at; if (!pinned.empty()) { auto q = pinned.find(x); if (q != pinned.end()) return q->second; }
        switch (x->k) {
        case X::Str: r.label = lit(x->l.s.empty() ? string(" ") : x->l.s); r.len = (i64)std::max<size_t>(1, x->l.s.size()); r.desc = alDesc(); r.bytes = x->l.s.empty() ? " " : x->l.s; return r;
        case X::Num: { Lit l = x->l; string d = l.s; if (l.neg) d[d.size() - 1] = (char)(d[d.size() - 1] + 64); r.label = lit(d); r.len = (i64)d.size(); r.kind = 1; r.desc = desc(1, l.neg ? 1 : 0, (int)d.size(), l.scale, (i64)d.size(), ""); return r; }
        case X::Fig: { string u = x->l.fig ? string(1, figChar(x->l.fig)) : x->l.s; r.label = lit(u); r.len = (i64)u.size(); r.desc = alDesc(); r.bytes = u; return r; }
        case X::Ref: break;
        case X::Func: if (!Parser::isNumeric(x)) { funcText(x); saveText(r); if (x->rp) refmod(x, r, -1); return r; } // fall through
        default: { general(x); call("CB_DText"); saveText(r); return r; }
        }
        Item* i = x->it; r.it = i; r.kind = i->kind; r.len = i->size; r.label = i->root->label; r.off = i->off; r.desc = descOf(i);
        bool dyn = i->linkage; string idxT; int acc = 0; vector<Item*> dimv; for (Item* a = i; a; a = a->parent) if (a->occurs) dimv.insert(dimv.begin(), a);
        for (size_t k = 0; k < x->subs.size() && k < dimv.size(); k++) {
            i64 stride = dimv[k]->size; Ex* s = x->subs[k]; i64 add = 0; Ex* b = s;
            if (s->k == X::Num) { i64 v = atoll(s->l.s.c_str()) * (s->l.neg ? -1 : 1); if (v < 1 || v > dimv[k]->occurs) fail(s->at, "subscript " + num(v) + " is out of range (1 to " + num(dimv[k]->occurs) + ")"); r.off += (v - 1) * stride; continue; }
            integer(b); check("rax", dimv[k]->occurs, s->at); (void)add;
            if (stride != 1) e("imul rax, rax, " + num(stride)); r.off -= stride;
            if (acc) e("add rax, " + T_(acc)); if (k + 1 < x->subs.size() || true) { if (!acc) acc = temp(); e("mov " + T_(acc) + ", rax"); } dyn = true;
        }
        if (dyn) {
            if (i->linkage) { e("mov rcx, QWORD PTR " + i->root->label); if (opt.checks && std::find(P->params.begin(), P->params.end(), i->root) == P->params.end()) noAddress(i, x->at); if (acc) { e("add rcx, " + T_(acc)); } if (r.off) e("add rcx, " + num(r.off)); }
            else { loadLabel("rcx", r.label, r.off); if (acc) e("add rcx, " + T_(acc)); }
            r.adr = temp(); e("mov " + T_(r.adr) + ", rcx"); r.st = false; r.off = 0;
        }
        if (Item* d = i->group() && !x->rp ? odoIn(i) : nullptr) { Ex q; q.k = X::Ref; q.it = d->dep; q.at = x->at; integer(&q); e("imul rax, rax, " + num(d->size)); i64 base = i->size - d->total(); if (base) e("add rax, " + num(base)); r.lenT = temp(); e("mov " + T_(r.lenT) + ", rax"); r.k = false; }
        if (x->rp) refmod(x, r, i->size); return r;
    }
    void saveText(Loc& r) { r.adr = temp(); e("mov " + T_(r.adr) + ", rax"); call("CB_FnLen"); r.lenT = temp(); e("mov " + T_(r.lenT) + ", rax"); r.st = r.k = false; r.kind = 0; r.desc = alDesc(); r.it = nullptr; }
    static bool constInt(const Ex* x, i64& v) { if (x->k != X::Num || x->l.scale) return false; v = atoll(x->l.s.c_str()) * (x->l.neg ? -1 : 1); return true; }
    void refmod(Ex* x, Loc& r, i64 size) {
        i64 a = 0, n = 0; r.kind = 0; r.desc = alDesc(); r.it = nullptr; bool ca = constInt(x->rp, a), cn = !x->rl || constInt(x->rl, n);
        if (ca && cn && size >= 0) { if (!x->rl) n = size - a + 1; if (a < 1 || n < 1 || a + n - 1 > size) fail(x->at, "the reference modification is outside the item, which has " + num(size) + " characters"); if (r.st) r.off += a - 1; else if (a > 1) e("add " + T_(r.adr) + ", " + num(a - 1)); r.len = n; r.k = true; return; }
        int ta = temp(), tn = temp(), ts = temp(); if (size >= 0) { imm("rax", size); } else e("mov rax, " + T_(r.lenT)); e("mov " + T_(ts) + ", rax");
        integer(x->rp); e("mov " + T_(ta) + ", rax"); if (x->rl) integer(x->rl); else { e("mov rax, " + T_(ts)); e("sub rax, " + T_(ta)); e("inc rax"); } e("mov " + T_(tn) + ", rax");
        if (opt.checks) { e("mov rcx, " + T_(ta)); e("mov rdx, " + T_(tn)); e("mov r8, " + T_(ts)); imm("r9", rl(x->at)); use("CB_RefChk"); e("call CB_RefChk"); }
        if (r.st) { loadLabel("rax", r.label, r.off); r.adr = temp(); r.st = false; } else e("mov rax, " + T_(r.adr)); e("add rax, " + T_(ta)); e("dec rax"); e("mov " + T_(r.adr) + ", rax"); r.lenT = tn; r.k = false; r.off = 0;
    }
    void addr(const string& r, const Loc& l) { if (l.st) loadLabel(r, l.label, l.off); else e("mov " + r + ", " + T_(l.adr)); }
    void length(const string& r, const Loc& l) { if (l.k) imm(r, l.len); else e("mov " + r + ", " + T_(l.lenT)); }
    string mem(const Loc& l, i64 n) { if (l.st) return sz(n) + l.label + plus(l.off); e("mov rdx, " + T_(l.adr)); return sz(n) + "[rdx]"; }

    // ---- calls: every argument is already static or in a temporary
    struct Arg { char k; const Loc* l = nullptr; i64 v = 0; string s; };      // A address, N length, D descriptor, I immediate, L label, T temporary
    static Arg A(const Loc& l) { return { 'A', &l, 0, "" }; } static Arg N(const Loc& l) { return { 'N', &l, 0, "" }; } static Arg D(const Loc& l) { return { 'L', nullptr, 0, l.desc }; }
    static Arg I(i64 v) { return { 'I', nullptr, v, "" }; } static Arg L(const string& s) { return { 'L', nullptr, 0, s }; } static Arg Tm(int t) { return { 'T', nullptr, t, "" }; }
    void call(const string& n, const vector<Arg>& a = {}) {
        static const char* reg[] = { "rcx", "rdx", "r8", "r9" }; use(n);
        for (size_t i = a.size(); i-- > 0;) {
            string r = i < 4 ? reg[i] : "rax"; const Arg& q = a[i];
            switch (q.k) { case 'A': addr(r, *q.l); break; case 'N': length(r, *q.l); break; case 'I': imm(r, q.v); break; case 'L': if (q.s.empty()) imm(r, 0); else e("lea " + r + ", " + q.s); break; default: e("mov " + r + ", " + T_((int)q.v)); }
            if (i >= 4) e("mov QWORD PTR [rsp+" + num(32 + 8 * ((i64)i - 4)) + "], rax");
        }
        outMax = std::max(outMax, 32 + (a.size() > 4 ? (int)(a.size() - 4) * 8 : 0)); e("call " + n);
    }
    // ---- arithmetic
    struct NP { bool ok = false; int d = 0, s = 0; };     // fits 18 digits: number of digits and decimals
    static NP plan(const Ex* x) {
        NP r; switch (x->k) {
        case X::Num: r.d = (int)x->l.s.size(); r.s = x->l.scale; r.ok = r.d <= 18; return r;
        case X::Tmp: r.ok = true; r.d = x->td; r.s = x->ts; return r;
        case X::Len: r.ok = true; r.d = 9; return r;
        case X::Addr: r.ok = true; r.d = 18; return r;
        case X::Ref: { const Item* i = x->it; if (x->rp || i->kind < 1 || i->kind > 3 || i->scale < 0) return r; r.d = i->isPtr ? 18 : i->native ? (i->size == 1 ? 3 : i->size == 2 ? 5 : i->size == 4 ? 10 : 19) : std::max(i->digits, i->scale); r.s = i->scale; r.ok = r.d <= 18; return r; }
        case X::Neg: return plan(x->a[0]);
        case X::Bin: { if (x->op == '/' || x->op == '^') return r; NP a = plan(x->a[0]), b = plan(x->a[1]); if (!a.ok || !b.ok) return r; if (x->op == '*') { r.d = a.d + b.d; r.s = a.s + b.s; } else { r.s = std::max(a.s, b.s); r.d = std::max(a.d - a.s, b.d - b.s) + r.s + 1; } r.ok = r.d <= 18; return r; }
        default: return r; }
    }
    static i64 p10(int n) { i64 v = 1; while (n-- > 0) v *= 10; return v; }
    void upscale(int k) { if (k <= 0) return; i64 m = p10(k); if (m <= 2147483647) e("imul rax, rax, " + num(m)); else { imm("rcx", m); e("imul rax, rcx"); } }
    void native(Ex* x) {                                  // RAX = value * 10^scale
        switch (x->k) {
        case X::Num: imm("rax", atoll(x->l.s.c_str()) * (x->l.neg ? -1 : 1)); return;
        case X::Tmp: e("mov rax, " + T_(x->tmp)); return;
        case X::Addr: if (x->a.empty()) { string l; for (Prog* q : gProgs) if (q->name == x->fn) l = q->label; if (l.empty()) fail(x->at, "there is no program named " + x->fn); e("lea rax, " + l); } else if (x->a[0]->it->linkage && !x->a[0]->it->parent && x->a[0]->subs.empty() && !x->a[0]->rp) e("mov rax, QWORD PTR " + x->a[0]->it->root->label); else { Loc l = prep(x->a[0]); addr("rax", l); } return;
        case X::Len: { Ex* q = x->a[0]; if (q->k == X::Str) { imm("rax", (i64)q->l.s.size()); return; } if (q->k == X::Ref && !q->rp && !(q->it->group() && odoIn(q->it))) { imm("rax", q->it->size); return; } Loc l = prep(q); length("rax", l); return; }
        case X::Ref: {
            Loc l = prep(x); Item* i = x->it;
            if (i->kind == 2) { string m = mem(l, i->size); if (i->size == 8) e("mov rax, " + m); else if (i->sign) e((i->size == 4 ? "movsxd rax, " : "movsx rax, ") + m); else e((i->size == 4 ? "mov eax, " : "movzx eax, ") + m); return; }
            call("CB_GetInt", { A(l), D(l) }); return;
        }
        case X::Neg: native(x->a[0]); e("neg rax"); return;
        default: {
            NP a = plan(x->a[0]), b = plan(x->a[1]); int s = std::max(a.s, b.s); bool mul = x->op == '*';
            native(x->a[0]); if (!mul) upscale(s - a.s); i64 k;
            if (x->a[1]->k == X::Num) { k = atoll(x->a[1]->l.s.c_str()) * (x->a[1]->l.neg ? -1 : 1); if (!mul) k *= p10(s - b.s); if (k >= -2147483647LL && k <= 2147483647LL) { e(mul ? "imul rax, rax, " + num(k) : string(x->op == '+' ? "add" : "sub") + " rax, " + num(k)); return; } }
            int t = temp(); e("mov " + T_(t) + ", rax"); native(x->a[1]); if (!mul) upscale(s - b.s);
            if (x->op == '-') { e("mov rcx, rax"); e("mov rax, " + T_(t)); e("sub rax, rcx"); } else e((mul ? "imul rax, " : "add rax, ") + T_(t)); return;
        } }
    }
    void general(Ex* x) {                                 // push the value on the decimal stack
        NP n = plan(x); cur = x->at;
        if (n.ok && !(x->k == X::Ref && x->it->kind != 2)) { native(x); int t = temp(); e("mov " + T_(t) + ", rax"); call("CB_DInt", { Tm(t), I(n.s) }); return; }
        switch (x->k) {
        case X::Num: case X::Ref: { Loc l = prep(x); call("CB_DPush", { A(l), N(l), D(l) }); return; }
        case X::Neg: general(x->a[0]); call("CB_DNeg"); return;
        case X::Bin: general(x->a[0]); general(x->a[1]); call(x->op == '+' ? "CB_DAdd" : x->op == '-' ? "CB_DSub" : x->op == '*' ? "CB_DMul" : x->op == '/' ? "CB_DDiv" : "CB_DPow"); return;
        case X::Func: funcNum(x); return;
        case X::Fig: call("CB_DInt", { I(0), I(0) }); return;
        default: fail(x->at, "a number is expected"); }
    }
    void integer(Ex* x) { NP n = plan(x); if (n.ok && n.s == 0) { native(x); return; } general(x); call("CB_DToInt"); }       // RAX = whole number
    static bool hasAll(const Ex* q) { if (q->k == X::Ref) for (const Ex* z : q->subs) if (z->k == X::Tmp && z->fn == "ALL") return true; return false; }
    void allArgs(Ex* x, int code) {                       // FUNCTION SUM(T(ALL) ...): loops push every element, a temporary counts them
        int cnt = temp(); e("mov " + T_(cnt) + ", 0");
        for (Ex* q : x->a) {
            vector<std::pair<int, string>> loop; Ex c = *q; vector<Item*> dv; if (q->k == X::Ref) for (Item* a = q->it; a; a = a->parent) if (a->occurs) dv.insert(dv.begin(), a); string end = newL();
            if (hasAll(q)) for (size_t i = 0; i < c.subs.size(); i++) if (c.subs[i]->k == X::Tmp && c.subs[i]->fn == "ALL") {
                int lim = temp(), at = temp(); if (dv[i]->dep) { Ex d; d.k = X::Ref; d.it = dv[i]->dep; d.at = q->at; integer(&d); e("mov " + T_(lim) + ", rax"); } else e("mov " + T_(lim) + ", " + num(dv[i]->occurs)); e("mov " + T_(at) + ", 0");
                string top = newL(); lab(top); e("inc " + T_(at)); e("mov rax, " + T_(at)); e("cmp rax, " + T_(lim)); e("jg " + (loop.empty() ? end : loop.back().second)); Ex* z = new Ex; z->k = X::Tmp; z->at = q->at; z->tmp = at; z->td = 9; c.subs[i] = z; loop.push_back({ at, top });
            }
            general(&c); e("inc " + T_(cnt)); if (!loop.empty()) { e("jmp " + loop.back().second); lab(end); }
        }
        call("CB_FnN", { I(code), Tm(cnt) });
    }
    void funcNum(Ex* x) {
        const FnInfo& f = functions().at(x->fn);
        if (f.type == '1') { general(x->a[0]); call("CB_Fn1", { I(f.code) }); return; } if (f.type == 'n') { bool all = false; for (Ex* q : x->a) if (hasAll(q)) all = true; if (all) { allArgs(x, f.code); return; } for (Ex* q : x->a) general(q); call("CB_FnN", { I(f.code), I((i64)x->a.size()) }); return; }
        int t = temp(); switch (f.code) {
        case 0: { Ex l; l.k = X::Len; l.at = x->at; l.a = { x->a[0] }; if (x->a[0]->k == X::Num) { imm("rax", (i64)x->a[0]->l.s.size()); } else native(&l); e("mov " + T_(t) + ", rax"); call("CB_DInt", { Tm(t), I(0) }); return; }
        case 1: { Loc l = prep(x->a[0]); addr("rcx", l); e("movzx eax, BYTE PTR [rcx]"); e("inc eax"); e("mov " + T_(t) + ", rax"); call("CB_DInt", { Tm(t), I(0) }); return; }
        case 2: { Loc l = prep(x->a[0]); call("CB_FnNumVal", { A(l), N(l) }); return; }
        case 3: if (x->a.empty()) call("CB_FnRandom", { I(0), I(0) }); else { integer(x->a[0]); e("mov " + T_(t) + ", rax"); call("CB_FnRandom", { Tm(t), I(1) }); } return;
        default: { Ex q; q.k = X::Num; q.at = x->at; q.l.isNum = true; q.l.s = f.code == 4 ? "3141592653589793238462643383279502884" : "2718281828459045235360287471352662498"; q.l.scale = 36; general(&q); } }
    }
    void funcText(Ex* x) {                                // RAX = address, CB_FnLen = length
        int c = functions().at(x->fn).code;
        if (c <= 2) { Loc l = prep(x->a[0]); call("CB_FnCase", { A(l), N(l), I(c) }); } else if (c == 3) { Loc l = prep(x->a[0]); call("CB_FnTrim", { A(l), N(l), I(x->tmp) }); }
        else if (c == 4) { integer(x->a[0]); int t = temp(); e("mov " + T_(t) + ", rax"); call("CB_FnChar", { Tm(t) }); } else if (c == 5) call("CB_FnDate");
        else { vector<Loc> ls; for (Ex* q : x->a) ls.push_back(prep(q)); call("CB_CatBegin"); for (Loc& l : ls) call("CB_CatAdd", { A(l), N(l) }); call("CB_CatEnd"); }
    }
    // store into target t. se: temporary that collects size errors, or 0
    void store(Ex* x, Ex* t, bool round, int se) {
        NP n = plan(x); int fl = (round ? 1 : 0) | (se ? 2 : 0); Item* i = t->it;
        if (n.ok) {
            bool direct = i->kind == 2 && n.s == i->scale && !t->rp && (i->native ? !se && n.d <= 18 : n.d <= i->digits) && (i->sign || unsign(x)); Loc l;
            if (direct) { native(x); bool simple = t->subs.empty() && !i->linkage; if (simple) { l = prep(t); e("mov " + mem(l, i->size) + ", " + part("rax", i->size)); return; } int v = temp(); e("mov " + T_(v) + ", rax"); l = prep(t); string m = mem(l, i->size); e("mov rax, " + T_(v)); e("mov " + m + ", " + part("rax", i->size)); return; }
            native(x); int v = temp(); e("mov " + T_(v) + ", rax"); l = prep(t); call("CB_PutInt", { Tm(v), I(n.s), A(l), D(l), I(fl) }); if (se) { e("or BYTE PTR [rbp" + num(se) + "], al"); } return;
        }
        general(x); Loc l = prep(t); call("CB_DStore", { A(l), D(l), I(fl) }); if (se) e("or BYTE PTR [rbp" + num(se) + "], al"); call("CB_DDrop");
    }
    static bool unsign(const Ex* x) { if (x->k == X::Num) return !x->l.neg; if (x->k == X::Ref) return !x->it->sign; if (x->k == X::Len) return true; if (x->k == X::Bin) return x->op != '-' && unsign(x->a[0]) && unsign(x->a[1]); return false; }
    static string part(const string& r, i64 n) { return r == "rax" ? (n == 1 ? "al" : n == 2 ? "ax" : n == 4 ? "eax" : "rax") : (n == 1 ? "cl" : n == 2 ? "cx" : n == 4 ? "ecx" : "rcx"); }

    // ---- MOVE
    void copyBytes(const Loc& d, const string& src, i64 n) {     // constant bytes to an item
        if (n == 1 || ((n == 2 || n == 4 || n == 8) && d.it && d.it->kind == 2)) {
            i64 v = 0; for (i64 k = n; k-- > 0;) v = (i64)(((unsigned long long)v << 8) | (unsigned char)src[(size_t)k]); if (n == 2) v = (short)v; else if (n == 4) v = (int)v;
            string m = mem(d, n); if (n == 1 && src[0] >= 32 && src[0] < 127 && src[0] != '\'' && src[0] != '"') { e("mov " + m + ", '" + src + "'"); return; } if (v >= -2147483647LL && v <= 2147483647LL) { e("mov " + m + ", " + num(v)); return; }
        }
        bool same = true; for (char c : src) if (c != src[0]) same = false; if (same && n > 1) { fillBytes(d, src[0]); return; }
        addr("rdi", d); e("lea rsi, " + lit(src)); imm("rcx", n); e("rep movsb");
    }
    void fillBytes(const Loc& d, char c) { addr("rdi", d); length("rcx", d); imm("rax", (unsigned char)c); e("rep stosb"); }
    void moveTo(Ex* s, Ex* t) {
        Item* i = t->it; bool al = t->rp || i->kind == 0 || i->kind == 9;
        if (s->k == X::Fig) {
            Loc d = prep(t); if (al) { if (d.k && !(s->l.fig)) { copyBytes(d, figText(s->l, (size_t)d.len), d.len); return; } if (s->l.fig) { fillBytes(d, figChar(s->l.fig)); return; } Loc x = prep(s); call("CB_FillAll", { A(d), N(d), A(x), N(x) }); return; }
            if (i->numeric() || i->kind == 6) { if (s->l.fig == 1) { string b; if (encode(i, s->l, b)) { copyBytes(d, b, i->size); return; } Ex z; z.k = X::Num; z.at = s->at; z.l.isNum = true; z.l.s = "0"; Loc x = prep(&z); call("CB_Move", { A(x), N(x), D(x), A(d), N(d), D(d) }); return; } fillBytes(d, s->l.fig ? figChar(s->l.fig) : s->l.s[0]); return; }
            Ex q; q.k = X::Str; q.at = s->at; q.l.s = figText(s->l, (size_t)i->size); Loc x = prep(&q); call("CB_Move", { A(x), N(x), D(x), A(d), N(d), D(d) }); return;
        }
        if (s->k == X::Str && al && !t->rp && !i->just) { Loc d = prep(t); if (d.k) { string b = s->l.s; b.resize((size_t)d.len, ' '); copyBytes(d, b, d.len); return; } }
        if (s->k == X::Num && !al && i->numeric()) { string b; if (encode(i, s->l, b)) { Loc d = prep(t); copyBytes(d, b, i->size); return; } }
        if (Parser::isNumeric(s) && s->k != X::Ref && s->k != X::Num) { if (al || i->kind == 7) { if (s->k == X::Len || s->k == X::Bin || s->k == X::Neg || s->k == X::Func) { Loc x = prep(s); Loc d = prep(t); call("CB_MoveStr", { A(x), N(x), A(d), N(d) }); return; } } store(s, t, false, 0); return; }
        if (i->kind == 2 && !t->rp && s->k == X::Ref && !s->rp && Parser::isNumeric(s) && !(s->it->kind == 2 && descOf(s->it) == descOf(i)) && plan(s).ok) { store(s, t, false, 0); return; }
        Loc x = prep(s), d = prep(t); bool sal = x.kind == 0 || x.kind == 9;
        if (x.k && d.k && ((sal && al && !i->just) || (x.kind == d.kind && x.desc == d.desc && x.len == d.len && x.kind != 9))) {
            i64 n = std::min(x.len, d.len); if (x.len == d.len && (n == 1 || n == 2 || n == 4 || n == 8)) { string m = mem(x, n); e("mov " + part("rax", n) + ", " + m); e("mov " + mem(d, n) + ", " + part("rax", n)); return; }
            addr("rsi", x); addr("rdi", d); imm("rcx", n); e("rep movsb"); if (d.len > n) { imm("rcx", d.len - n); e("mov al, 32"); e("rep stosb"); } return;
        }
        call("CB_Move", { A(x), N(x), D(x), A(d), N(d), D(d) });
    }
    // ---- conditions: jump to l when c is equal to sense
    void cond(Cn* c, const string& l, bool sense) {
        static const char* cc[] = { "e", "ne", "l", "le", "g", "ge" }; static const int inv[] = { 1, 0, 5, 4, 3, 2 };
        switch (c->k) {
        case C::True: if ((c->op != 0) == sense) e("jmp " + l); return;
        case C::Not: cond(c->a, l, !sense); return;
        case C::And: case C::Or: { bool an = c->k == C::And; int s = tmpCur; if (an != sense) { cond(c->a, l, sense); tmpCur = s; cond(c->b, l, sense); } else { string k = newL(); cond(c->a, k, !sense); tmpCur = s; cond(c->b, l, sense); lab(k); } tmpCur = s; return; }
        case C::Num: { Loc x = prep(c->l); call("CB_IsNumeric", { A(x), N(x), D(x) }); break; }
        case C::Alpha: case C::Upper: case C::Lower: { Loc x = prep(c->l); call("CB_IsAlpha", { A(x), N(x), I(c->k == C::Alpha ? 0 : c->k == C::Upper ? 1 : 2) }); break; }
        case C::Class: { Loc x = prep(c->l); call("CB_InClass", { A(x), N(x), L(lit(c->chars)), I((i64)c->chars.size()) }); break; }
        case C::Sign: { Ex z; z.k = X::Num; z.at = c->at; z.l.isNum = true; z.l.s = "0"; Cn q; q.k = C::Rel; q.at = c->at; q.l = c->l; q.r = &z; q.op = c->op; cond(&q, l, sense); return; }
        default: { int op = compare(c); e(string("j") + cc[sense ? op : inv[op]] + " " + l); return; } }
        e("test al, al"); e((sense ? "jnz " : "jz ") + l);
    }
    int compare(Cn* c) {                                  // sets the flags; returns the operator to test, sides may be swapped
        static const int sw[] = { 0, 1, 4, 5, 2, 3 }; Ex* l = c->l, * r = c->r; int op = c->op; cur = c->at;
        if (l->k != X::Ref && l->k != X::Func && r->k == X::Ref) { std::swap(l, r); op = sw[op]; } if (l->k == X::Fig || l->k == X::Str) { std::swap(l, r); op = sw[op]; }
        bool ln = Parser::isNumeric(l), rn = Parser::isNumeric(r); Ex z = *r; if (r->k == X::Fig && r->l.fig == 1 && ln) { z.k = X::Num; z.l = Lit(); z.l.isNum = true; z.l.s = "0"; r = &z; rn = true; }
        if (ln && rn) {
            NP a = plan(l), b = plan(r);
            if (a.ok && b.ok && std::max(a.d - a.s, b.d - b.s) + std::max(a.s, b.s) <= 18) {
                int s = std::max(a.s, b.s); native(l); upscale(s - a.s); if (r->k == X::Num) { i64 k = atoll(r->l.s.c_str()) * (r->l.neg ? -1 : 1) * p10(s - b.s); if (k == 0) { e("test rax, rax"); return op; } if (k >= -2147483647LL && k <= 2147483647LL) { e("cmp rax, " + num(k)); return op; } }
                int t = temp(); e("mov " + T_(t) + ", rax"); native(r); upscale(s - b.s); e("cmp " + T_(t) + ", rax"); return op;
            }
            general(l); general(r); call("CB_DCmp"); e("cmp eax, 0"); return op;
        }
        if (r->k == X::Num) { z = *r; z.k = X::Str; z.l.isNum = false; r = &z; }    // a number against text is compared as text
        if (r->k == X::Fig) { Loc x = prep(l); Loc y = prep(r); if (x.kind >= 1 && x.kind <= 5 && x.kind != 1) { Ex q = z; q.k = X::Str; q.l.s = figText(r->l, (size_t)std::max(1, x.it->digits)); Loc w = prep(&q); call("CB_Cmp", { A(x), N(x), D(x), A(w), N(w), D(w) }); } else if (x.k && x.len == 1) { e("cmp " + mem(x, 1) + ", " + num((unsigned char)y.bytes[0])); return unsignedOp(op); } else call("CB_CmpFill", { A(x), N(x), A(y), N(y) }); e("cmp eax, 0"); return op; }
        Loc x = prep(l), y = prep(r); bool xt = !(x.kind >= 1 && x.kind <= 5), yt = !(y.kind >= 1 && y.kind <= 5);
        if (xt && yt && x.k && y.k && x.len == 1 && y.len == 1 && op < 2) { if (!y.bytes.empty()) { e("cmp " + mem(x, 1) + ", " + num((unsigned char)y.bytes[0])); return op; } string m = mem(y, 1); e("mov al, " + m); e("cmp " + mem(x, 1) + ", al"); return op; }
        if ((xt && yt) || x.kind == 9 || y.kind == 9) call("CB_CmpStr", { A(x), N(x), A(y), N(y) }); else call("CB_Cmp", { A(x), N(x), D(x), A(y), N(y), D(y) }); e("cmp eax, 0"); return op;
    }
    int unsignedOp(int op) { if (op >= 2) { string s = newL(), d = newL(); e("ja " + s); e("sbb eax, eax"); e("jmp " + d); lab(s); e("mov eax, 1"); lab(d); e("cmp eax, 0"); } return op; }

    // ---- PERFORM: the run-time keeps a stack of (paragraph that ends the range, where to go back to)
    void performRange(int from, int to) {
        string back = newL(); use("RV_PerfPtr"); use("RV_PerfStack"); e("mov rax, RV_PerfPtr"); e("mov QWORD PTR [rax], " + num(P->paras[(size_t)to].id)); e("lea rcx, " + back); e("mov QWORD PTR [rax+8], rcx"); e("add rax, 16"); e("mov RV_PerfPtr, rax");
        e("lea rcx, RV_PerfStack+131040"); e("cmp rax, rcx"); string bad = newL(); e("ja " + bad); const string& to1 = P->paras[(size_t)from].label; tail << bad << ":\n    mov ecx, " << rl(cur) << "\n    call CB_PerfOver\n    jmp " << to1 << "\n"; use("CB_PerfOver"); e("jmp " + to1); lab(back);
    }
    void paraEnd(const Para& q) { lab(q.label + "$X"); if (!q.exits) return; string n = newL(); use("RV_PerfPtr"); e("mov rax, RV_PerfPtr"); e("cmp QWORD PTR [rax-16], " + num(q.id)); e("jne " + n); e("sub rax, 16"); e("mov RV_PerfPtr, rax"); e("jmp QWORD PTR [rax+8]"); lab(n); }
    void body(const Body& b) { for (St* s : b) stmt(s); }

    // a line number for run-time messages; the upper bits say which source file, 0 is the main one
    vector<const SrcFile*> lineFiles;
    i64 rl(const Tok& t) { if (!t.f || t.f == mainF) return t.line; size_t i = 0; while (i < lineFiles.size() && lineFiles[i]->name != t.f->name) i++; if (i == lineFiles.size()) lineFiles.push_back(t.f); return t.line + ((i64)(i + 1) << 20); }
    void mark(const Tok& at) {
        cur = at; if (at.f == lastF && at.line == lastLine) return; lastF = at.f; lastLine = at.line; if (!at.f || at.line < 1 || at.line > (int)at.f->lines.size()) return; string s = at.f->lines[(size_t)at.line - 1];
        if (s.size() > 72 && opt.format != 2) s.resize(72); size_t b = s.find_first_not_of(" 0123456789"); if (b == string::npos || b > 12) b = s.find_first_not_of(" "); s = b == string::npos ? "" : s.substr(b, 90); for (char& c : s) if ((unsigned char)c < 32 || (unsigned char)c > 126) c = '.'; while (!s.empty() && (s.back() == ' ' || s.back() == '\\')) s.pop_back();
        o << "; " << (at.f != mainF ? nameOf(at.f->name) + " " : "") << at.line << ": " << s << "\n";
    }
    void either(St* s, const std::function<void(const string&)>& failed) {   // run b[0] when the test jumps, else b[1]
        string bad = newL(), end = newL(); failed(bad); body(s->b.size() > 1 ? s->b[1] : Body()); e("jmp " + end); lab(bad); if (!s->b.empty()) body(s->b[0]); lab(end);
    }
    void fileResult(St* s, FileD* f) {                    // after a file operation
        if (!s->f2 && !s->f3) { guardFile(f); return; }
        string ok = newL(), end = newL(), bad = newL(); call("CB_FCode", { L(f->label) }); e("cmp eax, 10"); e("jl " + ok);
        if (s->f2) { if (s->k == "READ" && f->org <= 1) { e("cmp eax, 10"); e("jne " + bad); } else { e("cmp eax, 30"); e("jge " + bad); } body(s->b[0]); e("jmp " + end); }
        lab(bad); guardFile(f); e("jmp " + end); lab(ok); body(s->b[1]); lab(end);
    }
    void guardFile(FileD* f) {
        if (f->decl >= 0) { string ok = newL(); call("CB_FCode", { L(f->label) }); e("cmp eax, 10"); e("jl " + ok); int to = P->paras[(size_t)f->decl].last; performRange(f->decl, to); lab(ok); return; }
        if (f->status.empty()) call("CB_FCheck", { L(f->label), I(rl(cur)) });
    }
    Ex* ref(Item* i) { Ex* x = new Ex; x->k = X::Ref; x->it = i; x->at = cur; return x; }
    Ex* small(i64 v) { Ex* x = new Ex; x->k = X::Num; x->at = cur; x->l.isNum = true; x->l.s = num(v < 0 ? -v : v); x->l.neg = v < 0; return x; }
    void storeRax(Ex* t, int digits = 9) { Ex x; x.k = X::Tmp; x.at = t->at; x.tmp = temp(); x.td = digits; e("mov " + T_(x.tmp) + ", rax"); store(&x, t, false, 0); }

    void stmt(St* s) {
        int saved = tmpCur; mark(s->at); const string& k = s->k;
        if (k == "MOVE") { Ex* src = s->e[0]; bool pin = s->t.size() > 1 && src->k != X::Num && src->k != X::Str && src->k != X::Fig && !(src->k == X::Ref && src->subs.empty() && !src->rp); if (pin) { Loc l = prep(src); pinned[src] = l; } for (Ex* t : s->t) { int q = tmpCur; moveTo(s->e[0], t); tmpCur = q; } if (pin) pinned.clear(); }
        else if (k == "CORR" && (s->f2 || s->f3)) { corrSe = temp(); int se = corrSe; e("mov " + T_(se) + ", 0"); for (St* q : s->sub) { q->at = s->at; stmt(q); } corrSe = 0; either(s, [&](const string& l) { e("cmp BYTE PTR [rbp" + num(se) + "], 0"); e("jne " + l); }); }
        else if (k == "MOVECORR" || k == "CORR") { for (St* q : s->sub) { q->at = s->at; stmt(q); } }
        else if (k == "COMPUTE") compute(s);
        else if (k == "DIVREM") divRem(s);
        else if (k == "DISPLAY") {
            for (Ex* x : s->e) { int q = tmpCur; if (x->k == X::Num) { Ex y = *x; y.k = X::Str; string d = x->l.s; if (x->l.scale) { while ((int)d.size() < x->l.scale) d = "0" + d; d.insert(d.size() - (size_t)x->l.scale, Lexer::comma ? "," : "."); } y.l.s = (x->l.neg ? "-" : "") + d; x = new Ex(y); } Loc l = prep(x); call("CB_Display", { A(l), N(l), D(l) }); tmpCur = q; }
            call(s->f1 ? "CB_DispEnd" : "CB_DispLn");
        }
        else if (k == "SCRSHOW" || k == "SCRGET") screen(s);
        else if (k == "ACCEPT") { Loc l = prep(s->t[0]); if (s->n < 0) call("CB_Accept", { A(l), N(l), D(l) }); else call("CB_AcceptFrom", { I(s->n), A(l), N(l), D(l) }); }
        else if (k == "IF") { string f = newL(); cond(s->c, f, false); tmpCur = saved; body(s->b[0]); if (s->b[1].empty()) lab(f); else { string d = newL(); e("jmp " + d); lab(f); body(s->b[1]); lab(d); } }
        else if (k == "EVALUATE") {
            string end = newL(); vector<string> ls; size_t i = 0;
            // WHENs without statements share the next one's
            for (Cn* c : s->cs) { ls.push_back(newL()); cond(c, ls.back(), true); tmpCur = saved; (void)i; }
            if (s->f1) body(s->b.back()); e("jmp " + end); for (size_t n = 0; n < s->cs.size(); n++) { lab(ls[n]); body(s->b[n]); if (!s->b[n].empty()) { if (n + 1 < s->cs.size()) e("jmp " + end); } else if (n + 1 == s->cs.size() && s->f1) body(s->b.back()); } lab(end);
        }
        else if (k == "PERFORM") perform(s);
        else if (k == "GO") {
            if (s->e.empty()) {
                Para& q = P->paras[(size_t)curPara]; if (q.altered) { use("RV_PerfPtr"); string k = newL(); e("mov rax, " + q.label + "$A"); e("test rax, rax"); e("jz " + k); e("jmp rax"); lab(k); }
                if (s->n >= 0) e("jmp " + P->paras[(size_t)s->n].label); else { string m = "GO TO has no target; ALTER has not set one"; if (!q.altered) fail(s->at, "GO TO needs a paragraph name here; no ALTER names this paragraph"); use("CB_Fatal"); e("lea rcx, " + lit(m)); imm("rdx", (i64)m.size()); imm("r8", rl(s->at)); e("call CB_Fatal"); }
            } else { integer(s->e[0]); vector<St*> all{ s }; all.insert(all.end(), s->sub.begin(), s->sub.end()); for (size_t i = 0; i < all.size(); i++) { e("cmp rax, " + num((i64)i + 1)); e("je " + P->paras[(size_t)all[i]->n].label); } }
        }
        else if (k == "ALTER") { for (St* q : s->sub) { e("lea rax, " + P->paras[(size_t)q->sub[1]->n].label); e("mov " + P->paras[(size_t)q->sub[0]->n].label + "$A, rax"); } }
        else if (k == "SETPTR") { native(toPlan(s->e[0])); int v = temp(); e("mov " + T_(v) + ", rax"); for (Ex* q : s->t) putPtr(q, v); }
        else if (k == "ALLOCATE") {
            integer(s->e[0]); int n = temp(); e("mov " + T_(n) + ", rax"); call("CB_Alloc", { Tm(n) }); int v = temp(); e("mov " + T_(v) + ", rax"); if (s->t.size() > 1) putPtr(s->t[1], v); if (s->t[0]) { e("mov rax, " + T_(v)); e("mov QWORD PTR " + s->t[0]->it->root->label + ", rax"); if (s->f1) initialize(s->t[0], true); }
        }
        else if (k == "FREE") { for (size_t i = 0; i < s->t.size(); i++) { Ex* q = s->t[i]; int z = temp(); if (s->flag[i]) { string l = "QWORD PTR " + q->it->root->label; if (!q->it->linkage || q->it->parent) fail(q->at, "FREE ADDRESS OF needs a BASED item"); e("mov rax, " + l); e("mov " + T_(z) + ", rax"); call("CB_Free", { Tm(z) }); e("mov " + l + ", 0"); } else { native(q); e("mov " + T_(z) + ", rax"); call("CB_Free", { Tm(z) }); e("mov " + T_(z) + ", 0"); putPtr(q, z); } } }
        else if (k == "CONTINUE") {}
        else if (k == "NEXT") e("jmp " + sentL);
        else if (k == "STOP") { if (!s->e.empty()) { integer(s->e[0]); e("mov RV_ReturnCode, eax"); use("RV_ReturnCode"); } call("CB_Stop"); }
        else if (k == "PAUSE") { Loc l = prep(s->e[0]); call("CB_Display", { A(l), N(l), D(l) }); call("CB_DispLn"); int t = temp(); e("lea rax, [rbp" + num(t) + "]"); int a = temp(); e("mov " + T_(a) + ", rax"); call("CB_Accept", { Tm(a), I(1), L(alDesc()) }); }
        else if (k == "GOBACK") e("jmp " + endL);
        else if (k == "EXIT") {
            if (s->s == "PROGRAM") { if (!P->main) e("jmp " + endL); } else if (s->s == "PERFORM" || s->s == "CYCLE") { if (loops.empty()) fail(s->at, "EXIT PERFORM outside an inline PERFORM"); e("jmp " + (s->s == "CYCLE" ? loops.back().second : loops.back().first)); }
            else if (s->s == "PARAGRAPH") e("jmp " + paraL); else if (s->s == "SECTION") e("jmp " + sectL);
        }
        else if (k == "INITIALIZE") { for (Ex* t : s->t) { int q = tmpCur; if (s->sub.empty()) initialize(t, s->f1); else initReplacing(t, s); tmpCur = q; } }
        else if (k == "SETCOND") { for (size_t i = 0; i < s->t.size(); i++) { int q = tmpCur; moveTo(s->e[i], s->t[i]); tmpCur = q; } }
        else if (k == "STRING") {
            int pt = 0; if (s->t.size() > 1) { integer(s->t[1]); pt = temp(); e("mov " + T_(pt) + ", rax"); } Loc d = prep(s->t[0]); call("CB_StrBegin", { A(d), N(d), pt ? Tm(pt) : I(1) });
            for (size_t i = 0; i < s->e.size(); i += 2) { int q = tmpCur; Loc x = prep(s->e[i]), y; if (x.it && x.it->numeric()) { if (x.it->kind != 1 || x.it->sign) fail(s->e[i]->at, "STRING needs text or an unsigned DISPLAY number"); } if (s->e[i + 1]) y = prep(s->e[i + 1]); call("CB_StrAdd", { A(x), N(x), s->e[i + 1] ? A(y) : I(0), s->e[i + 1] ? N(y) : I(0) }); tmpCur = q; }
            if (pt) { call("CB_StrPtr"); storeRax(s->t[1]); } if (s->f2 || s->f3) either(s, [&](const string& l) { call("CB_StrOver"); e("test al, al"); e("jnz " + l); });
        }
        else if (k == "UNSTRING") {
            int pt = 0; if (s->t[0]) { integer(s->t[0]); pt = temp(); e("mov " + T_(pt) + ", rax"); } Loc x = prep(s->e[0]); call("CB_UnBegin", { A(x), N(x), pt ? Tm(pt) : I(1) });
            vector<Loc> ds; for (size_t i = 1; i < s->e.size(); i++) ds.push_back(prep(s->e[i])); for (size_t i = 0; i < ds.size(); i++) call("CB_UnDelim", { A(ds[i]), N(ds[i]), I(s->flag[i]) }); string done = newL();
            for (St* q : s->sub) { int m = tmpCur; Loc d = prep(q->t[0]); call("CB_UnInto", { A(d), N(d), D(d) }); e("test al, al"); e("jz " + done); if (q->t[1]) { Loc w = prep(q->t[1]); call("CB_UnDelIn", { A(w), N(w), D(w) }); } if (q->t[2]) { call("CB_UnCount"); storeRax(q->t[2]); } tmpCur = m; }
            lab(done); if (pt) { call("CB_UnPtr"); storeRax(s->t[0]); } if (s->t[1]) { call("CB_UnTally"); Ex x2; x2.k = X::Tmp; x2.at = s->at; x2.tmp = temp(); x2.td = 9; e("mov " + T_(x2.tmp) + ", rax"); Ex b; b.k = X::Bin; b.op = '+'; b.at = s->at; b.a = { s->t[1], &x2 }; store(&b, s->t[1], false, 0); }
            if (s->f2 || s->f3) either(s, [&](const string& l) { call("CB_UnOver"); e("test al, al"); e("jnz " + l); });
        }
        else if (k == "INSPECT") inspect(s);
        else if (k == "SEARCH") search(s);
        else if (k == "CALL") callStmt(s);
        else if (k == "CANCEL") { for (Ex* x : s->e) if (x->k == X::Str) for (Prog* q : gProgs) if (q->name == upper(x->l.s)) e("mov BYTE PTR " + q->label + "$ON, 2"); }
        else if (k == "OPEN") { for (St* q : s->sub) { mark(q->at); openName(q->file); call("CB_Open", { L(q->file->label), I(q->n) }); guardFile(q->file); } }
        else if (k == "CLOSE") { for (St* q : s->sub) { call("CB_Close", { L(q->file->label) }); guardFile(q->file); } }
        else if (k == "READ") {
            FileD* f = s->file; bool key = f->org >= 2 && s->n == 0 && (!s->p1.empty() || f->access == 1 || (f->access == 2 && !s->f2 ? true : f->access == 2 && !atEnd(s))); int kn = 0; if (!s->p1.empty() && f->org == 3) kn = keyNo(f, s->p1, s->at);
            if (key) call("CB_ReadKey", { L(f->label), I(kn) }); else call("CB_ReadNext", { L(f->label), I(s->n == 2) });
            if (!s->t.empty()) { string no = newL(); call("CB_FCode", { L(f->label) }); e("cmp eax, 10"); e("jge " + no); moveTo(ref(f->recs[0]), s->t[0]); lab(no); } fileResult(s, f);
        }
        else if (k == "WRITE" || k == "REWRITE") {
            Ex* r = s->t[0]; if (!s->e.empty() && s->e[0]) moveTo(s->e[0], r); int adv = 0; if (s->e.size() > 1 && s->e[1]) { integer(s->e[1]); adv = temp(); e("mov " + T_(adv) + ", rax"); } Loc l = prep(r); if (s->file->varIt) { integer(ref(s->file->varIt)); l.lenT = temp(); e("mov " + T_(l.lenT) + ", rax"); l.k = false; }
            if (k == "WRITE") call("CB_Write", { L(s->file->label), A(l), N(l), adv ? Tm(adv) : I(s->n), I(s->f1) }); else call("CB_Rewrite", { L(s->file->label), A(l), N(l) }); fileResult(s, s->file);
        }
        else if (k == "DELETE") { call("CB_Delete", { L(s->file->label) }); fileResult(s, s->file); }
        else if (k == "START") { call("CB_Start", { L(s->file->label), I(s->file->org == 3 && !s->p1.empty() ? keyNo(s->file, s->p1, s->at) : 0), I(s->n < 0 ? 0 : s->n) }); fileResult(s, s->file); }
        else if (k == "SORT" || k == "MERGE") {
            FileD* f = s->file; call("CB_SortBegin", { I(f->recLen), L(keyTable(s, 0)), I((i64)s->keys.size()) }); size_t pi = 0; if (s->f1) { performRange(s->sub[pi]->n, s->sub[pi]->m); pi++; } for (FileD* q : s->files) { openName(q); call("CB_SortUsing", { L(q->label), I(rl(s->at)) }); }
            call("CB_SortRun"); if (s->f2) performRange(s->sub[pi]->n, s->sub[pi]->m); for (FileD* q : s->files2) { openName(q); call("CB_SortGiving", { L(q->label), I(rl(s->at)) }); }
        }
        else if (k == "SORTTAB") { Ex t = *s->t[0]; t.subs.push_back(small(1)); Loc l = prep(&t); i64 n = t.it->occurs; int c = 0; if (t.it->dep) { integer(ref(t.it->dep)); c = temp(); e("mov " + T_(c) + ", rax"); } call("CB_SortTable", { A(l), I(t.it->size), c ? Tm(c) : I(n), L(keyTable(s, t.it->off)), I((i64)s->keys.size()) }); }
        else if (k == "RELEASE") { if (!s->e.empty()) moveTo(s->e[0], s->t[0]); Loc l = prep(s->t[0]); call("CB_SortAdd", { A(l) }); }
        else if (k == "RETURN") { string bad = newL(), end = newL(); call("CB_SortNext", { L(s->file->recs[0]->label) }); e("test al, al"); e("jz " + bad); if (!s->t.empty()) moveTo(ref(s->file->recs[0]), s->t[0]); body(s->b[1]); e("jmp " + end); lab(bad); body(s->b[0]); lab(end); }
        else fail(s->at, k + " is not supported");
        tmpCur = saved;
    }
    Ex* toPlan(Ex* x) { if (plan(x).ok) return x; general(x); call("CB_DToInt"); Ex* r = new Ex; r->k = X::Tmp; r->at = x->at; r->tmp = temp(); r->td = 18; e("mov " + T_(r->tmp) + ", rax"); return r; }
    void putPtr(Ex* t, int v) { if (t->k == X::Addr) { e("mov rax, " + T_(v)); e("mov QWORD PTR " + t->a[0]->it->root->label + ", rax"); return; } Loc l = prep(t); string m = mem(l, 8); e("mov rax, " + T_(v)); e("mov " + m + ", rax"); }
    Ex* asText(Ex* x) { if (x->k != X::Num) return x; Ex y = *x; y.k = X::Str; string d = x->l.s; if (x->l.scale) { while ((int)d.size() < x->l.scale) d = "0" + d; d.insert(d.size() - (size_t)x->l.scale, Lexer::comma ? "," : "."); } y.l.s = (x->l.neg ? "-" : "") + d; return new Ex(y); }
    void screen(St* s) {
        bool get = s->k == "SCRGET"; call("CB_ScBegin", { I(get) }); auto value = [&](Ex* x) { int t = temp(); if (x) { integer(x); e("mov " + T_(t) + ", rax"); } else e("mov " + T_(t) + ", -1"); return t; };
        for (SField& f : s->scr) {
            int q = tmpCur; cur = f.at; bool in = (f.flags & 16384) != 0; if (!s->f1 && !f.lh && !f.ch) { if (&f == &s->scr[0]) call("CB_ScHere"); else call("CB_ScPos", { I(0), I(0), I(0), I(0) }); }
            else if (f.div) { integer(f.l); int a = temp(), b = temp(); e("cqo"); e("mov ecx, " + num(f.div)); e("idiv rcx"); e("mov " + T_(a) + ", rax"); e("mov " + T_(b) + ", rdx"); call("CB_ScPos", { I(1), Tm(a), I(1), Tm(b) }); } else { int a = value(f.l), b = value(f.c); call("CB_ScPos", { I(f.lh), Tm(a), I(f.ch), Tm(b) }); }
            int fg = value(f.fg), bg = value(f.bg); Loc l; bool text = false;
            if (f.buf) { Ex* b = ref(f.buf); text = true; if (f.src && (!get || in)) moveTo(f.src, b); else if (in) { Loc z = prep(b); fillBytes(z, ' '); } l = prep(b); } else if (f.src) { l = prep(asText(f.src)); text = true; }
            call("CB_ScItem", { I(f.flags & 0x1FFFF), Tm(fg), Tm(bg), text ? A(l) : I(0), text ? N(l) : I(0), text ? D(l) : I(0) }); tmpCur = q;
        }
        if (!get) { call("CB_ScShow"); return; }
        call("CB_ScAccept"); int r = temp(); e("movzx eax, al"); e("mov " + T_(r) + ", rax"); for (SField& f : s->scr) if (f.dst && f.buf) { int q = tmpCur; moveTo(ref(f.buf), f.dst); tmpCur = q; }
        if (!s->t.empty()) { Item* i = new Item; i->kind = 1; i->digits = 4; i->size = 4; i->label = "SF_CRT"; i->root = i; i->level = 77; crtItem = true; use("RV_CrtStat"); e("movsxd rax, RV_CrtStat"); storeRax(ref(i), 4); moveTo(ref(i), s->t[0]); }
        if (s->f2 || s->f3) either(s, [&](const string& l) { e("cmp " + T_(r) + ", 0"); e("je " + l); });
    }
    bool crtItem = false;
    static bool atEnd(St*) { return false; }
    int keyNo(FileD* f, const string& n, const Tok& at) { for (size_t i = 0; i < f->keys.size(); i++) if (f->keys[i].name == n) return (int)i; for (size_t i = 0; i < f->keys.size(); i++) for (Item* r : f->recs) { std::function<Item*(Item*)> fd = [&](Item* x) -> Item* { if (x->name == n) return x; for (Item* q : x->kids) if (Item* z = fd(q)) return z; return nullptr; }; Item* q = fd(r); if (q && q->off == f->keys[i].it->off) return (int)i; } fail(at, n + " is not a key of " + f->name); }
    string keyTable(St* s, i64 base) { string t; for (auto& q : s->keys) t += string(t.empty() ? "" : "\n    ") + "DWORD " + num(q.first->off - base) + "," + num(q.second) + "\n    QWORD " + desc(q.first->kind, flagsOf(q.first), q.first->digits, q.first->scale, q.first->size, ""); string l = "K_" + num((i64)tables.size() + 1); tables.push_back({ l, t }); return l; }
    void openName(FileD* f) { if (f->assignIt && f->assignIt->linkage) { Loc l = prep(ref(f->assignIt)); addr("rax", l); e("mov QWORD PTR " + f->label + "+40, rax"); } }

    void compute(St* s) {
        int se = corrSe; if (s->f2 || s->f3) { se = temp(); e("mov " + T_(se) + ", 0"); } size_t n = s->t.size();
        if (s->s == "SHARED") { Ex* v = s->e.back(); NP q = plan(v); if (q.ok && v->k != X::Num) { native(v); Ex r; r.k = X::Tmp; r.at = v->at; r.tmp = temp(); r.td = q.d; r.ts = q.s; e("mov " + T_(r.tmp) + ", rax"); *v = r; } else if (!q.ok) { Ex* h = hidden("SUM", std::min(18, std::max(0, decimals(v)))); store(v, h, false, 0); *v = *h; } }
        else if (s->f1 && n > 1 && plan(s->e[0]).ok) { Ex* v = s->e[0]; NP q = plan(v); if (v->k != X::Num) { native(v); Ex r; r.k = X::Tmp; r.at = v->at; r.tmp = temp(); r.td = q.d; r.ts = q.s; e("mov " + T_(r.tmp) + ", rax"); *v = r; } }
        else if (s->f1 && n > 1) {                        // one large value for several targets
            general(s->e[0]); for (size_t i = 0; i < n; i++) { int q = tmpCur; Loc l = prep(s->t[i]); call("CB_DStore", { A(l), D(l), I((s->flag[i] ? 1 : 0) | (se ? 2 : 0)) }); if (se) e("or BYTE PTR [rbp" + num(se) + "], al"); tmpCur = q; } call("CB_DDrop"); n = 0;
        }
        for (size_t i = 0; i < n; i++) { int q = tmpCur; Ex* x = s->e[s->f1 ? 0 : i]; store(x, s->t[i], s->flag[i], se); tmpCur = q; }
        if (se && se != corrSe) either(s, [&](const string& l) { e("cmp BYTE PTR [rbp" + num(se) + "], 0"); e("jne " + l); });
    }
    int corrSe = 0;                                       // the size error flag shared by all items of ADD CORRESPONDING
    static int decimals(const Ex* x) { if (x->k == X::Num) return x->l.scale; if (x->k == X::Ref && !x->rp && x->it->kind >= 1 && x->it->kind <= 3) return x->it->scale; if (x->k == X::Len) return 0; if (x->k == X::Neg) return decimals(x->a[0]); if (x->k == X::Bin && (x->op == '+' || x->op == '-')) return std::max(decimals(x->a[0]), decimals(x->a[1])); return 18; }
    int hiddenNo = 0;
    Ex* hidden(const char* n, int scale) { Item* i = new Item; i->name = n; i->kind = 3; i->digits = 37; i->sign = true; i->size = 19; i->scale = scale; i->level = 77; i->root = i; i->external = true; i->label = string("T_") + n + num(++hiddenNo); temps.push_back(i); return ref(i); }
    void divRem(St* s) {                                  // remainder = dividend - divisor * truncated quotient
        int se = 0; if (s->f2 || s->f3) { se = temp(); e("mov " + T_(se) + ", 0"); } Ex* a = s->e[0], * b = s->e[1], * q = s->t[0], * r = s->t[1];
        NP ra = plan(a), rb = plan(b); int rs = std::max(ra.ok ? ra.s : 9, (rb.ok ? rb.s : 9) + std::max(0, q->it->scale)); Ex* tq = hidden("QUOT", std::max(0, q->it->scale)), * tr = hidden("REM", std::min(rs, 18));
        Ex d; d.k = X::Bin; d.op = '/'; d.at = s->at; d.a = { a, b }; store(&d, tq, false, 0); Ex m; m.k = X::Bin; m.op = '*'; m.at = s->at; m.a = { tq, b }; Ex x; x.k = X::Bin; x.op = '-'; x.at = s->at; x.a = { a, &m }; store(&x, tr, false, 0);
        store(&d, q, s->flag[0], se); string no = newL(); if (se) { e("cmp BYTE PTR [rbp" + num(se) + "], 0"); e("jne " + no); } store(tr, r, false, se); lab(no); if (se) either(s, [&](const string& l) { e("cmp BYTE PTR [rbp" + num(se) + "], 0"); e("jne " + l); });
    }
    vector<Item*> temps; int counters = 0;               // PERFORM n TIMES counters are static: the performed paragraphs reuse the frame
    void perform(St* s) {
        auto once = [&] { if (!s->sub.empty()) performRange(s->sub[0]->n, s->sub[0]->m); else body(s->b[0]); }; string top = newL(), next = newL(), end = newL(); int saved = tmpCur;
        if (s->s == "ONCE") { loops.push_back({ end, end }); once(); loops.pop_back(); lab(end); return; }
        if (s->s == "TIMES") { integer(s->e[0]); string c = "QWORD PTR N_" + num(++counters); e("mov " + c + ", rax"); lab(top); e("cmp " + c + ", 0"); e("jle " + end); loops.push_back({ end, next }); once(); loops.pop_back(); lab(next); e("dec " + c); e("jmp " + top); lab(end); return; }
        if (s->s == "UNTIL") { lab(top); if (!s->f1) { cond(s->c, end, true); tmpCur = saved; } loops.push_back({ end, next }); once(); loops.pop_back(); lab(next); if (s->f1) { cond(s->c, top, false); } else e("jmp " + top); lab(end); return; }
        size_t n = s->t.size(); vector<string> tops; for (size_t i = 0; i < n; i++) tops.push_back(newL()); auto set = [&](size_t i) { int q = tmpCur; store(s->e[i * 2], s->t[i], false, 0); tmpCur = q; }; auto step = [&](size_t i) { int q = tmpCur; Ex b; b.k = X::Bin; b.op = '+'; b.at = s->at; b.a = { s->t[i], s->e[i * 2 + 1] }; store(&b, s->t[i], false, 0); tmpCur = q; };
        for (size_t i = 0; i < n; i++) set(i);
        if (!s->f1) {                                     // test before
            vector<string> outs; outs.push_back(end); for (size_t i = 1; i < n; i++) outs.push_back(newL());
            for (size_t i = 0; i < n; i++) { lab(tops[i]); cond(s->cs[i], outs[i], true); tmpCur = saved; }
            loops.push_back({ end, next }); once(); loops.pop_back(); lab(next); step(n - 1); e("jmp " + tops[n - 1]);
            for (size_t i = n - 1; i > 0; i--) { lab(outs[i]); set(i); step(i - 1); e("jmp " + tops[i - 1]); } lab(end); return;
        }
        lab(top); loops.push_back({ end, next }); once(); loops.pop_back(); lab(next);
        for (size_t i = n; i-- > 0;) { string out = newL(); cond(s->cs[i], out, true); tmpCur = saved; step(i); e("jmp " + top); lab(out); if (i) set(i); } lab(end);
    }
    void initItem(Item* i, Ex* base, i64 rel, bool filler) {   // base: address in base->tmp, rel: offset from it
        if (i->redef) return; if (i->name.empty() && !filler && i->kids.empty()) return;
        auto one = [&] {
            if (!i->kids.empty()) { for (Item* k : i->kids) initItem(k, base, rel + k->off - i->off, filler); return; }
            string b; if (i->numeric()) { Lit z; z.fig = 1; if (!encode(i, z, b)) b = string((size_t)i->size, '\0'); } else if (i->kind == 6) { e("mov rax, " + T_(base->tmp)); e("lea rax, [rax" + plus(rel) + "]"); int t = temp(); e("mov " + T_(t) + ", rax"); Ex* z = small(0); Loc x = prep(z); call("CB_Move", { A(x), N(x), D(x), Tm(t), I(i->size), L(descOf(i)) }); return; } else b = string((size_t)i->size, ' ');
            e("mov rdi, " + T_(base->tmp)); if (rel) e("add rdi, " + num(rel)); bool same = true; for (char c : b) if (c != b[0]) same = false; if (same) { imm("rcx", i->size); imm("rax", (unsigned char)b[0]); e("rep stosb"); } else { e("lea rsi, " + lit(b)); imm("rcx", i->size); e("rep movsb"); }
        };
        if (i->occurs > 1 && !filler && hasFiller(i)) { eachRow(i, base, rel, [&](Ex* b) { for (Item* k : i->kids) initItem(k, b, k->off - i->off, filler); }); return; }
        one(); if (i->occurs > 1) { e("mov rcx, " + T_(base->tmp)); if (rel) e("add rcx, " + num(rel)); e("mov r8, rcx"); e("add rcx, " + num(i->size)); imm("rdx", i->size * (i->occurs - 1)); imm("r9", i->size); use("CB_FillAll"); e("call CB_FillAll"); }
    }
    static bool hasFiller(const Item* i) { if (i->kids.empty()) return i->name.empty(); for (const Item* k : i->kids) if (!k->redef && hasFiller(k)) return true; return false; }
    void eachRow(Item* i, Ex* base, i64 rel, const std::function<void(Ex*)>& f) {     // f for every element of a table
        Ex b; b.tmp = temp(); int c = temp(); e("mov rax, " + T_(base->tmp)); if (rel) e("add rax, " + num(rel)); e("mov " + T_(b.tmp) + ", rax"); e("mov " + T_(c) + ", " + num(i->occurs)); string l = newL(); lab(l); f(&b); e("add " + T_(b.tmp) + ", " + num(i->size)); e("dec " + T_(c)); e("jnz " + l);
    }
    static int category(const Item* i) { return i->kind == 7 ? 3 : i->kind == 6 ? 4 : i->numeric() ? 2 : !i->picx.empty() && i->picx.find_first_not_of('A') == string::npos ? 0 : 1; }
    void initBy(Item* i, Ex* base, i64 rel, St* s) {
        if (i->redef) return; if (i->kids.empty() && ((i->name.empty() && !s->f1) || i->isIndex)) return;
        auto one = [&](Ex* b, i64 r) {
            if (!i->kids.empty()) { for (Item* k : i->kids) initBy(k, b, r + k->off - i->off, s); return; }
            for (St* q : s->sub) if (q->n == category(i)) { int m = tmpCur; Ex v = *q->e[0]; if (v.k == X::Fig) { v.k = X::Str; v.l.s = figText(v.l, (size_t)i->size); v.l.fig = 0; v.l.all = false; } Loc x = prep(&v); e("mov rax, " + T_(b->tmp)); if (r) e("add rax, " + num(r)); int t = temp(); e("mov " + T_(t) + ", rax"); call("CB_Move", { A(x), N(x), D(x), Tm(t), I(i->size), L(descOf(i)) }); tmpCur = m; break; }
        };
        if (i->occurs > 1) eachRow(i, base, rel, [&](Ex* b) { one(b, 0); }); else one(base, rel);
    }
    void initReplacing(Ex* t, St* s) {
        Item* i = t->it; if (t->rp) fail(t->at, "INITIALIZE REPLACING cannot be used with reference modification"); if (!i->group()) { for (St* q : s->sub) if (q->n == category(i)) { moveTo(q->e[0], t); break; } return; }
        Loc l = prep(t); Ex b; b.tmp = temp(); addr("rax", l); e("mov " + T_(b.tmp) + ", rax"); for (Item* k : i->kids) initBy(k, &b, k->off - i->off, s);
    }
    void initialize(Ex* t, bool filler) {
        Item* i = t->it; if (!i->group() || t->rp) { Lit z; z.fig = i->numeric() && !t->rp ? 1 : 2; if (i->kind == 6 && !t->rp) z.fig = 1; Ex x; x.k = X::Fig; x.at = t->at; x.l = z; moveTo(&x, t); return; }
        Loc l = prep(t); Ex b; b.tmp = temp(); addr("rax", l); e("mov " + T_(b.tmp) + ", rax"); for (Item* k : i->kids) initItem(k, &b, k->off - i->off, filler);
    }
    void inspect(St* s) {
        Loc x = prep(s->t[0]); bool first = true, repl = false; 
        for (St* q : s->sub) {
            int m = tmpCur; if (first || (q->k == "REPL" && !repl && first == false)) { call("CB_InBegin", { A(x), N(x) }); first = false; if (q->k == "REPL") repl = true; }
            vector<Loc> l(4); for (size_t i = 0; i < q->e.size() && i < 4; i++) if (q->e[i]) { if (i == 1 && q->e[1]->k == X::Fig && q->e[0]) { Ex* f = new Ex(*q->e[1]); Loc w = prep(q->e[0]); if (w.k) { f->k = X::Str; f->l.s = figText(f->l, (size_t)w.len); f->l.fig = 0; f->l.all = false; } q->e[1] = f; } l[i] = prep(q->e[i]); }
            call("CB_InRange"); if (q->e.size() > 3 && q->e[3]) call("CB_InAfter", { A(l[3]), N(l[3]) }); if (q->e.size() > 2 && q->e[2]) call("CB_InBefore", { A(l[2]), N(l[2]) });
            if (q->k == "CONV") { if (l[0].k && l[1].k && l[0].len != l[1].len) fail(s->at, "INSPECT CONVERTING needs two strings of the same length"); call("CB_InConv", { A(l[0]), N(l[0]), A(l[1]) }); }
            else { if (q->k == "REPL" && q->n && l[0].k && l[1].k && l[0].len != l[1].len) fail(s->at, "INSPECT REPLACING needs two strings of the same length"); call("CB_InDo", { I(q->n), q->n ? A(l[0]) : I(0), q->n ? N(l[0]) : I(1), q->k == "REPL" ? A(l[1]) : I(0) }); if (q->k == "TALLY") { Ex t; t.k = X::Tmp; t.at = s->at; t.tmp = temp(); t.td = 9; e("mov " + T_(t.tmp) + ", rax"); Ex b; b.k = X::Bin; b.op = '+'; b.at = s->at; b.a = { q->t[0], &t }; store(&b, q->t[0], false, 0); } } tmpCur = m;
        }
    }
    void search(St* s) {
        Item* tab = s->t[0]->it; Ex* ix = s->t[1]; string top = newL(), out = newL(), end = newL(); int saved = tmpCur; if (s->f1) store(small(1), ix, false, 0); lab(top);
        int n = temp(); if (tab->dep) integer(ref(tab->dep)); else imm("rax", tab->occurs); e("mov " + T_(n) + ", rax"); integer(ix); e("cmp rax, " + T_(n)); e("jg " + out); e("cmp rax, 1"); e("jl " + out); vector<string> ls; for (Cn* c : s->cs) { ls.push_back(newL()); cond(c, ls.back(), true); }
        for (size_t i = 1; i < s->t.size(); i++) { Ex b; b.k = X::Bin; b.op = '+'; b.at = s->at; b.a = { s->t[i], small(1) }; store(&b, s->t[i], false, 0); } e("jmp " + top); tmpCur = saved; lab(out); body(s->b[0]); e("jmp " + end); for (size_t i = 0; i < ls.size(); i++) { lab(ls[i]); body(s->b[i + 1]); if (i + 1 < ls.size()) e("jmp " + end); } lab(end);
    }
    void callStmt(St* s) {
        static const char* reg[] = { "rcx", "rdx", "r8", "r9" }; vector<int> ts;
        for (size_t i = 1; i < s->e.size(); i++) {
            Ex* x = s->e[i]; char how = s->s2[i - 1]; int t = temp(); ts.push_back(t); if (!x) { e("mov " + T_(t) + ", 0"); continue; }
            if (how == 'V') { integer(x); e("mov " + T_(t) + ", rax"); continue; } Loc l = prep(x); if (how == 'R') { addr("rax", l); e("mov " + T_(t) + ", rax"); continue; }
            if (!l.k || l.len > 4000) fail(x->at, "BY CONTENT needs an item of fixed size, up to 4000 characters"); int c = temp((int)l.len); addr("rsi", l); e("lea rdi, [rbp" + num(c) + "]"); imm("rcx", l.len); e("rep movsb"); e("lea rax, [rbp" + num(c) + "]"); e("mov " + T_(t) + ", rax");
        }
        int fn = 0; string direct, none = newL(), done = newL(); bool canMiss = false;
        if (!s->s.empty()) { for (Prog* q : gProgs) if (q->name == s->s) direct = q->label; if (direct.empty()) { if (s->s == "C$SLEEP" || s->s == "CBL_GC_SLEEP") { e("mov rcx, " + T_(ts.at(0))); Loc l = prep(s->e[1]); (void)l; integer(s->e[1]); e("imul rax, rax, 1000"); int t = temp(); e("mov " + T_(t) + ", rax"); call("CB_Sleep", { Tm(t) }); return; } canMiss = true; e("jmp " + none); } }
        else if (s->e[0]->k == X::Ref && s->e[0]->it->isPtr) { native(s->e[0]); fn = temp(); canMiss = true; e("mov " + T_(fn) + ", rax"); e("test rax, rax"); e("jz " + none); }
        else { Loc l = prep(s->e[0]); fn = temp(); canMiss = true; for (Prog* q : gProgs) { if (q == P) continue; string no = newL(), nm = lit(q->name); Loc k; k.label = nm; k.len = (i64)q->name.size(); call("CB_CmpStr", { A(l), N(l), A(k), N(k) }); e("test eax, eax"); e("jnz " + no); e("lea rax, " + q->label); e("mov " + T_(fn) + ", rax"); e("jmp " + done); lab(no); } e("jmp " + none); lab(done); done = newL(); }
        if (!direct.empty() || fn) { for (size_t i = ts.size(); i-- > 0;) { e("mov " + string(i < 4 ? reg[i] : "rax") + ", " + T_(ts[i])); if (i >= 4) e("mov QWORD PTR [rsp+" + num(32 + 8 * ((i64)i - 4)) + "], rax"); } outMax = std::max(outMax, 32 + (ts.size() > 4 ? (int)(ts.size() - 4) * 8 : 0)); e("call " + (fn ? T_(fn) : direct)); if (!s->t.empty()) { e("movsxd rax, RV_ReturnCode"); use("RV_ReturnCode"); storeRax(s->t[0], 10); } if (s->f3) body(s->b[1]); e("jmp " + done); }
        if (canMiss) { lab(none); if (s->f2) body(s->b[0]); else { Loc l = prep(s->e[0]); call("CB_CallMissing", { A(l), N(l), I(rl(s->at)) }); } } lab(done);
    }

    // ---- a whole program
    string program(Prog* g) {
        P = g; o.str(""); tail.str(""); tmpCur = tmpMax = 0; outMax = 32; endL = newL(); lastF = nullptr; lastLine = 0; std::ostringstream head;
        size_t si = 0; auto sectEnd = [&](int s) { return P->paras[(size_t)P->paras[(size_t)s].last].label + "$X"; };
        std::function<void(const Body&)> alt = [&](const Body& b) { for (St* s : b) { if (s->k == "ALTER") for (St* q : s->sub) g->paras[(size_t)q->sub[0]->n].altered = true; for (const Body& c : s->b) alt(c); } }; for (const Sentence& s : g->body) alt(s.b);
        if (g->declEnd >= 0) e("jmp " + g->paras[(size_t)g->declEnd].label);
        for (size_t i = 0; i < g->paras.size(); i++) {
            const Para& q = g->paras[i]; curPara = (int)i; paraL = q.label + "$X"; sectL = q.section ? sectEnd((int)i) : q.sect >= 0 ? sectEnd(q.sect) : paraL; o << "\n"; lab(q.label);
            for (; si < g->body.size() && g->body[si].para == (int)i; si++) { try { string l = newL(); sentL = l; size_t before = o.str().size(); (void)before; body(g->body[si].b); lab(l); } catch (const CompileError& x) { Parser::report(x); if (++errors >= 15) throw 1; tmpCur = 0; loops.clear(); } } paraEnd(q);
            if (g->declEnd >= 0 && (int)i + 1 == g->declEnd) e("jmp " + endL);
        }
        string b = o.str(), t = tail.str(); i64 frame = 16 + tmpMax + outMax; frame = (frame + 15) / 16 * 16;
        head << "\n;-----------------------------------------------------------------------\n; PROGRAM-ID " << g->name << "\n"; for (size_t i = 0; i < g->params.size(); i++) head << ";   USING " << g->params[i]->name << "\n";
        head << g->label << " PROC FRAME\n    push rbp\n    .pushreg rbp\n    mov rbp, rsp\n    .setframe rbp, 0\n"; if (frame >= 4096) { head << "    mov eax, " << frame << "\n    call SYS_StackProbe\n    sub rsp, rax\n"; use("SYS_StackProbe"); } else head << "    sub rsp, " << frame << "\n"; head << "    .allocstack " << frame << "\n    .endprolog\n    cld\n";
        static const char* reg[] = { "rcx", "rdx", "r8", "r9" }; for (size_t i = 0; i < g->params.size(); i++) { if (i < 4) head << "    mov QWORD PTR " << g->params[i]->label << ", " << reg[i] << "\n"; else head << "    mov rax, QWORD PTR [rbp+" << 48 + 8 * (i - 4) << "]\n    mov QWORD PTR " << g->params[i]->label << ", rax\n"; 
            if (g->params[i]->byValue) { string l = g->params[i]->label; if (i < 4) head << "    mov QWORD PTR " << l << "$V, " << reg[i] << "\n"; else head << "    mov QWORD PTR " << l << "$V, rax\n"; head << "    lea rax, " << l << "$V             ; BY VALUE\n    mov QWORD PTR " << l << ", rax\n"; } }
        use("RV_PerfPtr"); head << "    mov rax, RV_PerfPtr             ; restored when the program returns\n    mov QWORD PTR [rbp-8], rax\n"; o.str(""); startUp(g); head << o.str();
        head << b; head << "\n" << endL << ":\n    mov rax, QWORD PTR [rbp-8]\n    mov RV_PerfPtr, rax\n    lea rsp, [rbp]\n    pop rbp\n    ret\n" << t << g->label << " ENDP\n"; return head.str();
    }
    bool restart(Prog* g) const { (void)g; for (Prog* q : gProgs) { if (q->initial) return true; } return hasCancel; }
public:
    bool hasCancel = false; int errors = 0;
private:
    void startUp(Prog* g) {                               // fill large tables once; put WORKING-STORAGE back after CANCEL or for INITIAL programs
        vector<std::pair<string, Item*>> big; std::ostringstream x; string on = "BYTE PTR " + g->label + "$ON"; std::function<void(Item*)> walk = [&](Item* i) { if (i->redef) return; for (Item* k : i->kids) walk(k); if (i->occurs > 1 && !tableInline(i)) big.push_back({ i->root->label, i }); };
        for (Item* i : g->top) if (!i->linkage && !i->isIndex && (!i->external || firstExternal(i))) walk(i); bool re = restart(g) && !g->main; if (big.empty() && !re) return; string go = newL(), first = newL();
        e("cmp " + on + ", 1"); e((g->initial ? "je " : "je ") + (g->initial ? first + "$R" : go)); if (re) { e("cmp " + on + ", 2"); e("jne " + first); lab(first + "$R"); e("lea rsi, " + g->label + "$SAVE"); e("lea rdi, " + g->label + "$WS"); e("lea rcx, " + g->label + "$WSE"); e("sub rcx, rdi"); e("rep movsb"); e("mov " + on + ", 1"); e("jmp " + go); }
        lab(first); e("mov " + on + ", 1"); for (auto& q : big) { Item* i = q.second; e("lea rcx, " + q.first + plus(i->off + i->size)); imm("rdx", i->size * (i->occurs - 1)); e("lea r8, " + q.first + plus(i->off)); imm("r9", i->size); use("CB_FillAll"); e("call CB_FillAll"); }
        if (re) { e("lea rsi, " + g->label + "$WS"); e("lea rdi, " + g->label + "$SAVE"); e("lea rcx, " + g->label + "$WSE"); e("sub rcx, rsi"); e("rep movsb"); needSave.insert(g); } lab(go);
    }
    std::set<Prog*> needSave;
    static bool tableInline(const Item* i) { return i->total() <= 64; }

    // ---- data
    string initial(const Item* i) const {                 // starting bytes of an elementary item
        string b; const Lit& l = i->value; if (!i->hasValue) { Lit z; z.fig = 1; if (i->numeric()) { if (!encode(i, z, b)) b = string((size_t)i->size, '\0'); return b; } return string((size_t)i->size, ' '); }
        if (i->numeric()) { if (!l.isNum && l.fig != 1) fail(i->at, "the VALUE of a numeric item must be a number"); if (encode(i, l, b)) return b; double v = l.fig ? 0 : strtod(l.s.c_str(), nullptr); for (int k = 0; k < l.scale; k++) v /= 10; if (l.neg) v = -v; if (l.scale) { string d = l.s; while ((int)d.size() <= l.scale) d = "0" + d; d.insert(d.size() - (size_t)l.scale, "."); v = strtod(d.c_str(), nullptr); if (l.neg) v = -v; } char c[8]; if (i->kind == 4) { float f = (float)v; memcpy(c, &f, 4); } else memcpy(c, &v, 8); return string(c, (size_t)i->size); }
        if (l.fig || l.all) return figText(l, (size_t)i->size); if (l.isNum) { string d = l.s; d.resize((size_t)i->size, ' '); return d; } if ((i64)l.s.size() > i->size) fail(i->at, "the VALUE has " + num((i64)l.s.size()) + " characters, but the item holds " + num(i->size)); string d = l.s; d.resize((size_t)i->size, ' '); return d;
    }
    void dataItem(std::ostream& f, const Item* i, int depth) {
        if (i->redef) return; string nm = i->name.empty() ? "FILLER" : i->name;
        if (i->hasValue && !i->kids.empty()) { f << "    BYTE " << bytesText(i->value.fig || i->value.all ? figText(i->value, (size_t)i->size) : [&] { string d = i->value.s; d.resize((size_t)i->size, ' '); return d; }()) << "    ; " << nm << "\n"; }
        else if (!i->kids.empty()) { f << "                                        ; " << string((size_t)depth * 2, ' ') << nm << "\n"; i64 at = i->off; for (const Item* k : i->kids) { if (k->redef) { i64 end = k->off + k->total(); (void)end; continue; } dataItem(f, k, depth + 1); at = k->off + k->total(); } if (at < i->off + i->size) f << "    BYTE " << i->off + i->size - at << " DUP(0)\n"; }
        else { string b = bytesText(initial(i)); f << "    BYTE " << b << string(b.size() < 26 && b.find('\n') == string::npos ? 27 - b.size() : 1, ' ') << "; " << string((size_t)depth * 2, ' ') << nm << (i->pic.empty() ? "" : "  PIC " + i->pic) << "\n"; }
        if (i->occurs > 1) { if (tableInline(i)) for (int k = 1; k < i->occurs; k++) { Item c = *i; c.occurs = 0; c.name = nm + "(" + num(k + 1) + ")"; dataItem(f, &c, depth); } else f << "    BYTE " << i->size * (i->occurs - 1) << " DUP(0)    ; " << nm << " 2 to " << i->occurs << "\n"; }
    }
    std::map<string, const Item*> externals;
    bool firstExternal(const Item* i) {                   // EXTERNAL items of the same name are one item; the first description reserves the space
        const Item*& q = externals[i->label]; if (!q) q = i; if (i->total() > q->total()) fail(i->at, i->name + " is EXTERNAL and longer here than in " + q->prog->name); return q == i;
    }
    void record(std::ostream& f, const Item* i) { std::ostringstream d; dataItem(d, i, 0); string s = d.str(); size_t b = s.find("\n    BYTE "); if (s.compare(0, 9, "    BYTE ") == 0) b = 0; else b++; f << s.substr(0, b) << i->label << s.substr(b + 3); }
    void data(std::ostream& f, Prog* g) {
        f << "\n; ---- data of " << g->name << " ----\n"; f << g->label << "$ON BYTE 0\n"; bool sv = needSave.count(g) > 0; if (sv) f << g->label << "$WS BYTE 0\n";
        i64 save = 1; for (Item* i : g->top) { if (i->linkage) { continue; } if (i->redef || i->file || i->external) continue; record(f, i); save += i->total(); }
        for (const Para& q : g->paras) if (q.altered) { f << q.label << "$A QWORD 0    ; where ALTER sends the GO TO of " << q.name << "\n"; save += 8; }
        if (sv) f << g->label << "$WSE BYTE 0\n" << g->label << "$SAVE BYTE " << save << " DUP(0)\n";
        for (Item* i : g->top) if (i->external && !i->redef && !i->file && firstExternal(i)) record(f, i);
        for (Item* i : g->top) if (i->linkage && !i->redef) { f << i->label << " QWORD 0    ; address of " << i->name << "\n"; if (i->byValue) f << i->label << "$V QWORD 0\n"; }
        for (FileD* q : g->files) {
            f << "; file " << q->name << "\n" << q->recs[0]->label << " BYTE " << std::max<i64>(1, q->recLen) << " DUP(32)\n"; for (size_t i = 1; i < q->recs.size(); i++) q->recs[i]->label = q->recs[0]->label; if (q->sd) continue;
            string nm, len; if (q->assignIt) { nm = q->assignIt->linkage ? "0" : q->assignIt->root->label; nm += q->assignIt->linkage ? "" : plus(q->assignIt->off); len = num(q->assignIt->size); } else { nm = lit(q->assign); len = num((i64)q->assign.size()); } auto at = [&](Item* i) { return i ? i->root->label + plus(i->off) : string("0"); };
            f << q->label << " DWORD " << q->org << "," << q->recLen << "," << (q->minLen ? q->minLen : q->recs[0]->size) << "," << q->access << "," << q->optional << "," << q->keys.size() << "\n    QWORD " << q->recs[0]->label << "\n    QWORD " << at(q->statusIt) << "\n    QWORD " << nm << "\n    DWORD " << len << "\n    QWORD " << at(q->relIt) << "\n    QWORD " << (q->relIt ? descOf(q->relIt) : "0") << "\n    QWORD " << at(q->varIt) << "\n    QWORD " << (q->varIt ? descOf(q->varIt) : "0") << "\n";
            for (size_t i = 0; i < 8; i++) if (i < q->keys.size()) f << "    DWORD " << q->keys[i].it->off << "," << q->keys[i].it->size << "," << q->keys[i].dup << "\n"; else f << "    DWORD 0,0,0\n"; f << "    BYTE 176 DUP(0)\n";
        }
    }
public:
    void run(std::ostream& f, const string& name) {
        for (Prog* g : gProgs) for (FileD* q : g->files) for (Item* r : q->recs) r->root->label = q->recs[0]->label;
        string code; for (Prog* g : gProgs) code += program(g); if (errors) return;
        std::ostringstream d; for (Prog* g : gProgs) data(d, g); for (Prog* g : gProgs) for (Item* i : g->hidden) d << i->label << " BYTE " << i->size << " DUP(32)    ; screen field" << (i->pic.empty() ? "" : " PIC " + i->pic) << "\n"; if (crtItem) d << "SF_CRT BYTE '0000'\n";
        for (Item* i : temps) d << i->label << " BYTE 19 DUP(0)\n"; for (int i = 1; i <= counters; i++) d << "N_" << i << " QWORD 0    ; PERFORM ... TIMES\n";
        if (!lineFiles.empty()) { string t; for (const SrcFile* q : lineFiles) t += (t.empty() ? "QWORD " : ",") + lit(nameOf(q->name) + string(1, '\0')); tables.push_back({ "SRCNAMES", t }); use("RV_SrcNames"); }
        use("SYS__Init"); use("CB_Init"); use("CB_Stop"); string cur1 = gCur != '$' ? "    mov BYTE PTR RV_CurSym, " + num((unsigned char)gCur) + "\n" : "", cma = Lexer::comma ? "    mov BYTE PTR RV_DecPt, ','\n" : ""; if (!cur1.empty()) use("RV_CurSym"); if (!cma.empty()) use("RV_DecPt");
        std::map<string, string> pr, dt; for (const RtEntry* q = kRtProcs; q->name; q++) pr[q->name] = pr[q->name] + q->text; for (const RtEntry* q = kRtData; q->name; q++) dt[q->name] = q->text;
        std::set<string> ext; string lib, rd; vector<string> todo(rt.begin(), rt.end()); std::set<string> seen(rt.begin(), rt.end());
        auto scan = [&](const string& t) { size_t i = 0; while (i < t.size()) { char c = t[i]; if (c == ';') { while (i < t.size() && t[i] != '\n') i++; continue; } if (c == '\'') { i++; while (i < t.size() && t[i] != '\'') i++; i++; continue; } if (!(isalpha((unsigned char)c) || c == '_')) { i++; continue; } size_t j = i; while (j < t.size() && (isalnum((unsigned char)t[j]) || t[j] == '_' || t[j] == '$')) j++; string w = t.substr(i, j - i); i = j; if ((pr.count(w) || dt.count(w)) && seen.insert(w).second) todo.push_back(w); } };
        scan(code); while (!todo.empty()) { string w = todo.back(); todo.pop_back(); if (pr.count(w)) { lib += pr[w]; scan(pr[w]); } else if (dt.count(w)) { const string& t = dt[w]; if (t.compare(0, 6, "EXTERN") == 0) ext.insert(t); else { rd += t; scan(t); } } else { std::cerr << "internal error: run-time routine " << w << " is missing\n"; exit(3); } }
        f << "; " << name << " - compiled by COB64 (COBOL 64-bit Compiler)\n;\n;   ml64 /c " << name << "\n;   link /subsystem:console /entry:Start <name>.obj kernel32.lib\n\n"; for (const string& x : ext) f << x;
        f << "\n.data\n" << d.str() << "\n; ---- literals, pictures and field descriptions ----\n"; for (auto& q : litOut) f << q.first << " BYTE " << bytesText(q.second) << "\n"; f << ";     kind (1 DISPLAY 2 binary 3 packed 6 edited ...), flags, digits, decimals; size; picture\n"; for (auto& q : descOut) f << q.first << " " << q.second << "\n"; for (auto& q : tables) f << q.first << " " << q.second << "\n";
        string rb, ri; { std::istringstream is(rd); string l; bool bss = false; while (std::getline(is, l)) { if (l[0] != ' ') bss = l.find("(?)") != string::npos || (l.size() > 2 && l.substr(l.size() - 2) == " ?"); (bss ? rb : ri) += l + "\n"; } }
        f << "\n; ---- run-time data ----\n" << ri << "\n.data?\n" << rb << "\n.code\n" << code;
        f << "\n;-----------------------------------------------------------------------\n; start of the .EXE\nStart PROC FRAME\n    push rbp\n    .pushreg rbp\n    mov rbp, rsp\n    .setframe rbp, 0\n    sub rsp, 32\n    .allocstack 32\n    .endprolog\n    call SYS__Init\n    call CB_Init\n" << cur1 << cma << (lineFiles.empty() ? "" : "    lea rax, SRCNAMES\n    mov RV_SrcNames, rax\n") << "    call " << gProgs[0]->label << "\n    call CB_Stop\n    int 3\nStart ENDP\n";
        f << "\n;=======================================================================\n; COB64 run-time library (only the routines this program uses)\n;=======================================================================\n" << lib << "\nEND\n";
    }
};

// ------------------------------------------------------------------ driver --
static bool runTool(const string& cmd) { std::cout << std::flush; return std::system(cmd.c_str()) == 0; }

int main(int argc, char** argv) {
    string in;
    for (int i = 1; i < argc; i++) {
        string a = argv[i];
        if (a.size() > 1 && (a[0] == '-' || (a[0] == '/' && a.find('/', 1) == string::npos))) {
            string u = upper(a.substr(1));
            if (u == "S") opt.keepAsm = true; else if (u == "A") opt.asmOnly = true; else if (u == "K") opt.keep = true; else if (u == "R") opt.run = true; else if (u == "FREE") opt.format = 2; else if (u == "FIXED") opt.format = 1; else if (u == "N") opt.checks = false;
            else if (u[0] == 'I' && u.size() > 1) { string d = a.substr(2); if (d.back() != '/' && d.back() != '\\') d += '/'; opt.dirs.push_back(d); }
            else { std::cerr << "Unknown option " << a << "\n"; return 2; }
        }
        else in = a;
    }
    std::cout << "COB64 1.4  COBOL 64-bit Compiler\n";
    if (in.empty()) {
        std::cout << "Syntax: COB64 [options] filename[.CBL]\n  -S       Keep the .ASM file (it is deleted once the .EXE is made)\n  -A       Write the .ASM file only, no .EXE\n  -R       Run the program after compiling\n  -K       Keep the .OBJ file\n  -free    Free-format source (found automatically if not given)\n  -fixed   Fixed-format source, columns 8 to 72\n"
            "  -Idir    Look for COPY files and called programs in dir as well\n  -N       No run-time checks on subscripts and reference modification\n"; return 2;
    }
    SrcFile* f = nullptr; bool hasExt = nameOf(in).find('.') != string::npos; for (const char* x : { "", ".cbl", ".CBL", ".cob", ".COB" }) { if (!f && (hasExt ? !*x : *x)) { f = loadFile(in + x); if (f) in += x; } }
    if (!f) { std::cerr << "File not found: " << in << "\n"; return 1; } string base = in.substr(0, in.find_last_of('.'));
    Parser ps; std::ostringstream text; string outName = nameOf(base) + ".asm";
    try {
        ps.parseFile(f); if (ps.errors) return 1; if (gProgs.empty()) { std::cerr << in << ": there is no PROGRAM-ID in this file\n"; return 1; }
        for (size_t i = 0; i < ps.callNames.size(); i++) {   // CALL "SUB" also finds SUB.CBL next to the program
            string n = ps.callNames[i].first; bool have = false; for (Prog* q : gProgs) if (q->name == n) have = true; if (have || n.find_first_of("$\\/") != string::npos) continue; SrcFile* s = findFile(n, in, { ".CBL", ".cbl", ".COB", ".cob" }); if (s) { ps.parseFile(s); if (ps.errors) return 1; }
        }
        CodeGen cg(f); for (const string& l : f->lines) if (upper(l).find("CANCEL") != string::npos) cg.hasCancel = true; cg.run(text, outName); if (cg.errors) return 1;
    }
    catch (const CompileError& x) { Parser::report(x); return 1; }
    catch (int) { std::cerr << "Too many errors\n"; return 1; }
    { std::ofstream out(base + ".asm", std::ios::binary); if (!out) { std::cerr << "Cannot write " << base << ".asm\n"; return 1; } string t = text.str(), c; c.reserve(t.size() + t.size() / 20); for (char q : t) { if (q == '\n') c += '\r'; c += q; } out << c; }
    std::cout << gLines << " lines -> " << base << (opt.asmOnly || opt.keepAsm ? ".asm\n" : ".exe\n"); if (opt.asmOnly) return 0;
#ifdef _WIN32
    if (!runTool("ml64 /nologo /c /Fo\"" + base + ".obj\" \"" + base + ".asm\"")) { std::cerr << "\nThe assembly step failed. If ml64 was not found, run COB64 from the\n\"x64 Native Tools Command Prompt for VS\".\n"; return 1; }
    if (!runTool("link /nologo /subsystem:console /entry:Start /stack:8388608 /out:\"" + base + ".exe\" \"" + base + ".obj\" kernel32.lib")) { std::cerr << "\nThe link step failed.\n"; return 1; }
    if (!opt.keep) std::remove((base + ".obj").c_str()); if (opt.keepAsm) std::cout << base << ".exe\n"; else std::remove((base + ".asm").c_str());   // kept when ml64 or link fails, to look at
    if (opt.run) { std::cout << std::flush; string q = base + ".exe"; for (char& c : q) if (c == '/') c = '\\'; return std::system(("\"" + q + "\"").c_str()); }
#else
    (void)runTool; std::cout << "(not Windows: stopping after the .asm file)\n";
#endif
    return 0;
}

// ======================================================================
//  Run-time library: COBRT.PAS compiled with TPC64
// ======================================================================
const RtEntry kRtProcs[] = {
{ "CB_Init", R"~~(
CB_Init PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movzx eax, BYTE PTR RV_InitDone
    test al, al
    jz L6
    jmp L5
L6:
    mov BYTE PTR RV_InitDone, 1
    mov BYTE PTR RV_CurSym, 36
    mov BYTE PTR RV_DecPt, 46
    mov QWORD PTR RV_P10, 1
    mov eax, 1
    mov DWORD PTR [rbp-4], eax
L7:
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_P10
    lea rax, [rcx+rax*8]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    lea rcx, RV_P10
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    imul rax, rax, 10
    mov rdx, QWORD PTR [rbp-16]
    mov QWORD PTR [rdx], rax
L8:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 18
    je L9
    inc DWORD PTR [rbp-4]
    jmp L7
L9:
    lea rax, RV_PerfStack
    add rax, 16
    mov QWORD PTR RV_PerfPtr, rax
    call SYS_Randomize
L5:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Init ENDP
)~~" },
{ "CB_Stop", R"~~(
CB_Stop PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    movsxd rcx, DWORD PTR RV_ReturnCode
    call SYS_Halt_
L10:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Stop ENDP
)~~" },
{ "RT_At", R"~~(
RT_At PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    mov QWORD PTR [rbp-8], rax
L18:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
RT_At ENDP
)~~" },
{ "RT_Say", R"~~(
RT_Say PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR RV_Capt
    test rax, rax
    jne L20
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+1]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-16]
    lea rcx, SYS_Output
    call SYS__PutBuf
    jmp L21
L20:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-16], rax
    mov eax, 1
    cmp rax, QWORD PTR [rbp-16]
    jg L24
    mov DWORD PTR [rbp-4], eax
L22:
    mov rax, QWORD PTR RV_Capt
    movsxd rcx, DWORD PTR RV_CaptN
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
    inc DWORD PTR RV_CaptN
L23:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L24
    inc DWORD PTR [rbp-4]
    jmp L22
L24:
L21:
L19:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Say ENDP
)~~" },
{ "CB_Alloc", R"~~(
CB_Alloc PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    cmp rax, 1
    jge L26
    mov QWORD PTR [rbp+16], 1
L26:
    ldmxcsr DWORD PTR SYS__MxOff
    call GetProcessHeap
    ldmxcsr DWORD PTR SYS__MxOn
    mov rcx, rax
    mov r8, QWORD PTR [rbp+16]
    mov edx, 8
    ldmxcsr DWORD PTR SYS__MxOff
    call HeapAlloc
    ldmxcsr DWORD PTR SYS__MxOn
    mov QWORD PTR [rbp-8], rax
L25:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_Alloc ENDP
)~~" },
{ "CB_Free", R"~~(
CB_Free PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    test rax, rax
    je L28
    ldmxcsr DWORD PTR SYS__MxOff
    call GetProcessHeap
    ldmxcsr DWORD PTR SYS__MxOn
    mov rcx, rax
    mov r8, QWORD PTR [rbp+16]
    xor edx, edx
    ldmxcsr DWORD PTR SYS__MxOff
    call HeapFree
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L28:
L27:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Free ENDP
)~~" },
{ "CB_Fatal", R"~~(
CB_Fatal PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 576
    .allocstack 576
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    lea rcx, SYS_Output
    call SYS__WEnd
    lea rcx, RC_S_5
    call RT_Say
    movsxd rax, DWORD PTR [rbp+32]
    test rax, rax
    jle L30
    lea rax, [rbp-256]
    mov QWORD PTR [rbp-280], rax
    movsxd rax, DWORD PTR [rbp+32]
    and rax, 1048575
    movsxd rax, eax
    mov rdx, rax
    lea rcx, [rbp-536]
    call SYS__FmtInt
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-280]
    call SYS__SAssign
    mov r8d, 255
    lea rdx, RC_S_2
    lea rcx, [rbp-528]
    call SYS__SAssign
    lea rdx, [rbp-256]
    lea rcx, [rbp-528]
    call SYS__SAppend
    lea rax, [rbp-528]
    mov rcx, rax
    call RT_Say
    movsxd rax, DWORD PTR [rbp+32]
    mov eax, eax
    shr rax, 20
    movsxd rax, eax
    test rax, rax
    jle L31
    mov rax, QWORD PTR RV_SrcNames
    test rax, rax
    je L31
    mov rax, QWORD PTR RV_SrcNames
    mov QWORD PTR [rbp-280], rax
    movsxd rax, DWORD PTR [rbp+32]
    mov eax, eax
    shr rax, 20
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-280]
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-264], rax
    lea rcx, RC_S_3
    call RT_Say
    mov DWORD PTR [rbp-268], 0
L32:
    mov rax, QWORD PTR [rbp-264]
    movsxd rcx, DWORD PTR [rbp-268]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    je L33
    inc DWORD PTR [rbp-268]
    jmp L32
L33:
    movsxd r8, DWORD PTR [rbp-268]
    mov rdx, QWORD PTR [rbp-264]
    lea rcx, SYS_Output
    call SYS__PutBuf
L31:
L30:
    lea rcx, RC_S_6
    call RT_Say
    movsxd r8, DWORD PTR [rbp+24]
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, SYS_Output
    call SYS__PutBuf
    lea rcx, SYS_Output
    call SYS__WLn
    mov ecx, 1
    call SYS_Halt_
L29:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Fatal ENDP
)~~" },
{ "RT_Fatal", R"~~(
RT_Fatal PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+1]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp-8]
    call CB_Fatal
L34:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Fatal ENDP
)~~" },
{ "CB_Sub", R"~~(
CB_Sub PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 816
    .allocstack 816
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    mov rcx, QWORD PTR [rbp+24]
    cmp rax, rcx
    jl L36
    mov rax, QWORD PTR [rbp+16]
    mov rcx, QWORD PTR [rbp+32]
    cmp rax, rcx
    jg L36
    jmp L35
L36:
    lea rax, [rbp-256]
    mov QWORD PTR [rbp-520], rax
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, [rbp-776]
    call SYS__FmtInt
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-520]
    call SYS__SAssign
    lea rax, [rbp-512]
    mov QWORD PTR [rbp-520], rax
    mov rdx, QWORD PTR [rbp+32]
    lea rcx, [rbp-776]
    call SYS__FmtInt
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-520]
    call SYS__SAssign
    mov r8d, 255
    lea rdx, RC_S_7
    lea rcx, [rbp-768]
    call SYS__SAssign
    lea rdx, [rbp-256]
    lea rcx, [rbp-768]
    call SYS__SAppend
    lea rdx, RC_S_8
    lea rcx, [rbp-768]
    call SYS__SAppend
    lea rdx, [rbp-512]
    lea rcx, [rbp-768]
    call SYS__SAppend
    lea rdx, RC_S_9
    lea rcx, [rbp-768]
    call SYS__SAppend
    lea rax, [rbp-768]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp+40]
    call RT_Fatal
L35:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Sub ENDP
)~~" },
{ "CB_RefChk", R"~~(
CB_RefChk PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 1072
    .allocstack 1072
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    cmp rax, 1
    jl L38
    mov rax, QWORD PTR [rbp+24]
    cmp rax, 1
    jl L38
    mov rax, QWORD PTR [rbp+16]
    mov rcx, QWORD PTR [rbp+24]
    add rax, rcx
    dec rax
    mov rcx, QWORD PTR [rbp+32]
    cmp rax, rcx
    jg L38
    jmp L37
L38:
    lea rax, [rbp-256]
    mov QWORD PTR [rbp-776], rax
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, [rbp-1032]
    call SYS__FmtInt
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-776]
    call SYS__SAssign
    lea rax, [rbp-512]
    mov QWORD PTR [rbp-776], rax
    mov rdx, QWORD PTR [rbp+24]
    lea rcx, [rbp-1032]
    call SYS__FmtInt
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-776]
    call SYS__SAssign
    lea rax, [rbp-768]
    mov QWORD PTR [rbp-776], rax
    mov rdx, QWORD PTR [rbp+32]
    lea rcx, [rbp-1032]
    call SYS__FmtInt
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-776]
    call SYS__SAssign
    mov r8d, 255
    lea rdx, RC_S_10
    lea rcx, [rbp-1024]
    call SYS__SAssign
    lea rdx, [rbp-256]
    lea rcx, [rbp-1024]
    call SYS__SAppend
    lea rdx, RC_S_11
    lea rcx, [rbp-1024]
    call SYS__SAppend
    lea rdx, [rbp-512]
    lea rcx, [rbp-1024]
    call SYS__SAppend
    lea rdx, RC_S_12
    lea rcx, [rbp-1024]
    call SYS__SAppend
    lea rdx, [rbp-768]
    lea rcx, [rbp-1024]
    call SYS__SAppend
    lea rdx, RC_S_13
    lea rcx, [rbp-1024]
    call SYS__SAppend
    lea rax, [rbp-1024]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp+40]
    call RT_Fatal
L37:
    lea rsp, [rbp]
    pop rbp
    ret
CB_RefChk ENDP
)~~" },
{ "CB_PerfOver", R"~~(
CB_PerfOver PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    lea rax, RV_PerfStack
    mov rcx, rax
    mov rax, QWORD PTR RV_PerfPtr
    sub rax, rcx
    mov ecx, 8
    cqo
    idiv rcx
    movsxd rax, eax
    sub rax, 2
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov DWORD PTR [rbp-4], 2
L40:
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp-8]
    cmp rax, rcx
    jge L41
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_PerfStack
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_PerfStack
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jne L42
    movsxd rax, DWORD PTR [rbp-4]
    inc rax
    movsxd rax, eax
    lea rcx, RV_PerfStack
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-8]
    inc rax
    movsxd rax, eax
    lea rcx, RV_PerfStack
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jne L42
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_PerfStack
    lea rax, [rcx+rax*8]
    add rax, 16
    mov QWORD PTR RV_PerfPtr, rax
    jmp L39
L42:
    movsxd rax, DWORD PTR [rbp-4]
    add rax, 2
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    jmp L40
L41:
    movsxd rdx, DWORD PTR [rbp+16]
    lea rcx, RC_S_14
    call RT_Fatal
L39:
    lea rsp, [rbp]
    pop rbp
    ret
CB_PerfOver ENDP
)~~" },
{ "RT_DNorm", R"~~(
RT_DNorm PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
L44:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jle L45
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-8]
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    jne L45
    mov rax, QWORD PTR [rbp+16]
    dec DWORD PTR [rax+5]
    jmp L44
L45:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L46
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax], 0
L46:
L43:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DNorm ENDP
)~~" },
{ "RT_DSet", R"~~(
RT_DSet PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+24]
    test rax, rax
    setl al
    movzx eax, al
    mov rdx, QWORD PTR [rbp-16]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+1]
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+5], 0
L48:
    mov rax, QWORD PTR [rbp+24]
    test rax, rax
    je L49
    mov rax, QWORD PTR [rbp+24]
    mov ecx, 1000000000
    cqo
    idiv rcx
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax*4]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-8]
    imul rax, rax, 1000000000
    mov rcx, rax
    mov rax, QWORD PTR [rbp+24]
    sub rax, rcx
    mov rcx, rax
    neg rcx
    cmovns rax, rcx
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    inc DWORD PTR [rax+5]
    mov rax, QWORD PTR [rbp-8]
    mov QWORD PTR [rbp+24], rax
    jmp L48
L49:
L47:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DSet ENDP
)~~" },
{ "RT_DMulSmall", R"~~(
RT_DMulSmall PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp-16], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L53
    mov DWORD PTR [rbp-4], eax
L51:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rax, rcx
    mov rcx, QWORD PTR [rbp-16]
    add rax, rcx
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-24]
    mov ecx, 1000000000
    cqo
    idiv rcx
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-16]
    imul rax, rax, 1000000000
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    sub rax, rcx
    mov rdx, QWORD PTR [rbp-40]
    mov DWORD PTR [rdx], eax
L52:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-32]
    je L53
    inc DWORD PTR [rbp-4]
    jmp L51
L53:
    mov rax, QWORD PTR [rbp-16]
    test rax, rax
    je L54
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    cmp rax, 15
    jg L54
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax*4]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    inc DWORD PTR [rax+5]
L54:
L50:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DMulSmall ENDP
)~~" },
{ "RT_DDivSmall", R"~~(
RT_DDivSmall PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp-16], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    cmp rax, 0
    jl L58
    mov DWORD PTR [rbp-8], eax
L56:
    mov rax, QWORD PTR [rbp-16]
    imul rax, rax, 1000000000
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    add rax, rcx
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp+24]
    test rcx, rcx
    jz E59
    cqo
    idiv rcx
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*4+9]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-32]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-32]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rax, rcx
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    sub rax, rcx
    mov QWORD PTR [rbp-16], rax
L57:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 0
    je L58
    dec DWORD PTR [rbp-8]
    jmp L56
L58:
L60:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jle L61
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-40]
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    jne L61
    mov rax, QWORD PTR [rbp+16]
    dec DWORD PTR [rax+5]
    jmp L60
L61:
    mov rax, QWORD PTR [rbp-16]
    mov DWORD PTR [rbp-4], eax
L55:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
E59:
    mov ecx, 200
    mov edx, 173
    call SYS__RunErr
    int 3
RT_DDivSmall ENDP
)~~" },
{ "RT_DDigits", R"~~(
RT_DDigits PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L63
    mov DWORD PTR [rbp-4], 0
    jmp L62
L63:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    imul rax, rax, 9
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov DWORD PTR [rbp-12], eax
L64:
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    jle L65
    inc DWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rbp-12]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    jmp L64
L65:
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rbp-4], eax
L62:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_DDigits ENDP
)~~" },
{ "RT_DUp", R"~~(
RT_DUp PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+1]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L67
    jmp L66
L67:
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 9
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    test rax, rax
    jle L68
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 9
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    lea rcx, RV_P10
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_DMulSmall
L68:
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 9
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jle L69
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    cmp rax, 16
    jle L70
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, rax
    mov eax, 16
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L70:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    cmp rax, 0
    jl L73
    mov DWORD PTR [rbp-8], eax
L71:
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax*4]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
L72:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 0
    je L73
    dec DWORD PTR [rbp-8]
    jmp L71
L73:
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L76
    mov DWORD PTR [rbp-8], eax
L74:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*4+9]
    mov DWORD PTR [rax], 0
L75:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-16]
    je L76
    inc DWORD PTR [rbp-8]
    jmp L74
L76:
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+5]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
L69:
L66:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DUp ENDP
)~~" },
{ "RT_DDown", R"~~(
RT_DDown PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+1]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    movsxd rcx, DWORD PTR [rbp+24]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov DWORD PTR [rbp-4], 0
    movsxd rax, DWORD PTR [rbp+24]
    test rax, rax
    jle L79
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L78
L79:
    jmp L77
L78:
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call RT_DDigits
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jle L80
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+5], 0
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax], 0
    jmp L77
L80:
    dec DWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 9
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    jle L81
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    jg L84
    mov DWORD PTR [rbp-12], eax
L82:
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-8]
    sub rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax*4]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-40]
    mov DWORD PTR [rdx], eax
L83:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-24]
    je L84
    inc DWORD PTR [rbp-12]
    jmp L82
L84:
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+5]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    movsxd rcx, DWORD PTR [rbp-8]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
L81:
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 9
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    test rax, rax
    jle L85
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 9
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    lea rcx, RV_P10
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-24]
    call RT_DDivSmall
    mov DWORD PTR [rbp-16], eax
L85:
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    mov edx, 10
    call RT_DDivSmall
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L86
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax], 0
L86:
L77:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_DDown ENDP
)~~" },
{ "RT_DTrim", R"~~(
RT_DTrim PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call RT_DDigits
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    jle L88
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-9], al
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+24]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-24]
    call RT_DDown
    mov DWORD PTR [rbp-8], eax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    movzx eax, BYTE PTR [rbp-9]
    test al, al
    jz L89
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jle L89
    mov eax, 1
    jmp L90
L89:
    xor eax, eax
L90:
    mov rdx, QWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
L88:
L87:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DTrim ENDP
)~~" },
{ "RT_DCmpAbs", R"~~(
RT_DCmpAbs PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov DWORD PTR [rbp-4], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    je L92
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jle L93
    mov DWORD PTR [rbp-4], 1
    jmp L94
L93:
    mov DWORD PTR [rbp-4], -1
L94:
    jmp L91
L92:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    cmp rax, 0
    jl L97
    mov DWORD PTR [rbp-8], eax
L95:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    je L98
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jle L99
    mov DWORD PTR [rbp-4], 1
    jmp L100
L99:
    mov DWORD PTR [rbp-4], -1
L100:
    jmp L91
L98:
L96:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 0
    je L97
    dec DWORD PTR [rbp-8]
    jmp L95
L97:
L91:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_DCmpAbs ENDP
)~~" },
{ "RT_DAlign", R"~~(
RT_DAlign PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+1]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-8]
    cmp rax, rcx
    jge L102
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-8]
    call RT_DUp
    jmp L103
L102:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-8]
    cmp rax, rcx
    jge L104
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+1]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-8]
    call RT_DUp
L104:
L103:
L101:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DAlign ENDP
)~~" },
{ "RT_DAdd", R"~~(
RT_DAdd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    mov edx, 72
    call RT_DTrim
    mov rax, QWORD PTR [rbp+24]
    mov rcx, rax
    mov edx, 72
    call RT_DTrim
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+24]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-24]
    call RT_DAlign
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jne L106
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    movsxd rcx, DWORD PTR [rbp-16]
    cmp rax, rcx
    jle L107
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    mov DWORD PTR [rbp-16], eax
L107:
    mov DWORD PTR [rbp-12], 0
    movsxd rax, DWORD PTR [rbp-16]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L110
    mov DWORD PTR [rbp-4], eax
L108:
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-8], eax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, rcx
    jge L111
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
L111:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, rcx
    jge L112
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
L112:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 1000000000
    jl L113
    movsxd rax, DWORD PTR [rbp-8]
    sub rax, 1000000000
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov DWORD PTR [rbp-12], 1
    jmp L114
L113:
    mov DWORD PTR [rbp-12], 0
L114:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
L109:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-24]
    je L110
    inc DWORD PTR [rbp-4]
    jmp L108
L110:
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+5]
    movsxd rax, DWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    jle L115
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*4+9]
    mov DWORD PTR [rax], 1
    mov rax, QWORD PTR [rbp+16]
    inc DWORD PTR [rax+5]
L115:
    jmp L116
L106:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+24]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-24]
    call RT_DCmpAbs
    test rax, rax
    jl L117
    mov DWORD PTR [rbp-12], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L120
    mov DWORD PTR [rbp-4], eax
L118:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    movsxd rcx, DWORD PTR [rbp-12]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, rcx
    jge L121
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
L121:
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    jge L122
    movsxd rax, DWORD PTR [rbp-8]
    add rax, 1000000000
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov DWORD PTR [rbp-12], 1
    jmp L123
L122:
    mov DWORD PTR [rbp-12], 0
L123:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
L119:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-24]
    je L120
    inc DWORD PTR [rbp-4]
    jmp L118
L120:
    jmp L124
L117:
    mov DWORD PTR [rbp-12], 0
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L127
    mov DWORD PTR [rbp-4], eax
L125:
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    movsxd rcx, DWORD PTR [rbp-12]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, rcx
    jge L128
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
L128:
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    jge L129
    movsxd rax, DWORD PTR [rbp-8]
    add rax, 1000000000
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov DWORD PTR [rbp-12], 1
    jmp L130
L129:
    mov DWORD PTR [rbp-12], 0
L130:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
L126:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-24]
    je L127
    inc DWORD PTR [rbp-4]
    jmp L125
L127:
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+5]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
L124:
L116:
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call RT_DNorm
L105:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DAdd ENDP
)~~" },
{ "RT_DMul", R"~~(
RT_DMul PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 176
    .allocstack 176
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    mov edx, 63
    call RT_DTrim
    mov rax, QWORD PTR [rbp+24]
    mov rcx, rax
    mov edx, 63
    call RT_DTrim
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+1]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-112]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-79], eax
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-112]
    cmp rax, rcx
    setne al
    movzx eax, al
    mov BYTE PTR [rbp-80], al
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-112]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-75], eax
    xor eax, eax
    mov DWORD PTR [rbp-84], eax
L132:
    movsxd rax, DWORD PTR [rbp-84]
    lea rax, [rbp+rax*4-71]
    mov DWORD PTR [rax], 0
L133:
    movsxd rax, DWORD PTR [rbp-84]
    cmp rax, 15
    je L134
    inc DWORD PTR [rbp-84]
    jmp L132
L134:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-112], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-112]
    jg L137
    mov DWORD PTR [rbp-84], eax
L135:
    mov QWORD PTR [rbp-96], 0
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-120], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-120]
    jg L140
    mov DWORD PTR [rbp-88], eax
L138:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-84]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-88]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-128]
    imul rax, rcx
    mov QWORD PTR [rbp-136], rax
    movsxd rax, DWORD PTR [rbp-84]
    movsxd rcx, DWORD PTR [rbp-88]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-71]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-136]
    add rax, rcx
    mov rcx, QWORD PTR [rbp-96]
    add rax, rcx
    mov QWORD PTR [rbp-104], rax
    mov rax, QWORD PTR [rbp-104]
    mov ecx, 1000000000
    cqo
    idiv rcx
    mov QWORD PTR [rbp-96], rax
    movsxd rax, DWORD PTR [rbp-84]
    movsxd rcx, DWORD PTR [rbp-88]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-71]
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp-96]
    imul rax, rax, 1000000000
    mov rcx, rax
    mov rax, QWORD PTR [rbp-104]
    sub rax, rcx
    mov rdx, QWORD PTR [rbp-128]
    mov DWORD PTR [rdx], eax
L139:
    movsxd rax, DWORD PTR [rbp-88]
    cmp rax, QWORD PTR [rbp-120]
    je L140
    inc DWORD PTR [rbp-88]
    jmp L138
L140:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-84]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-88], eax
    mov rax, QWORD PTR [rbp-96]
    test rax, rax
    jle L141
    movsxd rax, DWORD PTR [rbp-88]
    lea rax, [rbp+rax*4-71]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-96]
    mov DWORD PTR [rdx], eax
L141:
L136:
    movsxd rax, DWORD PTR [rbp-84]
    cmp rax, QWORD PTR [rbp-112]
    je L137
    inc DWORD PTR [rbp-84]
    jmp L135
L137:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    je L143
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L142
L143:
    mov DWORD PTR [rbp-75], 0
L142:
    lea rcx, [rbp-80]
    call RT_DNorm
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-112], rax
    mov rdx, QWORD PTR [rbp-112]
    lea rsi, [rbp-80]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
L131:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DMul ENDP
)~~" },
{ "RT_DQuot", R"~~(
RT_DQuot PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 192
    .allocstack 192
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+32]
    mov DWORD PTR [rax+5], 0
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-152], rax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-152]
    cmp rax, rcx
    setne al
    movzx eax, al
    mov rdx, QWORD PTR [rbp-144]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+32]
    mov DWORD PTR [rax+1], 0
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp+24]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-144]
    call RT_DCmpAbs
    test rax, rax
    jge L145
    mov rax, QWORD PTR [rbp+32]
    mov BYTE PTR [rax], 0
    jmp L144
L145:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    cmp rax, 1
    jne L146
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp+16]
    mov rdx, QWORD PTR [rbp-144]
    mov rsi, rax
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-152], rax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-152]
    cmp rax, rcx
    setne al
    movzx eax, al
    mov rdx, QWORD PTR [rbp-144]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+9]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-144]
    call RT_DDivSmall
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+5], 0
    movsxd rax, DWORD PTR [rbp-16]
    test rax, rax
    jle L147
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+5], 1
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+9]
    movsxd rax, DWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    jmp L148
L147:
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax], 0
L148:
    jmp L144
L146:
    mov rax, QWORD PTR [rbp+24]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-144]
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov eax, 1000000000
    test rcx, rcx
    jz E149
    cqo
    idiv rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    lea rax, [rbp+rax*4-136]
    mov DWORD PTR [rax], 0
    mov QWORD PTR [rbp-56], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-144], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-144]
    jg L152
    mov DWORD PTR [rbp-16], eax
L150:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    movsxd rcx, DWORD PTR [rbp-20]
    imul rax, rcx
    mov rcx, QWORD PTR [rbp-56]
    add rax, rcx
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-48]
    mov ecx, 1000000000
    cqo
    idiv rcx
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp-16]
    lea rax, [rbp+rax*4-136]
    mov QWORD PTR [rbp-152], rax
    mov rax, QWORD PTR [rbp-56]
    imul rax, rax, 1000000000
    mov rcx, rax
    mov rax, QWORD PTR [rbp-48]
    sub rax, rcx
    mov rdx, QWORD PTR [rbp-152]
    mov DWORD PTR [rdx], eax
L151:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-144]
    je L152
    inc DWORD PTR [rbp-16]
    jmp L150
L152:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    lea rax, [rbp+rax*4-136]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-56]
    mov DWORD PTR [rdx], eax
    mov QWORD PTR [rbp-56], 0
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-144], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-144]
    jg L155
    mov DWORD PTR [rbp-16], eax
L153:
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    movsxd rcx, DWORD PTR [rbp-20]
    imul rax, rcx
    mov rcx, QWORD PTR [rbp-56]
    add rax, rcx
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-48]
    mov ecx, 1000000000
    cqo
    idiv rcx
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*4+9]
    mov QWORD PTR [rbp-152], rax
    mov rax, QWORD PTR [rbp-56]
    imul rax, rax, 1000000000
    mov rcx, rax
    mov rax, QWORD PTR [rbp-48]
    sub rax, rcx
    mov rdx, QWORD PTR [rbp-152]
    mov DWORD PTR [rdx], eax
L154:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-144]
    je L155
    inc DWORD PTR [rbp-16]
    jmp L153
L155:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 0
    jl L158
    mov DWORD PTR [rbp-12], eax
L156:
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    movsxd rax, DWORD PTR [rax]
    imul rax, rax, 1000000000
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-144]
    add rax, rcx
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp+24]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-144]
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-48]
    test rcx, rcx
    jz E159
    cqo
    idiv rcx
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+24]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-144]
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    imul rax, rcx
    mov rcx, rax
    mov rax, QWORD PTR [rbp-48]
    sub rax, rcx
    mov QWORD PTR [rbp-40], rax
L160:
    mov rax, QWORD PTR [rbp-32]
    cmp rax, 1000000000
    jge L162
    mov rax, QWORD PTR [rbp+24]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-4]
    sub rax, 2
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-144]
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    imul rax, rcx
    mov QWORD PTR [rbp-152], rax
    mov rax, QWORD PTR [rbp-40]
    imul rax, rax, 1000000000
    mov QWORD PTR [rbp-160], rax
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    sub rax, 2
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-160]
    add rax, rcx
    mov rcx, rax
    mov rax, QWORD PTR [rbp-152]
    cmp rax, rcx
    jle L161
L162:
    dec QWORD PTR [rbp-32]
    mov rax, QWORD PTR [rbp+24]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-144]
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    add rax, rcx
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-40]
    cmp rax, 1000000000
    jl L163
    jmp L161
L163:
    jmp L160
L161:
    mov QWORD PTR [rbp-64], 0
    mov QWORD PTR [rbp-56], 0
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-144], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-144]
    jg L166
    mov DWORD PTR [rbp-16], eax
L164:
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    imul rax, rcx
    mov rcx, rax
    mov rax, QWORD PTR [rbp-56]
    add rax, rcx
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-152], rax
    mov rax, QWORD PTR [rbp-56]
    mov ecx, 1000000000
    c)~~" },
{ "RT_DQuot", R"~~(qo
    idiv rcx
    mov rax, rdx
    mov rcx, rax
    mov rax, QWORD PTR [rbp-152]
    sub rax, rcx
    mov rcx, QWORD PTR [rbp-64]
    sub rax, rcx
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-56]
    mov ecx, 1000000000
    cqo
    idiv rcx
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp-48]
    test rax, rax
    jge L167
    mov rax, QWORD PTR [rbp-48]
    add rax, 1000000000
    mov QWORD PTR [rbp-48], rax
    mov QWORD PTR [rbp-64], 1
    jmp L168
L167:
    mov QWORD PTR [rbp-64], 0
L168:
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-48]
    mov DWORD PTR [rdx], eax
L165:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-144]
    je L166
    inc DWORD PTR [rbp-16]
    jmp L164
L166:
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    movsxd rax, DWORD PTR [rax]
    mov rcx, QWORD PTR [rbp-56]
    sub rax, rcx
    mov rcx, QWORD PTR [rbp-64]
    sub rax, rcx
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-48]
    test rax, rax
    jge L169
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp-48]
    add rax, 1000000000
    mov rdx, QWORD PTR [rbp-144]
    mov DWORD PTR [rdx], eax
    dec QWORD PTR [rbp-32]
    mov QWORD PTR [rbp-56], 0
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-144], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-144]
    jg L172
    mov DWORD PTR [rbp-16], eax
L170:
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-152], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-152]
    add rax, rcx
    mov rcx, QWORD PTR [rbp-56]
    add rax, rcx
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-48]
    cmp rax, 1000000000
    jl L173
    mov rax, QWORD PTR [rbp-48]
    sub rax, 1000000000
    mov QWORD PTR [rbp-48], rax
    mov QWORD PTR [rbp-56], 1
    jmp L174
L173:
    mov QWORD PTR [rbp-56], 0
L174:
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-48]
    mov DWORD PTR [rdx], eax
L171:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-144]
    je L172
    inc DWORD PTR [rbp-16]
    jmp L170
L172:
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    movsxd rax, DWORD PTR [rax]
    mov rcx, QWORD PTR [rbp-56]
    add rax, rcx
    mov ecx, 1000000000
    cqo
    idiv rcx
    mov rax, rdx
    mov rdx, QWORD PTR [rbp-144]
    mov DWORD PTR [rdx], eax
    jmp L175
L169:
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax*4-136]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-48]
    mov DWORD PTR [rdx], eax
L175:
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*4+9]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-32]
    mov DWORD PTR [rdx], eax
L157:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 0
    je L158
    dec DWORD PTR [rbp-12]
    jmp L156
L158:
    mov rax, QWORD PTR [rbp+32]
    lea rax, [rax+5]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-8]
    inc rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-144]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+32]
    mov rcx, rax
    call RT_DNorm
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-144], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-144]
    jg L178
    mov DWORD PTR [rbp-16], eax
L176:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*4+9]
    mov QWORD PTR [rbp-152], rax
    movsxd rax, DWORD PTR [rbp-16]
    lea rax, [rbp+rax*4-136]
    movsxd rax, DWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-152]
    mov DWORD PTR [rdx], eax
L177:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-144]
    je L178
    inc DWORD PTR [rbp-16]
    jmp L176
L178:
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+5]
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rdx], eax
L179:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jle L180
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-144]
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    jne L180
    mov rax, QWORD PTR [rbp+16]
    dec DWORD PTR [rax+5]
    jmp L179
L180:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jle L181
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp-20]
    call RT_DDivSmall
    mov DWORD PTR [rbp-16], eax
L181:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L182
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax], 0
L182:
L144:
    lea rsp, [rbp]
    pop rbp
    ret
E149:
    mov ecx, 200
    mov edx, 321
    call SYS__RunErr
    int 3
E159:
    mov ecx, 200
    mov edx, 330
    call SYS__RunErr
    int 3
RT_DQuot ENDP
)~~" },
{ "RT_DToDouble", R"~~(
RT_DToDouble PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 160
    .allocstack 160
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L184
    xorpd xmm0, xmm0
    movsd QWORD PTR [rbp-8], xmm0
    jmp L183
L184:
    mov rax, QWORD PTR [rbp+16]
    mov rsi, rax
    lea rdi, [rbp-104]
    mov ecx, 73
    cld
    rep movsb
    mov edx, 18
    lea rcx, [rbp-104]
    call RT_DTrim
    mov QWORD PTR [rbp-24], 0
    movsxd rax, DWORD PTR [rbp-99]
    dec rax
    movsxd rax, eax
    cmp rax, 0
    jl L187
    mov DWORD PTR [rbp-108], eax
L185:
    mov rax, QWORD PTR [rbp-24]
    imul rax, rax, 1000000000
    mov QWORD PTR [rbp-128], rax
    movsxd rax, DWORD PTR [rbp-108]
    lea rax, [rbp+rax*4-95]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-128]
    add rax, rcx
    mov QWORD PTR [rbp-24], rax
L186:
    movsxd rax, DWORD PTR [rbp-108]
    cmp rax, 0
    je L187
    dec DWORD PTR [rbp-108]
    jmp L185
L187:
    movsxd rax, DWORD PTR [rbp-103]
    neg rax
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 300
    jle L188
    mov DWORD PTR SYS__Line, 374
    mov ecx, 205
    call SYS_RunError
L188:
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp-24]
    call SYS__FromDec
    movsd QWORD PTR [rbp-120], xmm0
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    test al, al
    jz L189
    movsd xmm0, QWORD PTR [rbp-120]
    xorpd xmm1, xmm1
    subsd xmm1, xmm0
    movapd xmm0, xmm1
    movsd QWORD PTR [rbp-120], xmm0
L189:
    movsd xmm0, QWORD PTR [rbp-120]
    movsd QWORD PTR [rbp-8], xmm0
L183:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
RT_DToDouble ENDP
)~~" },
{ "RT_DFromDouble", R"~~(
RT_DFromDouble PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 144
    .allocstack 144
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    movsd QWORD PTR [rbp+24], xmm1
    movsd xmm0, QWORD PTR [rbp+24]
    xorpd xmm1, xmm1
    ucomisd xmm0, xmm1
    setb al
    movzx eax, al
    mov BYTE PTR [rbp-5], al
    movsd xmm0, QWORD PTR [rbp+24]
    movsd QWORD PTR [rbp-112], xmm0
    btr QWORD PTR [rbp-112], 63
    movsd xmm0, QWORD PTR [rbp-112]
    movsd QWORD PTR [rbp+24], xmm0
    movsd xmm0, QWORD PTR [rbp+24]
    xorpd xmm1, xmm1
    ucomisd xmm0, xmm1
    jne L191
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    xor r8d, r8d
    xor edx, edx
    call RT_DSet
    jmp L190
L191:
    movsd xmm0, QWORD PTR [rbp+24]
    call SYS__Log10
    movsd QWORD PTR [rbp-24], xmm0
    movsd xmm0, QWORD PTR [rbp-24]
    cvttsd2si rax, xmm0
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    cvtsi2sd xmm0, rax
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR [rbp-24]
    ucomisd xmm0, xmm1
    jae L192
    dec DWORD PTR [rbp-4]
L192:
    mov eax, 14
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    movsd xmm0, QWORD PTR [rbp+24]
    call SYS__Scale
    mov QWORD PTR [rbp-16], rax
    mov eax, 14
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-16]
    lea rcx, [rbp-104]
    call RT_DSet
    lea rcx, [rbp-104]
    call RT_DToDouble
    movsd xmm1, QWORD PTR [rbp+24]
    ucomisd xmm0, xmm1
    je L193
    mov eax, 16
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    movsd xmm0, QWORD PTR [rbp+24]
    call SYS__Scale
    mov QWORD PTR [rbp-16], rax
    mov eax, 16
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-16]
    lea rcx, [rbp-104]
    call RT_DSet
L193:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-112], rax
    mov rdx, QWORD PTR [rbp-112]
    lea rsi, [rbp-104]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
L194:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    test rax, rax
    jle L195
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jle L195
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+9]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    test rax, rax
    jne L195
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    mov edx, 10
    call RT_DDivSmall
    mov DWORD PTR [rbp-28], eax
    mov rax, QWORD PTR [rbp+16]
    dec DWORD PTR [rax+1]
    jmp L194
L195:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    test rax, rax
    jge L196
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    neg rax
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-112]
    call RT_DUp
L196:
    mov rax, QWORD PTR [rbp+16]
    mov rdx, rax
    movzx eax, BYTE PTR [rbp-5]
    mov BYTE PTR [rdx], al
L190:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DFromDouble ENDP
)~~" },
{ "RT_DigClear", R"~~(
RT_DigClear PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+4]
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+8], 0
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov rcx, rax
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp+24]
    call SYS__Fill
L197:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DigClear ENDP
)~~" },
{ "RT_DigFromInt", R"~~(
RT_DigFromInt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+8]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp+24]
    test rax, rax
    setl al
    movzx eax, al
    mov rdx, QWORD PTR [rbp-48]
    mov BYTE PTR [rdx], al
    mov DWORD PTR [rbp-28], 0
L199:
    mov rax, QWORD PTR [rbp+24]
    mov ecx, 10
    cqo
    idiv rcx
    mov QWORD PTR [rbp-40], rax
    movsxd rax, DWORD PTR [rbp-28]
    lea rax, [rbp+rax-24]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-40]
    imul rax, rax, 10
    mov rcx, rax
    mov rax, QWORD PTR [rbp+24]
    sub rax, rcx
    mov rcx, rax
    neg rcx
    cmovns rax, rcx
    mov rdx, QWORD PTR [rbp-48]
    mov BYTE PTR [rdx], al
    inc DWORD PTR [rbp-28]
    mov rax, QWORD PTR [rbp-40]
    mov QWORD PTR [rbp+24], rax
L200:
    mov rax, QWORD PTR [rbp+24]
    test rax, rax
    jne L199
L201:
    mov rax, QWORD PTR [rbp+16]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-28]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+4]
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR [rdx], eax
    movsxd rax, DWORD PTR [rbp-28]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-48], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-48]
    jg L204
    mov DWORD PTR [rbp-32], eax
L202:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-32]
    lea rax, [rax+rcx+9]
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp-28]
    dec rax
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-32]
    sub rax, rcx
    movsxd rax, eax
    lea rax, [rbp+rax-24]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-56]
    mov BYTE PTR [rdx], al
L203:
    movsxd rax, DWORD PTR [rbp-32]
    cmp rax, QWORD PTR [rbp-48]
    je L204
    inc DWORD PTR [rbp-32]
    jmp L202
L204:
L198:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DigFromInt ENDP
)~~" },
{ "RT_DigFromText", R"~~(
RT_DigFromText PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax], 0
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+4], 0
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+8], 0
    mov BYTE PTR [rbp-6], 0
    movsxd rax, DWORD PTR [rbp+32]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L208
    mov DWORD PTR [rbp-4], eax
L206:
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-5], al
    movzx eax, BYTE PTR [rbp-5]
    cmp rax, 48
    jl L209
    movzx eax, BYTE PTR [rbp-5]
    cmp rax, 57
    jg L209
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 76
    jge L210
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-32], rax
    movzx eax, BYTE PTR [rbp-5]
    sub rax, 48
    movsx rax, ax
    mov rdx, QWORD PTR [rbp-32]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    inc DWORD PTR [rax]
    movzx eax, BYTE PTR [rbp-6]
    test al, al
    jz L211
    mov rax, QWORD PTR [rbp+16]
    inc DWORD PTR [rax+4]
L211:
L210:
    jmp L212
L209:
    movzx eax, BYTE PTR [rbp-5]
    movzx ecx, BYTE PTR RV_DecPt
    cmp rax, rcx
    jne L213
    mov BYTE PTR [rbp-6], 1
    jmp L214
L213:
    movzx eax, BYTE PTR [rbp-5]
    cmp rax, 45
    jne L215
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+8], 1
    jmp L216
L215:
    movzx eax, BYTE PTR [rbp-5]
    cmp rax, 67
    je L218
    movzx eax, BYTE PTR [rbp-5]
    cmp rax, 68
    jne L217
L218:
    movsxd rax, DWORD PTR [rbp+32]
    dec rax
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, rcx
    jge L217
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-4]
    inc rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 82
    je L220
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-4]
    inc rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 66
    jne L219
L220:
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+8], 1
L219:
L217:
L216:
L214:
L212:
L207:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L208
    inc DWORD PTR [rbp-4]
    jmp L206
L208:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    jne L221
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax], 1
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+9], 0
L221:
L205:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DigFromText ENDP
)~~" },
{ "RT_DigFromDec", R"~~(
RT_DigFromDec PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+8]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+4]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+1]
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L223
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax], 1
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+9], 0
    jmp L222
L223:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    imul rax, rax, 9
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    mov rax, QWORD PTR [rbp+16]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L226
    mov DWORD PTR [rbp-4], eax
L224:
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov DWORD PTR [rbp-16], eax
    mov eax, 1
    mov DWORD PTR [rbp-8], eax
L227:
    dec DWORD PTR [rbp-12]
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx+9]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-16]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-32]
    mov BYTE PTR [rdx], al
    movsxd rax, DWORD PTR [rbp-16]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
L228:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 9
    je L229
    inc DWORD PTR [rbp-8]
    jmp L227
L229:
L225:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-24]
    je L226
    inc DWORD PTR [rbp-4]
    jmp L224
L226:
L222:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DigFromDec ENDP
)~~" },
{ "RT_GetBin", R"~~(
RT_GetBin PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 1
    je L232
    cmp rax, 2
    je L233
    cmp rax, 4
    je L234
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-8], rax
    jmp L231
L232:
    movzx eax, BYTE PTR [rbp+32]
    test al, al
    jz L235
    mov rax, QWORD PTR [rbp+16]
    movsx rax, BYTE PTR [rax]
    mov QWORD PTR [rbp-8], rax
    jmp L236
L235:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-8], rax
L236:
    jmp L231
L233:
    movzx eax, BYTE PTR [rbp+32]
    test al, al
    jz L237
    mov rax, QWORD PTR [rbp+16]
    movsx rax, WORD PTR [rax]
    mov QWORD PTR [rbp-8], rax
    jmp L238
L237:
    mov rax, QWORD PTR [rbp+16]
    movsx rax, WORD PTR [rax]
    and rax, 65535
    movsxd rax, eax
    mov QWORD PTR [rbp-8], rax
L238:
    jmp L231
L234:
    movzx eax, BYTE PTR [rbp+32]
    test al, al
    jz L239
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-8], rax
    jmp L240
L239:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    mov rcx, 0FFFFFFFFh
    and rax, rcx
    mov QWORD PTR [rbp-8], rax
L240:
L231:
L230:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
RT_GetBin ENDP
)~~" },
{ "RT_Zone", R"~~(
RT_Zone PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov DWORD PTR [rbp-4], 0
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 48
    jl L242
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 57
    jg L242
    movzx eax, BYTE PTR [rbp+16]
    sub rax, 48
    movsx rax, ax
    mov DWORD PTR [rbp-4], eax
    jmp L243
L242:
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 112
    jl L244
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 121
    jg L244
    movzx eax, BYTE PTR [rbp+16]
    sub rax, 112
    movsx rax, ax
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR [rbp+24]
    mov BYTE PTR [rax], 1
    jmp L245
L244:
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 65
    jl L246
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 73
    jg L246
    movzx eax, BYTE PTR [rbp+16]
    sub rax, 64
    movsx rax, ax
    mov DWORD PTR [rbp-4], eax
    jmp L247
L246:
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 74
    jl L248
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 82
    jg L248
    movzx eax, BYTE PTR [rbp+16]
    sub rax, 73
    movsx rax, ax
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR [rbp+24]
    mov BYTE PTR [rax], 1
    jmp L249
L248:
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 125
    jne L250
    mov rax, QWORD PTR [rbp+24]
    mov BYTE PTR [rax], 1
L250:
L249:
L247:
L245:
L243:
L241:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_Zone ENDP
)~~" },
{ "RT_GetDig", R"~~(
RT_GetDig PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 160
    .allocstack 160
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 1
    je L253
    cmp rax, 2
    je L254
    cmp rax, 3
    je L255
    cmp rax, 4
    je L256
    cmp rax, 5
    je L257
    mov rax, QWORD PTR [rbp+40]
    mov rcx, rax
    movsxd r8, DWORD PTR [rbp+24]
    mov rdx, QWORD PTR [rbp+16]
    call RT_DigFromText
    jmp L252
L253:
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rbp-8], eax
    mov DWORD PTR [rbp-12], 0
    mov rax, QWORD PTR [rbp+40]
    mov BYTE PTR [rax+8], 0
    mov rax, QWORD PTR [rbp+40]
    lea rax, [rax+4]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov rdx, QWORD PTR [rbp-112]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 4
    movsx rax, ax
    test rax, rax
    je L258
    dec DWORD PTR [rbp-8]
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 2
    movsx rax, ax
    test rax, rax
    je L259
    mov rax, QWORD PTR [rbp+40]
    lea rax, [rax+8]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    cmp rax, 45
    sete al
    movzx eax, al
    mov rdx, QWORD PTR [rbp-112]
    mov BYTE PTR [rdx], al
    mov DWORD PTR [rbp-12], 1
    jmp L260
L259:
    mov rax, QWORD PTR [rbp+40]
    lea rax, [rax+8]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 45
    sete al
    movzx eax, al
    mov rdx, QWORD PTR [rbp-112]
    mov BYTE PTR [rdx], al
L260:
    mov BYTE PTR [rbp-97], 0
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-112], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-112]
    jg L263
    mov DWORD PTR [rbp-4], eax
L261:
    mov rax, QWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx+9]
    mov QWORD PTR [rbp-120], rax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-128], rax
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-128]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    lea rdx, [rbp-97]
    call RT_Zone
    mov rdx, QWORD PTR [rbp-120]
    mov BYTE PTR [rdx], al
L262:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-112]
    je L263
    inc DWORD PTR [rbp-4]
    jmp L261
L263:
    jmp L264
L258:
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-112], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-112]
    jg L267
    mov DWORD PTR [rbp-4], eax
L265:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-16], eax
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 48
    jl L268
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 57
    jg L268
    mov rax, QWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx+9]
    mov QWORD PTR [rbp-120], rax
    movsxd rax, DWORD PTR [rbp-16]
    sub rax, 48
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-120]
    mov BYTE PTR [rdx], al
    jmp L269
L268:
    mov rax, QWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx+9]
    mov QWORD PTR [rbp-120], rax
    mov rax, QWORD PTR [rbp+40]
    lea rax, [rax+8]
    mov rdx, rax
    movsxd rcx, DWORD PTR [rbp-16]
    call RT_Zone
    mov rdx, QWORD PTR [rbp-120]
    mov BYTE PTR [rdx], al
L269:
L266:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-112]
    je L267
    inc DWORD PTR [rbp-4]
    jmp L265
L267:
L264:
    mov rax, QWORD PTR [rbp+40]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    jne L270
    mov rax, QWORD PTR [rbp+40]
    mov BYTE PTR [rax+8], 0
L270:
    jmp L252
L254:
    mov rax, QWORD PTR [rbp+40]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax+4]
    mov QWORD PTR [rbp-120], rax
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    setne al
    movzx eax, al
    mov r8, rax
    mov rdx, QWORD PTR [rbp-120]
    mov rcx, QWORD PTR [rbp+16]
    call RT_GetBin
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-128]
    mov rcx, QWORD PTR [rbp-112]
    call RT_DigFromInt
    jmp L252
L255:
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax+4]
    imul rax, rax, 2
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov rax, QWORD PTR [rbp+40]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+40]
    lea rax, [rax+4]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov rdx, QWORD PTR [rbp-112]
    mov DWORD PTR [rdx], eax
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-112], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-112]
    jg L273
    mov DWORD PTR [rbp-4], eax
L271:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-120], rax
    movsxd rax, DWORD PTR [rbp-4]
    mov eax, eax
    shr rax, 1
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-120]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-16], eax
    movsxd rax, DWORD PTR [rbp-4]
    and eax, 1
    test al, al
    jz L274
    movsxd rax, DWORD PTR [rbp-16]
    and rax, 15
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
    jmp L275
L274:
    movsxd rax, DWORD PTR [rbp-16]
    mov eax, eax
    shr rax, 4
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
L275:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 9
    jle L276
    mov DWORD PTR [rbp-16], 0
L276:
    mov rax, QWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx+9]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-16]
    mov BYTE PTR [rdx], al
L272:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-112]
    je L273
    inc DWORD PTR [rbp-4]
    jmp L271
L273:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax+4]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-112]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    and rax, 15
    movsx rax, ax
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR [rbp+40]
    lea rax, [rax+8]
    mov QWORD PTR [rbp-112], rax
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 13
    je L279
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 11
    jne L277
L279:
    mov eax, 1
    jmp L278
L277:
    xor eax, eax
L278:
    mov rdx, QWORD PTR [rbp-112]
    mov BYTE PTR [rdx], al
    jmp L252
L256:
    mov rax, QWORD PTR [rbp+16]
    cvtss2sd xmm0, DWORD PTR [rax]
    movapd xmm1, xmm0
    lea rcx, [rbp-96]
    call RT_DFromDouble
    mov edx, 8
    lea rcx, [rbp-96]
    call RT_DTrim
    mov rax, QWORD PTR [rbp+40]
    mov rcx, rax
    lea rdx, [rbp-96]
    call RT_DigFromDec
    jmp L252
L257:
    mov rax, QWORD PTR [rbp+16]
    movsd xmm0, QWORD PTR [rax]
    movapd xmm1, xmm0
    lea rcx, [rbp-96]
    call RT_DFromDouble
    mov rax, QWORD PTR [rbp+40]
    mov rcx, rax
    lea rdx, [rbp-96]
    call RT_DigFromDec
L252:
L251:
    lea rsp, [rbp]
    pop rbp
    ret
RT_GetDig ENDP
)~~" },
{ "RT_DigAt", R"~~(
RT_DigAt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    sub rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp+24]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    jl L282
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, rcx
    jl L281
L282:
    mov DWORD PTR [rbp-4], 0
    jmp L283
L281:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx+9]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-4], eax
L283:
L280:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_DigAt ENDP
)~~" },
{ "RT_Edit", R"~~(
RT_Edit PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 368
    .allocstack 368
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+16]
    mov DWORD PTR [rbp-8], eax
    mov BYTE PTR [rbp-35], 0
    mov BYTE PTR [rbp-39], 0
    mov BYTE PTR [rbp-42], 0
    mov DWORD PTR [rbp-24], 0
    mov DWORD PTR [rbp-28], 0
    mov BYTE PTR [rbp-41], 0
    movzx ecx, BYTE PTR RV_CurSym
    mov r10, rbp
    call RT_Edit$CountFloat
    cmp rax, 1
    jle L285
    movzx eax, BYTE PTR RV_CurSym
    mov BYTE PTR [rbp-35], al
    jmp L286
L285:
    mov ecx, 43
    mov r10, rbp
    call RT_Edit$CountFloat
    cmp rax, 1
    jle L287
    mov BYTE PTR [rbp-35], 43
    jmp L288
L287:
    mov ecx, 45
    mov r10, rbp
    call RT_Edit$CountFloat
    cmp rax, 1
    jle L289
    mov BYTE PTR [rbp-35], 45
L289:
L288:
L286:
    mov DWORD PTR [rbp-308], 0
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-320], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-320]
    jg L292
    mov DWORD PTR [rbp-4], eax
L290:
    mov rax, QWORD PTR [rbp+24]
    mov rax, QWORD PTR [rax+8]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-33], al
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 57
    jne L293
    mov BYTE PTR [rbp-39], 1
L293:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 42
    jne L294
    mov BYTE PTR [rbp-42], 1
L294:
    movzx eax, BYTE PTR [rbp-33]
    movzx ecx, BYTE PTR RV_DecPt
    cmp rax, rcx
    je L296
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 86
    jne L295
L296:
    mov BYTE PTR [rbp-41], 1
    jmp L297
L295:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 57
    je L299
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 90
    je L299
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 42
    je L299
    movzx eax, BYTE PTR [rbp-33]
    movzx ecx, BYTE PTR [rbp-35]
    cmp rax, rcx
    jne L298
    movzx eax, BYTE PTR [rbp-35]
    test rax, rax
    je L298
    movsxd rax, DWORD PTR [rbp-308]
    test rax, rax
    jle L298
L299:
    movzx eax, BYTE PTR [rbp-41]
    test al, al
    jz L300
    inc DWORD PTR [rbp-28]
    jmp L301
L300:
    inc DWORD PTR [rbp-24]
L301:
L298:
L297:
    movzx eax, BYTE PTR [rbp-33]
    movzx ecx, BYTE PTR [rbp-35]
    cmp rax, rcx
    jne L302
    inc DWORD PTR [rbp-308]
L302:
L291:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-320]
    je L292
    inc DWORD PTR [rbp-4]
    jmp L290
L292:
    movsxd rax, DWORD PTR [rbp-24]
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR [rbp+24]
    movsx rax, BYTE PTR [rax+3]
    test rax, rax
    jge L303
    mov rax, QWORD PTR [rbp+24]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-16]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
L303:
    mov rax, QWORD PTR [rbp+24]
    movsx rax, BYTE PTR [rax+3]
    test rax, rax
    jle L304
    movzx eax, BYTE PTR [rbp-41]
    test al, al
    jnz L304
    movsxd rax, DWORD PTR [rbp-24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-320], rax
    mov rax, QWORD PTR [rbp+24]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-320]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
L304:
    mov BYTE PTR [rbp-38], 1
    movsxd rax, DWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp-28]
    add rax, rcx
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-320], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-320]
    jg L307
    mov DWORD PTR [rbp-4], eax
L305:
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-328], rax
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-328]
    call RT_DigAt
    test rax, rax
    je L308
    mov BYTE PTR [rbp-38], 0
L308:
L306:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-320]
    je L307
    inc DWORD PTR [rbp-4]
    jmp L305
L307:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+8]
    test al, al
    jz L309
    movzx eax, BYTE PTR [rbp-38]
    test al, al
    jnz L309
    mov eax, 1
    jmp L310
L309:
    xor eax, eax
L310:
    mov BYTE PTR [rbp-37], al
    movzx eax, BYTE PTR [rbp-38]
    test al, al
    jz L311
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 8
    movsx rax, ax
    test rax, rax
    jne L312
    movzx eax, BYTE PTR [rbp-39]
    test al, al
    jnz L311
    movzx eax, BYTE PTR [rbp-42]
    test al, al
    jnz L311
    movsxd rax, DWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp-28]
    add rax, rcx
    movsxd rax, eax
    test rax, rax
    jle L311
L312:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    mov rdx, rax
    mov r8d, 32
    mov rcx, QWORD PTR [rbp+16]
    call SYS__Fill
    jmp L284
L311:
    mov BYTE PTR [rbp-36], 0
    mov BYTE PTR [rbp-40], 0
    mov BYTE PTR [rbp-34], 32
    movzx eax, BYTE PTR [rbp-42]
    test al, al
    jz L313
    mov BYTE PTR [rbp-34], 42
L313:
    mov DWORD PTR [rbp-20], -1
    mov DWORD PTR [rbp-12], 0
    mov DWORD PTR [rbp-308], 0
    mov BYTE PTR [rbp-41], 0
    mov DWORD PTR [rbp-4], 0
L314:
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp-8]
    cmp rax, rcx
    jge L315
    mov rax, QWORD PTR [rbp+24]
    mov rax, QWORD PTR [rax+8]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-33], al
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 86
    jne L316
    mov BYTE PTR [rbp-41], 1
    movzx eax, BYTE PTR [rbp-38]
    test al, al
    jz L318
    movzx eax, BYTE PTR [rbp-39]
    test al, al
    jz L317
L318:
    mov BYTE PTR [rbp-36], 1
L317:
    jmp L319
L316:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 80
    jne L320
    jmp L321
L320:
    movzx eax, BYTE PTR [rbp-33]
    movzx ecx, BYTE PTR [rbp-35]
    cmp rax, rcx
    jne L322
    movzx eax, BYTE PTR [rbp-35]
    test rax, rax
    je L322
    mov BYTE PTR [rbp-40], 1
    movsxd rax, DWORD PTR [rbp-308]
    test rax, rax
    jne L323
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 32
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-20], eax
    jmp L324
L323:
    mov rax, QWORD PTR [rbp+32]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp-16]
    call RT_DigAt
    mov DWORD PTR [rbp-32], eax
    dec DWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rbp-32]
    test rax, rax
    je L325
    mov BYTE PTR [rbp-36], 1
L325:
    movzx eax, BYTE PTR [rbp-36]
    test al, al
    jz L326
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movsxd rax, DWORD PTR [rbp-32]
    add rax, 48
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
    jmp L327
L326:
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 32
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-20], eax
L327:
L324:
    inc DWORD PTR [rbp-308]
    inc DWORD PTR [rbp-12]
    jmp L328
L322:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 90
    je L330
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 42
    jne L329
L330:
    mov BYTE PTR [rbp-40], 1
    mov rax, QWORD PTR [rbp+32]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp-16]
    call RT_DigAt
    mov DWORD PTR [rbp-32], eax
    dec DWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rbp-32]
    test rax, rax
    je L331
    mov BYTE PTR [rbp-36], 1
L331:
    movzx eax, BYTE PTR [rbp-36]
    test al, al
    jz L332
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movsxd rax, DWORD PTR [rbp-32]
    add rax, 48
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
    jmp L333
L332:
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movzx eax, BYTE PTR [rbp-34]
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
L333:
    inc DWORD PTR [rbp-12]
    jmp L334
L329:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 57
    jne L335
    mov BYTE PTR [rbp-36], 1
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    mov rax, QWORD PTR [rbp+32]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp-16]
    call RT_DigAt
    add rax, 48
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
    dec DWORD PTR [rbp-16]
    inc DWORD PTR [rbp-12]
    jmp L336
L335:
    movzx eax, BYTE PTR [rbp-33]
    movzx ecx, BYTE PTR RV_DecPt
    cmp rax, rcx
    jne L337
    mov BYTE PTR [rbp-41], 1
    movzx eax, BYTE PTR [rbp-38]
    test al, al
    jz L338
    movzx eax, BYTE PTR [rbp-39]
    test al, al
    jnz L338
    movzx eax, BYTE PTR [rbp-42]
    test al, al
    jz L338
    movsxd)~~" },
{ "RT_Edit", R"~~( rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movzx eax, BYTE PTR [rbp-33]
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
    jmp L339
L338:
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movzx eax, BYTE PTR [rbp-33]
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
    mov BYTE PTR [rbp-36], 1
L339:
    inc DWORD PTR [rbp-12]
    jmp L340
L337:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 44
    je L342
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 46
    je L342
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 66
    je L342
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 48
    je L342
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 47
    jne L341
L342:
    movzx eax, BYTE PTR [rbp-40]
    test al, al
    jz L343
    movzx eax, BYTE PTR [rbp-36]
    test al, al
    jnz L343
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movzx eax, BYTE PTR [rbp-34]
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
    movzx eax, BYTE PTR [rbp-35]
    test rax, rax
    je L344
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-20], eax
L344:
    jmp L345
L343:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 66
    jne L346
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 32
    jmp L347
L346:
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movzx eax, BYTE PTR [rbp-33]
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
L347:
L345:
    inc DWORD PTR [rbp-12]
    jmp L348
L341:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 43
    je L350
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 45
    jne L349
L350:
    movzx eax, BYTE PTR [rbp-37]
    test al, al
    jz L351
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 45
    jmp L352
L351:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 43
    jne L353
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 43
    jmp L354
L353:
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 32
L354:
L352:
    inc DWORD PTR [rbp-12]
    jmp L355
L349:
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 67
    je L357
    movzx eax, BYTE PTR [rbp-33]
    cmp rax, 68
    jne L356
L357:
    movzx eax, BYTE PTR [rbp-37]
    test al, al
    jz L358
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movzx eax, BYTE PTR [rbp-33]
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
    movsxd rax, DWORD PTR [rbp-12]
    inc rax
    movsxd rax, eax
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    mov rax, QWORD PTR [rbp+24]
    mov rax, QWORD PTR [rax+8]
    mov QWORD PTR [rbp-328], rax
    movsxd rax, DWORD PTR [rbp-4]
    inc rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-328]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
    jmp L359
L358:
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 32
    movsxd rax, DWORD PTR [rbp-12]
    inc rax
    movsxd rax, eax
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 32
L359:
    movsxd rax, DWORD PTR [rbp-12]
    add rax, 2
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    inc DWORD PTR [rbp-4]
    jmp L360
L356:
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movzx eax, BYTE PTR [rbp-33]
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
    inc DWORD PTR [rbp-12]
L360:
L355:
L348:
L340:
L336:
L334:
L328:
L321:
L319:
    inc DWORD PTR [rbp-4]
    jmp L314
L315:
    movzx eax, BYTE PTR [rbp-35]
    test rax, rax
    je L361
    movsxd rax, DWORD PTR [rbp-20]
    test rax, rax
    jl L361
    movzx eax, BYTE PTR [rbp-35]
    cmp rax, 43
    jne L362
    movzx eax, BYTE PTR [rbp-37]
    test al, al
    jz L363
    movsxd rax, DWORD PTR [rbp-20]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 45
    jmp L364
L363:
    movsxd rax, DWORD PTR [rbp-20]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 43
L364:
    jmp L365
L362:
    movzx eax, BYTE PTR [rbp-35]
    cmp rax, 45
    jne L366
    movzx eax, BYTE PTR [rbp-37]
    test al, al
    jz L367
    movsxd rax, DWORD PTR [rbp-20]
    lea rax, [rbp+rax-304]
    mov BYTE PTR [rax], 45
L367:
    jmp L368
L366:
    movsxd rax, DWORD PTR [rbp-20]
    lea rax, [rbp+rax-304]
    mov QWORD PTR [rbp-320], rax
    movzx eax, BYTE PTR [rbp-35]
    mov rdx, QWORD PTR [rbp-320]
    mov BYTE PTR [rdx], al
L368:
L365:
L361:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, [rbp-304]
    call SYS__Move
L284:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Edit ENDP
)~~" },
{ "RT_PutDig", R"~~(
RT_PutDig PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 192
    .allocstack 192
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+2]
    mov DWORD PTR [rbp-8], eax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    cmp rax, 1
    je L371
    cmp rax, 2
    je L372
    cmp rax, 3
    je L373
    cmp rax, 4
    je L374
    cmp rax, 5
    je L374
    cmp rax, 6
    je L375
    jmp L370
L371:
    mov DWORD PTR [rbp-12], 0
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp+24]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-128]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
    mov BYTE PTR [rbp-113], 0
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 6
    movsx rax, ax
    cmp rax, 6
    jne L376
    mov DWORD PTR [rbp-12], 1
L376:
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-128], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-128]
    jg L379
    mov DWORD PTR [rbp-4], eax
L377:
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-136], rax
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-136]
    call RT_DigAt
    mov DWORD PTR [rbp-20], eax
    movsxd rax, DWORD PTR [rbp-20]
    test rax, rax
    je L380
    mov BYTE PTR [rbp-113], 1
L380:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-136], rax
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-136]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-20]
    add rax, 48
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-144]
    mov BYTE PTR [rdx], al
L378:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-128]
    je L379
    inc DWORD PTR [rbp-4]
    jmp L377
L379:
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    je L381
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 4
    movsx rax, ax
    test rax, rax
    je L382
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+8]
    test al, al
    jz L383
    movzx eax, BYTE PTR [rbp-113]
    test al, al
    jz L383
    mov DWORD PTR [rbp-24], 45
    jmp L384
L383:
    mov DWORD PTR [rbp-24], 43
L384:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 1
    jne L385
    mov rax, QWORD PTR [rbp+16]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
    jmp L386
L385:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
L386:
    jmp L387
L382:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+8]
    test al, al
    jz L388
    movzx eax, BYTE PTR [rbp-113]
    test al, al
    jz L388
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 2
    movsx rax, ax
    test rax, rax
    je L389
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    add rax, 64
    movsx rax, ax
    mov rdx, QWORD PTR [rbp-128]
    mov BYTE PTR [rdx], al
    jmp L390
L389:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-128], rax
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-128]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-136], rax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-144]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    add rax, 64
    movsx rax, ax
    mov rdx, QWORD PTR [rbp-136]
    mov BYTE PTR [rdx], al
L390:
L388:
L387:
L381:
    jmp L370
L372:
    mov QWORD PTR [rbp-32], 0
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp+24]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-128]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 32
    movsx rax, ax
    test rax, rax
    je L391
    mov DWORD PTR [rbp-8], 18
    mov rax, QWORD PTR [rbp+24]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov eax, 17
    sub rax, rcx
    movsx rax, ax
    mov DWORD PTR [rbp-16], eax
L391:
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-128], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-128]
    jg L394
    mov DWORD PTR [rbp-4], eax
L392:
    mov rax, QWORD PTR [rbp-32]
    imul rax, rax, 10
    mov QWORD PTR [rbp-136], rax
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-144]
    call RT_DigAt
    mov rcx, rax
    mov rax, QWORD PTR [rbp-136]
    add rax, rcx
    mov QWORD PTR [rbp-32], rax
L393:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-128]
    je L394
    inc DWORD PTR [rbp-4]
    jmp L392
L394:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+8]
    test al, al
    jz L395
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    je L396
    mov rax, QWORD PTR [rbp-32]
    neg rax
    mov QWORD PTR [rbp-32], rax
L396:
L395:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    cmp rax, 1
    je L398
    cmp rax, 2
    je L399
    cmp rax, 4
    je L400
    mov rax, QWORD PTR [rbp+16]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
    jmp L397
L398:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp-32]
    and rax, 255
    mov rdx, QWORD PTR [rbp-128]
    mov BYTE PTR [rdx], al
    jmp L397
L399:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp-32]
    movsx rax, ax
    mov rdx, QWORD PTR [rbp-128]
    mov WORD PTR [rdx], ax
    jmp L397
L400:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp-32]
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-128]
    mov DWORD PTR [rdx], eax
L397:
    jmp L370
L373:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    imul rax, rax, 2
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp-12]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp+24]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-128]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
    mov BYTE PTR [rbp-113], 0
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-128], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-128]
    jg L403
    mov DWORD PTR [rbp-4], eax
L401:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    mov BYTE PTR [rax], 0
L402:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-128]
    je L403
    inc DWORD PTR [rbp-4]
    jmp L401
L403:
    movsxd rax, DWORD PTR [rbp-12]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-128], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-128]
    jg L406
    mov DWORD PTR [rbp-4], eax
L404:
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-8]
    sub rax, rcx
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, rcx
    jl L407
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-136], rax
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-136]
    call RT_DigAt
    mov DWORD PTR [rbp-20], eax
    jmp L408
L407:
    mov DWORD PTR [rbp-20], 0
L408:
    movsxd rax, DWORD PTR [rbp-20]
    test rax, rax
    je L409
    mov BYTE PTR [rbp-113], 1
L409:
    movsxd rax, DWORD PTR [rbp-4]
    and eax, 1
    test al, al
    jz L410
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-136], rax
    movsxd rax, DWORD PTR [rbp-4]
    mov eax, eax
    shr rax, 1
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-136]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-152], rax
    movsxd rax, DWORD PTR [rbp-4]
    mov eax, eax
    shr rax, 1
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-152]
    lea rax, [rc)~~" },
{ "RT_PutDig", R"~~(x+rax]
    movzx eax, BYTE PTR [rax]
    movsxd rcx, DWORD PTR [rbp-20]
    or rax, rcx
    mov rdx, QWORD PTR [rbp-144]
    mov BYTE PTR [rdx], al
    jmp L411
L410:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-136], rax
    movsxd rax, DWORD PTR [rbp-4]
    mov eax, eax
    shr rax, 1
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-136]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-144], rax
    movsxd rax, DWORD PTR [rbp-20]
    shl rax, 4
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-144]
    mov BYTE PTR [rdx], al
L411:
L405:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-128]
    je L406
    inc DWORD PTR [rbp-4]
    jmp L404
L406:
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    jne L412
    mov DWORD PTR [rbp-20], 15
    jmp L413
L412:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+8]
    test al, al
    jz L414
    movzx eax, BYTE PTR [rbp-113]
    test al, al
    jz L414
    mov DWORD PTR [rbp-20], 13
    jmp L415
L414:
    mov DWORD PTR [rbp-20], 12
L415:
L413:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-128]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-136], rax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-144], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-144]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    movsxd rcx, DWORD PTR [rbp-20]
    or rax, rcx
    mov rdx, QWORD PTR [rbp-136]
    mov BYTE PTR [rdx], al
    jmp L370
L374:
    mov DWORD PTR [rbp-107], 0
    mov DWORD PTR [rbp-111], 0
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-128], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-128]
    jg L418
    mov DWORD PTR [rbp-4], eax
L416:
    mov edx, 10
    lea rcx, [rbp-112]
    call RT_DMulSmall
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx+9]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jle L419
    movsxd rax, DWORD PTR [rbp-107]
    test rax, rax
    jne L420
    mov DWORD PTR [rbp-107], 1
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx+9]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-103], eax
    jmp L421
L420:
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx+9]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-103]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-103], eax
L421:
L419:
L417:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-128]
    je L418
    inc DWORD PTR [rbp-4]
    jmp L416
L418:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+8]
    mov BYTE PTR [rbp-112], al
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-111], eax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    cmp rax, 4
    jne L422
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-128], rax
    lea rcx, [rbp-112]
    call RT_DToDouble
    mov rdx, QWORD PTR [rbp-128]
    cvtsd2ss xmm0, xmm0
    movss DWORD PTR [rdx], xmm0
    jmp L423
L422:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-128], rax
    lea rcx, [rbp-112]
    call RT_DToDouble
    mov rdx, QWORD PTR [rbp-128]
    movsd QWORD PTR [rdx], xmm0
L423:
    jmp L370
L375:
    mov rax, QWORD PTR [rbp+32]
    mov r8, rax
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_Edit
L370:
L369:
    lea rsp, [rbp]
    pop rbp
    ret
RT_PutDig ENDP
)~~" },
{ "RT_Edit$CountFloat", R"~~(
RT_Edit$CountFloat PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp-8], r10
    mov QWORD PTR [rbp+16], rcx
    mov DWORD PTR [rbp-20], 0
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+24]
    movsxd rax, DWORD PTR [rax+16]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L427
    mov DWORD PTR [rbp-16], eax
L425:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+24]
    mov rax, QWORD PTR [rax+8]
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    movzx ecx, BYTE PTR [rbp+16]
    cmp rax, rcx
    jne L428
    inc DWORD PTR [rbp-20]
L428:
L426:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-32]
    je L427
    inc DWORD PTR [rbp-16]
    jmp L425
L427:
    movsxd rax, DWORD PTR [rbp-20]
    mov DWORD PTR [rbp-12], eax
L424:
    movsxd rax, DWORD PTR [rbp-12]
    lea rsp, [rbp]
    pop rbp
    ret
RT_Edit$CountFloat ENDP
)~~" },
{ "RT_CopyPad", R"~~(
RT_CopyPad PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    movsxd rax, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+40]
    cmp rax, rcx
    jl L430
    movzx eax, BYTE PTR [rbp+48]
    test al, al
    jz L431
    movsxd rax, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+40]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_At
    mov rcx, rax
    movsxd r8, DWORD PTR [rbp+40]
    mov rdx, QWORD PTR [rbp+32]
    call SYS__Move
    jmp L432
L431:
    movsxd r8, DWORD PTR [rbp+40]
    mov rdx, QWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+16]
    call SYS__Move
L432:
    jmp L433
L430:
    movzx eax, BYTE PTR [rbp+48]
    test al, al
    jz L434
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp+24]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+32]
    call RT_At
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp-8]
    call SYS__Move
    movsxd rax, DWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp+24]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov r8d, 32
    mov rcx, QWORD PTR [rbp+32]
    call SYS__Fill
    jmp L435
L434:
    movsxd r8, DWORD PTR [rbp+24]
    mov rdx, QWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+16]
    call SYS__Move
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+32]
    call RT_At
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp+24]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov r8d, 32
    mov rcx, QWORD PTR [rbp-8]
    call SYS__Fill
L435:
L433:
L429:
    lea rsp, [rbp]
    pop rbp
    ret
RT_CopyPad ENDP
)~~" },
{ "CB_MoveStr", R"~~(
CB_MoveStr PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    movsxd r9, DWORD PTR [rbp+40]
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_CopyPad
L436:
    lea rsp, [rbp]
    pop rbp
    ret
CB_MoveStr ENDP
)~~" },
{ "RT_AlEdit", R"~~(
RT_AlEdit PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov DWORD PTR [rbp-8], 0
    mov rax, QWORD PTR [rbp+40]
    movsxd rax, DWORD PTR [rax+16]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L440
    mov DWORD PTR [rbp-4], eax
L438:
    mov rax, QWORD PTR [rbp+40]
    mov rax, QWORD PTR [rax+8]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-9], al
    movzx eax, BYTE PTR [rbp-9]
    cmp rax, 66
    jne L441
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    mov BYTE PTR [rax], 32
    jmp L442
L441:
    movzx eax, BYTE PTR [rbp-9]
    cmp rax, 48
    je L444
    movzx eax, BYTE PTR [rbp-9]
    cmp rax, 47
    jne L443
L444:
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-32], rax
    movzx eax, BYTE PTR [rbp-9]
    mov rdx, QWORD PTR [rbp-32]
    mov BYTE PTR [rdx], al
    jmp L445
L443:
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    jge L446
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-32]
    mov BYTE PTR [rdx], al
    jmp L447
L446:
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    mov BYTE PTR [rax], 32
L447:
    inc DWORD PTR [rbp-8]
L445:
L442:
L439:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-24]
    je L440
    inc DWORD PTR [rbp-4]
    jmp L438
L440:
L437:
    lea rsp, [rbp]
    pop rbp
    ret
RT_AlEdit ENDP
)~~" },
{ "RT_NumText", R"~~(
RT_NumText PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 240
    .allocstack 240
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    lea r9, [rbp-192]
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_GetDig
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+2]
    mov DWORD PTR [rbp-12], eax
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 4
    je L450
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 5
    jne L449
L450:
    movsxd rax, DWORD PTR [rbp-192]
    mov DWORD PTR [rbp-12], eax
L449:
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    test rax, rax
    jge L451
    movsxd rax, DWORD PTR [rbp-12]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-200], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-200]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
    jmp L452
L451:
    movsxd rax, DWORD PTR [rbp-12]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-200], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-200]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
L452:
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    test rax, rax
    jge L453
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-12]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
L453:
    movsxd rax, DWORD PTR [rbp-12]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-200], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-200]
    jg L456
    mov DWORD PTR [rbp-8], eax
L454:
    mov rax, QWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx+9]
    mov QWORD PTR [rbp-208], rax
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-8]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    lea rcx, [rbp-192]
    call RT_DigAt
    add rax, 48
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-208]
    mov BYTE PTR [rdx], al
L455:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-200]
    je L456
    inc DWORD PTR [rbp-8]
    jmp L454
L456:
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-4], eax
L448:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_NumText ENDP
)~~" },
{ "CB_Move", R"~~(
CB_Move PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 240
    .allocstack 240
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-181], al
    mov rax, QWORD PTR [rbp+56]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-182], al
    movzx eax, BYTE PTR [rbp-181]
    cmp rax, 9
    je L459
    movzx eax, BYTE PTR [rbp-182]
    cmp rax, 9
    jne L458
L459:
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    movsxd r9, DWORD PTR [rbp+48]
    mov r8, QWORD PTR [rbp+40]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_CopyPad
    jmp L460
L458:
    movzx eax, BYTE PTR [rbp-181]
    test rax, rax
    je L462
    movzx eax, BYTE PTR [rbp-181]
    cmp rax, 7
    je L462
    movzx eax, BYTE PTR [rbp-181]
    cmp rax, 6
    jne L461
    movzx eax, BYTE PTR [rbp-182]
    test rax, rax
    je L463
    movzx eax, BYTE PTR [rbp-182]
    cmp rax, 7
    jne L461
L463:
L462:
    movzx eax, BYTE PTR [rbp-182]
    cmp rax, 0
    je L465
    cmp rax, 7
    je L466
    movsxd r8, DWORD PTR [rbp+24]
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, [rbp-176]
    call RT_DigFromText
    lea r8, [rbp-176]
    mov rdx, QWORD PTR [rbp+56]
    mov rcx, QWORD PTR [rbp+40]
    call RT_PutDig
    jmp L464
L465:
    mov rax, QWORD PTR [rbp+56]
    movzx eax, BYTE PTR [rax+1]
    and rax, 16
    movsx rax, ax
    test rax, rax
    setne al
    movzx eax, al
    mov QWORD PTR [rsp+32], rax
    movsxd r9, DWORD PTR [rbp+48]
    mov r8, QWORD PTR [rbp+40]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_CopyPad
    jmp L464
L466:
    mov r9, QWORD PTR [rbp+56]
    mov r8, QWORD PTR [rbp+40]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_AlEdit
L464:
    jmp L467
L461:
    movzx eax, BYTE PTR [rbp-182]
    test rax, rax
    je L469
    movzx eax, BYTE PTR [rbp-182]
    cmp rax, 7
    jne L468
L469:
    lea r9, [rbp-176]
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_NumText
    mov DWORD PTR [rbp-180], eax
    movzx eax, BYTE PTR [rbp-182]
    test rax, rax
    jne L470
    mov rax, QWORD PTR [rbp+56]
    movzx eax, BYTE PTR [rax+1]
    and rax, 16
    movsx rax, ax
    test rax, rax
    setne al
    movzx eax, al
    mov QWORD PTR [rsp+32], rax
    movsxd r9, DWORD PTR [rbp+48]
    mov r8, QWORD PTR [rbp+40]
    movsxd rdx, DWORD PTR [rbp-180]
    lea rcx, [rbp-167]
    call RT_CopyPad
    jmp L471
L470:
    mov r9, QWORD PTR [rbp+56]
    mov r8, QWORD PTR [rbp+40]
    movsxd rdx, DWORD PTR [rbp-180]
    lea rcx, [rbp-167]
    call RT_AlEdit
L471:
    jmp L472
L468:
    lea r9, [rbp-176]
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_GetDig
    lea r8, [rbp-176]
    mov rdx, QWORD PTR [rbp+56]
    mov rcx, QWORD PTR [rbp+40]
    call RT_PutDig
L472:
L467:
L460:
L457:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Move ENDP
)~~" },
{ "CB_Fill", R"~~(
CB_Fill PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movzx r8d, BYTE PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call SYS__Fill
L473:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Fill ENDP
)~~" },
{ "CB_FillAll", R"~~(
CB_FillAll PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L477
    mov DWORD PTR [rbp-4], eax
L475:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+40]
    test rcx, rcx
    jz E478
    cqo
    idiv rcx
    mov rax, rdx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
L476:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L477
    inc DWORD PTR [rbp-4]
    jmp L475
L477:
L474:
    lea rsp, [rbp]
    pop rbp
    ret
E478:
    mov ecx, 200
    mov edx, 727
    call SYS__RunErr
    int 3
CB_FillAll ENDP
)~~" },
{ "CB_GetInt", R"~~(
CB_GetInt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 256
    .allocstack 256
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    cmp rax, 2
    jne L480
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    mov QWORD PTR [rbp-216], rax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    setne al
    movzx eax, al
    mov r8, rax
    mov rdx, QWORD PTR [rbp-216]
    mov rcx, QWORD PTR [rbp+16]
    call RT_GetBin
    mov QWORD PTR [rbp-8], rax
    jmp L481
L480:
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    cmp rax, 1
    jne L482
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 4
    movsx rax, ax
    test rax, rax
    jne L482
    mov QWORD PTR [rbp-24], 0
    mov BYTE PTR [rbp-201], 0
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-216], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-216]
    jg L485
    mov DWORD PTR [rbp-12], eax
L483:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-16], eax
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 48
    jl L486
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 57
    jg L486
    mov rax, QWORD PTR [rbp-24]
    imul rax, rax, 10
    movsxd rcx, DWORD PTR [rbp-16]
    add rax, rcx
    sub rax, 48
    mov QWORD PTR [rbp-24], rax
    jmp L487
L486:
    mov rax, QWORD PTR [rbp-24]
    imul rax, rax, 10
    mov QWORD PTR [rbp-224], rax
    lea rdx, [rbp-201]
    movsxd rcx, DWORD PTR [rbp-16]
    call RT_Zone
    mov rcx, rax
    mov rax, QWORD PTR [rbp-224]
    add rax, rcx
    mov QWORD PTR [rbp-24], rax
L487:
L484:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-216]
    je L485
    inc DWORD PTR [rbp-12]
    jmp L483
L485:
    movzx eax, BYTE PTR [rbp-201]
    test al, al
    jz L488
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    je L488
    mov rax, QWORD PTR [rbp-24]
    neg rax
    mov QWORD PTR [rbp-24], rax
L488:
    mov rax, QWORD PTR [rbp-24]
    mov QWORD PTR [rbp-8], rax
    jmp L489
L482:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax+4]
    mov rdx, rax
    lea r9, [rbp-200]
    mov r8, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_GetDig
    mov QWORD PTR [rbp-24], 0
    movsxd rax, DWORD PTR [rbp-200]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-216], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-216]
    jg L492
    mov DWORD PTR [rbp-12], eax
L490:
    mov rax, QWORD PTR [rbp-24]
    imul rax, rax, 10
    mov QWORD PTR [rbp-224], rax
    movsxd rax, DWORD PTR [rbp-12]
    lea rax, [rbp+rax-191]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-224]
    add rax, rcx
    mov QWORD PTR [rbp-24], rax
L491:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-216]
    je L492
    inc DWORD PTR [rbp-12]
    jmp L490
L492:
    movzx eax, BYTE PTR [rbp-192]
    test al, al
    jz L493
    mov rax, QWORD PTR [rbp-24]
    neg rax
    mov QWORD PTR [rbp-24], rax
L493:
    mov rax, QWORD PTR [rbp-24]
    mov QWORD PTR [rbp-8], rax
L489:
L481:
L479:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_GetInt ENDP
)~~" },
{ "RT_DStore", R"~~(
RT_DStore PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 320
    .allocstack 320
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov BYTE PTR [rbp-1], 0
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 4
    je L496
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 5
    jne L495
L496:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 4
    jne L497
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call RT_DToDouble
    mov rdx, QWORD PTR [rbp-272]
    cvtsd2ss xmm0, xmm0
    movss DWORD PTR [rdx], xmm0
    jmp L498
L497:
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call RT_DToDouble
    mov rdx, QWORD PTR [rbp-272]
    movsd QWORD PTR [rdx], xmm0
L498:
    jmp L494
L495:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-185], al
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-272]
    cmp rax, rcx
    jle L499
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-280], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-280]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-272]
    call RT_DDown
    mov DWORD PTR [rbp-180], eax
    movsxd rax, DWORD PTR [rbp+40]
    and rax, 1
    movsxd rax, eax
    test rax, rax
    je L500
    movsxd rax, DWORD PTR [rbp-180]
    cmp rax, 5
    jl L500
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L501
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+5], 1
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+9], 1
    jmp L502
L501:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov r8, rax
    mov edx, 1
    lea rcx, [rbp-264]
    call RT_DSet
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-264], al
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    lea rdx, [rbp-264]
    call RT_DAdd
L502:
    mov rax, QWORD PTR [rbp+16]
    mov rdx, rax
    movzx eax, BYTE PTR [rbp-185]
    mov BYTE PTR [rdx], al
L500:
    jmp L503
L499:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-272]
    cmp rax, rcx
    jge L504
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov QWORD PTR [rbp-280], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-280]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-272]
    call RT_DUp
L504:
L503:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+2]
    mov DWORD PTR [rbp-184], eax
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call RT_DDigits
    movsxd rcx, DWORD PTR [rbp-184]
    cmp rax, rcx
    setg al
    movzx eax, al
    mov BYTE PTR [rbp-186], al
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 2
    jne L505
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 32
    movsx rax, ax
    test rax, rax
    je L505
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    je L506
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax+4]
    cmp rax, 1
    je L508
    cmp rax, 2
    je L509
    cmp rax, 4
    je L510
    xor r8d, r8d
    mov rdx, 07FFFFFFFFFFFFFFFh
    lea rcx, [rbp-264]
    call RT_DSet
    jmp L507
L508:
    xor r8d, r8d
    mov edx, 127
    lea rcx, [rbp-264]
    call RT_DSet
    jmp L507
L509:
    xor r8d, r8d
    mov edx, 32767
    lea rcx, [rbp-264]
    call RT_DSet
    jmp L507
L510:
    xor r8d, r8d
    mov edx, 2147483647
    lea rcx, [rbp-264]
    call RT_DSet
L507:
    jmp L511
L506:
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax+4]
    cmp rax, 1
    je L513
    cmp rax, 2
    je L514
    cmp rax, 4
    je L515
    xor r8d, r8d
    mov rdx, 07FFFFFFFFFFFFFFFh
    lea rcx, [rbp-264]
    call RT_DSet
    jmp L512
L513:
    xor r8d, r8d
    mov edx, 255
    lea rcx, [rbp-264]
    call RT_DSet
    jmp L512
L514:
    xor r8d, r8d
    mov edx, 65535
    lea rcx, [rbp-264]
    call RT_DSet
    jmp L512
L515:
    xor r8d, r8d
    mov rdx, 0FFFFFFFFh
    lea rcx, [rbp-264]
    call RT_DSet
L512:
L511:
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    lea rdx, [rbp-264]
    call RT_DCmpAbs
    test rax, rax
    setg al
    movzx eax, al
    mov BYTE PTR [rbp-186], al
L505:
    movzx eax, BYTE PTR [rbp-186]
    test al, al
    jz L516
    movsxd rax, DWORD PTR [rbp+40]
    and rax, 2
    movsxd rax, eax
    test rax, rax
    je L517
    mov BYTE PTR [rbp-1], 1
    jmp L494
L517:
L516:
    mov rax, QWORD PTR [rbp+16]
    mov rdx, rax
    lea rcx, [rbp-176]
    call RT_DigFromDec
    movzx eax, BYTE PTR [rbp-185]
    test al, al
    jz L518
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jle L518
    mov eax, 1
    jmp L519
L518:
    xor eax, eax
L519:
    mov BYTE PTR [rbp-168], al
    lea r8, [rbp-176]
    mov rdx, QWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+24]
    call RT_PutDig
L494:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
RT_DStore ENDP
)~~" },
{ "CB_PutInt", R"~~(
CB_PutInt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 160
    .allocstack 160
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+40]
    movsx rax, BYTE PTR [rax+3]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, rcx
    jne L521
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax]
    cmp rax, 1
    je L522
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax]
    cmp rax, 2
    jne L521
L522:
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax+1]
    and rax, 38
    movsx rax, ax
    test rax, rax
    jne L521
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax+2]
    cmp rax, 18
    jg L521
    mov BYTE PTR [rbp-1], 0
    mov rax, QWORD PTR [rbp+16]
    test rax, rax
    setl al
    movzx eax, al
    mov BYTE PTR [rbp-89], al
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax+2]
    cmp rax, 18
    jge L523
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax+2]
    lea rcx, RV_P10
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp+16]
    cmp rax, rcx
    jge L525
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax+2]
    lea rcx, RV_P10
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    neg rax
    mov rcx, rax
    mov rax, QWORD PTR [rbp+16]
    cmp rax, rcx
    jg L524
L525:
    movsxd rax, DWORD PTR [rbp+48]
    and rax, 2
    movsxd rax, eax
    test rax, rax
    je L526
    mov BYTE PTR [rbp-1], 1
    jmp L520
L526:
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax+2]
    lea rcx, RV_P10
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp+16]
    test rcx, rcx
    jz E527
    cqo
    idiv rcx
    mov rax, rdx
    mov QWORD PTR [rbp+16], rax
L524:
L523:
    movzx eax, BYTE PTR [rbp-89]
    test al, al
    jz L528
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    jne L528
    mov rax, QWORD PTR [rbp+16]
    neg rax
    mov QWORD PTR [rbp+16], rax
L528:
    mov rax, QWORD PTR [rbp+40]
    movzx eax, BYTE PTR [rax]
    cmp rax, 2
    jne L529
    mov rax, QWORD PTR [rbp+40]
    movsxd rax, DWORD PTR [rax+4]
    cmp rax, 1
    je L531
    cmp rax, 2
    je L532
    cmp rax, 4
    je L533
    mov rax, QWORD PTR [rbp+32]
    mov rdx, rax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rdx], rax
    jmp L530
L531:
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+16]
    and rax, 255
    mov rdx, QWORD PTR [rbp-112]
    mov BYTE PTR [rdx], al
    jmp L530
L532:
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+16]
    movsx rax, ax
    mov rdx, QWORD PTR [rbp-112]
    mov WORD PTR [rdx], ax
    jmp L530
L533:
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-112]
    mov DWORD PTR [rdx], eax
L530:
    jmp L534
L529:
    mov rax, QWORD PTR [rbp+16]
    test rax, rax
    setl al
    movzx eax, al
    mov BYTE PTR [rbp-89], al
    mov rax, QWORD PTR [rbp+40]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-88], eax
    movsxd rax, DWORD PTR [rbp-88]
    dec rax
    movsxd rax, eax
    cmp rax, 0
    jl L537
    mov DWORD PTR [rbp-84], eax
L535:
    mov rax, QWORD PTR [rbp+16]
    mov ecx, 10
    cqo
    idiv rcx
    mov QWORD PTR [rbp-104], rax
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-84]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-112], rax
    mov rax, QWORD PTR [rbp-104]
    imul rax, rax, 10
    mov rcx, rax
    mov rax, QWORD PTR [rbp+16]
    sub rax, rcx
    mov rcx, rax
    neg rcx
    cmovns rax, rcx
    mov rcx, rax
    mov eax, 48
    add rax, rcx
    mov rdx, QWORD PTR [rbp-112]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp-104]
    mov QWORD PTR [rbp+16], rax
L536:
    movsxd rax, DWORD PTR [rbp-84]
    cmp rax, 0
    je L537
    dec DWORD PTR [rbp-84]
    jmp L535
L537:
    movzx eax, BYTE PTR [rbp-89]
    test al, al
    jz L538
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-112], rax
    movsxd rax, DWORD PTR [rbp-88]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-112]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-120], rax
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-128], rax
    movsxd rax, DWORD PTR [rbp-88]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-128]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    add rax, 64
    movsx rax, ax
    mov rdx, QWORD PTR [rbp-120]
    mov BYTE PTR [rdx], al
L538:
L534:
    jmp L520
L521:
    movsxd r8, DWORD PTR [rbp+24]
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, [rbp-80]
    call RT_DSet
    movsxd r9, DWORD PTR [rbp+48]
    mov r8, QWORD PTR [rbp+40]
    mov rdx, QWORD PTR [rbp+32]
    lea rcx, [rbp-80]
    call RT_DStore
    mov BYTE PTR [rbp-1], al
L520:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
E527:
    mov ecx, 200
    mov edx, 794
    call SYS__RunErr
    int 3
CB_PutInt ENDP
)~~" },
{ "RT_Push", R"~~(
RT_Push PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    movsxd rax, DWORD PTR RV_SP
    cmp rax, 2099
    jl L540
    xor edx, edx
    lea rcx, RC_S_15
    call RT_Fatal
L540:
    inc DWORD PTR RV_SP
L539:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Push ENDP
)~~" },
{ "CB_DReset", R"~~(
CB_DReset PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov DWORD PTR RV_SP, 0
L541:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DReset ENDP
)~~" },
{ "CB_DPush", R"~~(
CB_DPush PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 256
    .allocstack 256
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    call RT_Push
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 2
    jne L543
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-208], rax
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax+4]
    mov QWORD PTR [rbp-216], rax
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    setne al
    movzx eax, al
    mov r8, rax
    mov rdx, QWORD PTR [rbp-216]
    mov rcx, QWORD PTR [rbp+16]
    call RT_GetBin
    mov QWORD PTR [rbp-224], rax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-224]
    mov rcx, QWORD PTR [rbp-208]
    call RT_DSet
    jmp L542
L543:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 5
    jne L544
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-208], rax
    mov rax, QWORD PTR [rbp+16]
    movsd xmm0, QWORD PTR [rax]
    movapd xmm1, xmm0
    mov rcx, QWORD PTR [rbp-208]
    call RT_DFromDouble
    jmp L542
L544:
    lea r9, [rbp-176]
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_GetDig
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-200], rax
    mov rax, QWORD PTR [rbp-200]
    mov rdx, rax
    movzx eax, BYTE PTR [rbp-168]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp-200]
    lea rdx, [rax+1]
    movsxd rax, DWORD PTR [rbp-172]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-200]
    mov DWORD PTR [rax+5], 0
    movsxd rax, DWORD PTR [rbp-176]
    mov DWORD PTR [rbp-180], eax
L545:
    movsxd rax, DWORD PTR [rbp-180]
    test rax, rax
    jle L546
    mov DWORD PTR [rbp-188], 0
    movsxd rax, DWORD PTR [rbp-180]
    sub rax, 9
    movsxd rax, eax
    mov DWORD PTR [rbp-184], eax
    movsxd rax, DWORD PTR [rbp-184]
    test rax, rax
    jge L547
    mov DWORD PTR [rbp-184], 0
L547:
L548:
    movsxd rax, DWORD PTR [rbp-184]
    movsxd rcx, DWORD PTR [rbp-180]
    cmp rax, rcx
    jge L549
    movsxd rax, DWORD PTR [rbp-188]
    imul rax, rax, 10
    movsxd rax, eax
    mov QWORD PTR [rbp-208], rax
    movsxd rax, DWORD PTR [rbp-184]
    lea rax, [rbp+rax-167]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-208]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-188], eax
    inc DWORD PTR [rbp-184]
    jmp L548
L549:
    mov rax, QWORD PTR [rbp-200]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-208], rax
    mov rax, QWORD PTR [rbp-200]
    movsxd rax, DWORD PTR [rax+5]
    mov rcx, QWORD PTR [rbp-208]
    lea rax, [rcx+rax*4]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-188]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-200]
    inc DWORD PTR [rax+5]
    movsxd rax, DWORD PTR [rbp-180]
    sub rax, 9
    movsxd rax, eax
    mov DWORD PTR [rbp-180], eax
    jmp L545
L546:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_DNorm
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    test rax, rax
    jge L550
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-208], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    neg rax
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-208]
    call RT_DUp
L550:
L542:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DPush ENDP
)~~" },
{ "CB_DInt", R"~~(
CB_DInt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    call RT_Push
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    movsxd r8, DWORD PTR [rbp+24]
    mov rdx, QWORD PTR [rbp+16]
    call RT_DSet
    movsxd rax, DWORD PTR [rbp+24]
    test rax, rax
    jge L552
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp+24]
    neg rax
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-8]
    call RT_DUp
L552:
L551:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DInt ENDP
)~~" },
{ "CB_DAdd", R"~~(
CB_DAdd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-8]
    call RT_DAdd
    dec DWORD PTR RV_SP
L553:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DAdd ENDP
)~~" },
{ "CB_DNeg", R"~~(
CB_DNeg PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jle L555
    mov rax, QWORD PTR [rbp-8]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-8]
    movzx eax, BYTE PTR [rax]
    xor eax, 1
    mov rdx, QWORD PTR [rbp-16]
    mov BYTE PTR [rdx], al
L555:
L554:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DNeg ENDP
)~~" },
{ "CB_DSub", R"~~(
CB_DSub PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    call CB_DNeg
    call CB_DAdd
L556:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DSub ENDP
)~~" },
{ "CB_DMul", R"~~(
CB_DMul PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-8]
    call RT_DMul
    dec DWORD PTR RV_SP
L557:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DMul ENDP
)~~" },
{ "CB_DDiv", R"~~(
CB_DDiv PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 144
    .allocstack 144
    .endprolog
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L559
    mov BYTE PTR RV_DivZero, 1
    dec DWORD PTR RV_SP
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov DWORD PTR [rax+5], 0
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 0
    jmp L558
L559:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    mov edx, 60
    call RT_DTrim
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    mov edx, 60
    call RT_DTrim
    mov eax, 42
    mov QWORD PTR [rbp-96], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_DDigits
    mov rcx, rax
    mov rax, QWORD PTR [rbp-96]
    add rax, rcx
    movsxd rax, eax
    mov QWORD PTR [rbp-104], rax
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_DDigits
    mov rcx, rax
    mov rax, QWORD PTR [rbp-104]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-84], eax
    movsxd rax, DWORD PTR [rbp-84]
    test rax, rax
    jge L560
    mov DWORD PTR [rbp-84], 0
L560:
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    movsxd rcx, DWORD PTR [rbp-84]
    add rax, rcx
    movsxd rax, eax
    mov QWORD PTR [rbp-96], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-96]
    cmp rax, rcx
    jge L561
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-96], rax
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-96]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-84], eax
L561:
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp-84]
    call RT_DUp
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    mov QWORD PTR [rbp-96], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-96]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-84], eax
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-96], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, rax
    lea r8, [rbp-80]
    mov rcx, QWORD PTR [rbp-96]
    call RT_DQuot
    movsxd rax, DWORD PTR [rbp-84]
    mov DWORD PTR [rbp-79], eax
    dec DWORD PTR RV_SP
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-96], rax
    mov rdx, QWORD PTR [rbp-96]
    lea rsi, [rbp-80]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
L558:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DDiv ENDP
)~~" },
{ "CB_DPow", R"~~(
CB_DPow PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 224
    .allocstack 224
    .endprolog
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L563
    dec DWORD PTR RV_SP
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    xor r8d, r8d
    mov edx, 1
    call RT_DSet
    jmp L562
L563:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-160]
    mov ecx, 73
    cld
    rep movsb
    movsxd rax, DWORD PTR [rbp-159]
    test rax, rax
    jle L564
    movsxd rdx, DWORD PTR [rbp-159]
    lea rcx, [rbp-160]
    call RT_DDown
    mov DWORD PTR [rbp-180], eax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-80]
    mov ecx, 73
    cld
    rep movsb
    movsxd rdx, DWORD PTR [rbp-79]
    lea rcx, [rbp-160]
    call RT_DUp
    lea rdx, [rbp-80]
    lea rcx, [rbp-160]
    call RT_DCmpAbs
    test rax, rax
    jne L565
    movsxd rdx, DWORD PTR [rbp-159]
    lea rcx, [rbp-160]
    call RT_DDown
    mov DWORD PTR [rbp-180], eax
    jmp L566
L565:
    mov DWORD PTR [rbp-155], 99
L566:
L564:
    movsxd rax, DWORD PTR [rbp-155]
    cmp rax, 1
    jne L567
    movsxd rax, DWORD PTR [rbp-151]
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-181], al
    dec DWORD PTR RV_SP
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-80]
    mov ecx, 73
    cld
    rep movsb
    xor r8d, r8d
    mov edx, 1
    lea rcx, [rbp-160]
    call RT_DSet
L568:
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jle L569
    movsxd rax, DWORD PTR [rbp-4]
    and eax, 1
    test al, al
    jz L570
    lea rdx, [rbp-80]
    lea rcx, [rbp-160]
    call RT_DMul
L570:
    movsxd rax, DWORD PTR [rbp-4]
    mov eax, eax
    shr rax, 1
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jle L571
    movsxd rax, DWORD PTR RV_SP
    inc rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-192], rax
    mov rdx, QWORD PTR [rbp-192]
    lea rsi, [rbp-80]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
    movsxd rax, DWORD PTR RV_SP
    inc rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, rax
    lea rcx, [rbp-80]
    call RT_DMul
L571:
    jmp L568
L569:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-192], rax
    mov rdx, QWORD PTR [rbp-192]
    lea rsi, [rbp-160]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
    movzx eax, BYTE PTR [rbp-181]
    test al, al
    jz L572
    movsxd rax, DWORD PTR RV_SP
    inc rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-192], rax
    mov rdx, QWORD PTR [rbp-192]
    lea rsi, [rbp-160]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    xor r8d, r8d
    mov edx, 1
    call RT_DSet
    inc DWORD PTR RV_SP
    call CB_DDiv
L572:
    jmp L562
L567:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_DToDouble
    movsd QWORD PTR [rbp-176], xmm0
    dec DWORD PTR RV_SP
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_DToDouble
    movsd QWORD PTR [rbp-168], xmm0
    movsd xmm0, QWORD PTR [rbp-168]
    xorpd xmm1, xmm1
    ucomisd xmm0, xmm1
    ja L573
    movsd xmm0, QWORD PTR [rbp-168]
    xorpd xmm1, xmm1
    ucomisd xmm0, xmm1
    jae L574
    mov BYTE PTR RV_DivZero, 1
L574:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    xor r8d, r8d
    xor edx, edx
    call RT_DSet
    jmp L575
L573:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-192], rax
    mov DWORD PTR SYS__Line, 888
    mov DWORD PTR SYS__Line, 888
    movsd xmm0, QWORD PTR [rbp-168]
    call SYS_Ln
    movsd xmm1, QWORD PTR [rbp-176]
    mulsd xmm0, xmm1
    call SYS_Exp
    movapd xmm1, xmm0
    mov rcx, QWORD PTR [rbp-192]
    call RT_DFromDouble
L575:
L562:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DPow ENDP
)~~" },
{ "CB_DStore", R"~~(
CB_DStore PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 112
    .allocstack 112
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movzx eax, BYTE PTR RV_DivZero
    test al, al
    jz L577
    mov BYTE PTR [rbp-1], 1
    movsxd rax, DWORD PTR [rbp+32]
    and rax, 2
    movsxd rax, eax
    test rax, rax
    jne L578
    mov BYTE PTR [rbp-1], 0
L578:
    jmp L576
L577:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-80]
    mov ecx, 73
    cld
    rep movsb
    movsxd r9, DWORD PTR [rbp+32]
    mov r8, QWORD PTR [rbp+24]
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, [rbp-80]
    call RT_DStore
    mov BYTE PTR [rbp-1], al
L576:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_DStore ENDP
)~~" },
{ "CB_DDrop", R"~~(
CB_DDrop PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    dec DWORD PTR RV_SP
    mov BYTE PTR RV_DivZero, 0
L579:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DDrop ENDP
)~~" },
{ "CB_DZero", R"~~(
CB_DZero PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movzx eax, BYTE PTR RV_DivZero
    mov BYTE PTR [rbp-1], al
L580:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_DZero ENDP
)~~" },
{ "CB_DCmp", R"~~(
CB_DCmp PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    je L582
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test al, al
    jz L583
    mov DWORD PTR [rbp-4], 1
    jmp L584
L583:
    mov DWORD PTR [rbp-4], -1
L584:
    jmp L585
L582:
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_DAlign
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_DCmpAbs
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test al, al
    jz L586
    movsxd rax, DWORD PTR [rbp-8]
    neg rax
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
L586:
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rbp-4], eax
L585:
    movsxd rax, DWORD PTR RV_SP
    sub rax, 2
    movsxd rax, eax
    mov DWORD PTR RV_SP, eax
    mov BYTE PTR RV_DivZero, 0
L581:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_DCmp ENDP
)~~" },
{ "CB_DToInt", R"~~(
CB_DToInt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-21], al
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    test rax, rax
    jle L588
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-32]
    call RT_DDown
    mov DWORD PTR [rbp-20], eax
L588:
    mov QWORD PTR [rbp-16], 0
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+5]
    dec rax
    movsxd rax, eax
    cmp rax, 0
    jl L591
    mov DWORD PTR [rbp-20], eax
L589:
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 2
    jge L592
    mov rax, QWORD PTR [rbp-16]
    imul rax, rax, 1000000000
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*4+9]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    add rax, rcx
    mov QWORD PTR [rbp-16], rax
    jmp L593
L592:
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 2
    jne L594
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+17]
    mov ecx, 9
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
L594:
L593:
L590:
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 0
    je L591
    dec DWORD PTR [rbp-20]
    jmp L589
L591:
    movzx eax, BYTE PTR [rbp-21]
    test al, al
    jz L595
    mov rax, QWORD PTR [rbp-16]
    neg rax
    mov QWORD PTR [rbp-16], rax
L595:
    dec DWORD PTR RV_SP
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-8], rax
L587:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_DToInt ENDP
)~~" },
{ "CB_CmpStr", R"~~(
CB_CmpStr PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov DWORD PTR [rbp-4], 0
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp-12]
    cmp rax, rcx
    jle L597
    movsxd rax, DWORD PTR [rbp+40]
    mov DWORD PTR [rbp-12], eax
L597:
    movsxd rax, DWORD PTR [rbp-12]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L600
    mov DWORD PTR [rbp-8], eax
L598:
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    jge L601
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-16], eax
    jmp L602
L601:
    mov DWORD PTR [rbp-16], 32
L602:
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+40]
    cmp rax, rcx
    jge L603
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-20], eax
    jmp L604
L603:
    mov DWORD PTR [rbp-20], 32
L604:
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    cmp rax, rcx
    je L605
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    jmp L596
L605:
L599:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-32]
    je L600
    inc DWORD PTR [rbp-8]
    jmp L598
L600:
L596:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_CmpStr ENDP
)~~" },
{ "CB_CmpFill", R"~~(
CB_CmpFill PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov DWORD PTR [rbp-4], 0
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L609
    mov DWORD PTR [rbp-8], eax
L607:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-40], rax
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+40]
    test rcx, rcx
    jz E610
    cqo
    idiv rcx
    mov rax, rdx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-40]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    sub rax, rcx
    movsx rax, ax
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    je L611
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-4], eax
    jmp L606
L611:
L608:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    je L609
    inc DWORD PTR [rbp-8]
    jmp L607
L609:
L606:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
E610:
    mov ecx, 200
    mov edx, 941
    call SYS__RunErr
    int 3
CB_CmpFill ENDP
)~~" },
{ "RT_IsNum", R"~~(
RT_IsNum PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 1
    jl L613
    movzx eax, BYTE PTR [rbp+16]
    cmp rax, 5
    jg L613
    mov eax, 1
    jmp L614
L613:
    xor eax, eax
L614:
    mov BYTE PTR [rbp-1], al
L612:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IsNum ENDP
)~~" },
{ "CB_Cmp", R"~~(
CB_Cmp PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 400
    .allocstack 400
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    call RT_IsNum
    mov BYTE PTR [rbp-353], al
    mov rax, QWORD PTR [rbp+56]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    call RT_IsNum
    mov BYTE PTR [rbp-354], al
    movzx eax, BYTE PTR [rbp-353]
    test al, al
    jz L616
    movzx eax, BYTE PTR [rbp-354]
    test al, al
    jz L616
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call CB_DPush
    mov r8, QWORD PTR [rbp+56]
    movsxd rdx, DWORD PTR [rbp+48]
    mov rcx, QWORD PTR [rbp+40]
    call CB_DPush
    call CB_DCmp
    mov DWORD PTR [rbp-4], eax
    jmp L615
L616:
    movzx eax, BYTE PTR [rbp-353]
    test al, al
    jz L617
    mov rax, QWORD PTR [rbp+56]
    movzx eax, BYTE PTR [rax]
    cmp rax, 9
    je L617
    lea r9, [rbp-176]
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_NumText
    mov DWORD PTR [rbp+24], eax
    lea rax, [rbp-167]
    mov QWORD PTR [rbp+16], rax
L617:
    movzx eax, BYTE PTR [rbp-354]
    test al, al
    jz L618
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 9
    je L618
    lea r9, [rbp-352]
    mov r8, QWORD PTR [rbp+56]
    movsxd rdx, DWORD PTR [rbp+48]
    mov rcx, QWORD PTR [rbp+40]
    call RT_NumText
    mov DWORD PTR [rbp+48], eax
    lea rax, [rbp-343]
    mov QWORD PTR [rbp+40], rax
L618:
    movsxd r9, DWORD PTR [rbp+48]
    mov r8, QWORD PTR [rbp+40]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call CB_CmpStr
    mov DWORD PTR [rbp-4], eax
L615:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_Cmp ENDP
)~~" },
{ "CB_IsNumeric", R"~~(
CB_IsNumeric PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov BYTE PTR [rbp-1], 0
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 2
    je L621
    cmp rax, 4
    je L621
    cmp rax, 5
    je L621
    cmp rax, 3
    je L622
    cmp rax, 1
    je L623
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L626
    mov DWORD PTR [rbp-8], eax
L624:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 48
    jl L628
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 57
    jle L627
L628:
    jmp L619
L627:
L625:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-32]
    je L626
    inc DWORD PTR [rbp-8]
    jmp L624
L626:
    jmp L620
L621:
    jmp L620
L622:
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L631
    mov DWORD PTR [rbp-8], eax
L629:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp-12]
    mov eax, eax
    shr rax, 4
    movsxd rax, eax
    cmp rax, 9
    jle L632
    jmp L619
L632:
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, rcx
    jge L633
    movsxd rax, DWORD PTR [rbp-12]
    and rax, 15
    movsxd rax, eax
    cmp rax, 9
    jle L634
    jmp L619
L634:
    jmp L635
L633:
    movsxd rax, DWORD PTR [rbp-12]
    and rax, 15
    movsxd rax, eax
    cmp rax, 10
    jge L636
    jmp L619
L636:
L635:
L630:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-32]
    je L631
    inc DWORD PTR [rbp-8]
    jmp L629
L631:
    jmp L620
L623:
    mov DWORD PTR [rbp-16], 0
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 4
    movsx rax, ax
    test rax, rax
    je L637
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 2
    movsx rax, ax
    test rax, rax
    je L638
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    cmp rax, 43
    je L639
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    cmp rax, 45
    je L639
    jmp L619
L639:
    mov DWORD PTR [rbp-16], 1
    jmp L640
L638:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 43
    je L641
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 45
    je L641
    jmp L619
L641:
    dec DWORD PTR [rbp-20]
L640:
L637:
    movsxd rax, DWORD PTR [rbp-20]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-32]
    jg L644
    mov DWORD PTR [rbp-8], eax
L642:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 48
    jl L646
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 57
    jle L645
L646:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    je L648
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 4
    movsx rax, ax
    test rax, rax
    je L647
L648:
    jmp L619
L647:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 2
    movsx rax, ax
    test rax, rax
    je L649
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    je L649
    jmp L619
L649:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 2
    movsx rax, ax
    test rax, rax
    jne L650
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-20]
    cmp rax, rcx
    je L650
    jmp L619
L650:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 112
    jl L652
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 121
    jle L651
L652:
    jmp L619
L651:
L645:
L643:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-32]
    je L644
    inc DWORD PTR [rbp-8]
    jmp L642
L644:
L620:
    mov BYTE PTR [rbp-1], 1
L619:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_IsNumeric ENDP
)~~" },
{ "CB_InClass", R"~~(
CB_InClass PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov BYTE PTR [rbp-1], 0
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L656
    mov DWORD PTR [rbp-8], eax
L654:
    mov DWORD PTR [rbp-12], 0
L657:
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp+40]
    cmp rax, rcx
    jge L658
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    cmp rax, rcx
    je L658
    inc DWORD PTR [rbp-12]
    jmp L657
L658:
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp+40]
    cmp rax, rcx
    jne L659
    jmp L653
L659:
L655:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    je L656
    inc DWORD PTR [rbp-8]
    jmp L654
L656:
    mov BYTE PTR [rbp-1], 1
L653:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_InClass ENDP
)~~" },
{ "CB_IsAlpha", R"~~(
CB_IsAlpha PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov BYTE PTR [rbp-1], 0
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L663
    mov DWORD PTR [rbp-8], eax
L661:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 32
    sete al
    movzx eax, al
    mov BYTE PTR [rbp-13], al
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 2
    je L664
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 65
    jl L664
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 90
    jg L664
    mov BYTE PTR [rbp-13], 1
L664:
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 1
    je L665
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 97
    jl L665
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 122
    jg L665
    mov BYTE PTR [rbp-13], 1
L665:
    movzx eax, BYTE PTR [rbp-13]
    test al, al
    jnz L666
    jmp L660
L666:
L662:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    je L663
    inc DWORD PTR [rbp-8]
    jmp L661
L663:
    mov BYTE PTR [rbp-1], 1
L660:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_IsAlpha ENDP
)~~" },
{ "RT_DispNum", R"~~(
RT_DispNum PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 752
    .allocstack 752
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    lea r9, [rbp-176]
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_GetDig
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+2]
    mov DWORD PTR [rbp-188], eax
    mov rax, QWORD PTR [rbp+32]
    movsx rax, BYTE PTR [rax+3]
    mov DWORD PTR [rbp-192], eax
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 4
    je L669
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 5
    jne L668
L669:
    movzx eax, BYTE PTR [rbp-168]
    test al, al
    jz L670
    lea rcx, RC_S_16
    call RT_Say
L670:
    mov DWORD PTR [rbp-180], 0
L671:
    movsxd rax, DWORD PTR [rbp-176]
    dec rax
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-172]
    sub rax, rcx
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-180]
    cmp rax, rcx
    jge L672
    movsxd rax, DWORD PTR [rbp-180]
    lea rax, [rbp+rax-167]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L672
    inc DWORD PTR [rbp-180]
    jmp L671
L672:
    movsxd rax, DWORD PTR [rbp-176]
    dec rax
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-172]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-184], eax
    movsxd rax, DWORD PTR [rbp-184]
    test rax, rax
    jge L673
    lea rcx, RC_S_17
    call RT_Say
L673:
L674:
    movsxd rax, DWORD PTR [rbp-180]
    movsxd rcx, DWORD PTR [rbp-184]
    cmp rax, rcx
    jg L675
    movsxd rax, DWORD PTR [rbp-180]
    lea rax, [rbp+rax-167]
    movzx eax, BYTE PTR [rax]
    add rax, 48
    movsx rax, ax
    movzx eax, al
    mov BYTE PTR [rbp-456], 1
    mov BYTE PTR [rbp-455], al
    lea rax, [rbp-456]
    mov rcx, rax
    call RT_Say
    inc DWORD PTR [rbp-180]
    jmp L674
L675:
    movsxd rax, DWORD PTR [rbp-172]
    test rax, rax
    jle L676
    movzx eax, BYTE PTR RV_DecPt
    mov BYTE PTR [rbp-456], 1
    mov BYTE PTR [rbp-455], al
    lea rax, [rbp-456]
    mov rcx, rax
    call RT_Say
    movsxd rax, DWORD PTR [rbp-172]
    dec rax
    movsxd rax, eax
    cmp rax, 0
    jl L679
    mov DWORD PTR [rbp-180], eax
L677:
    movsxd rax, DWORD PTR [rbp-180]
    movsxd rcx, DWORD PTR [rbp-172]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    lea rcx, [rbp-176]
    call RT_DigAt
    add rax, 48
    movsxd rax, eax
    movzx eax, al
    mov BYTE PTR [rbp-456], 1
    mov BYTE PTR [rbp-455], al
    lea rax, [rbp-456]
    mov rcx, rax
    call RT_Say
L678:
    movsxd rax, DWORD PTR [rbp-180]
    cmp rax, 0
    je L679
    dec DWORD PTR [rbp-180]
    jmp L677
L679:
L676:
    jmp L667
L668:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 32
    movsx rax, ax
    test rax, rax
    je L680
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax+4]
    cmp rax, 1
    je L682
    cmp rax, 2
    je L683
    cmp rax, 4
    je L684
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    je L685
    mov DWORD PTR [rbp-188], 19
    jmp L686
L685:
    mov DWORD PTR [rbp-188], 20
L686:
    jmp L681
L682:
    mov DWORD PTR [rbp-188], 3
    jmp L681
L683:
    mov DWORD PTR [rbp-188], 5
    jmp L681
L684:
    mov DWORD PTR [rbp-188], 10
L681:
L680:
    mov BYTE PTR [rbp-448], 0
    movsxd rax, DWORD PTR [rbp-188]
    dec rax
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-192]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-184], eax
    movsxd rax, DWORD PTR [rbp-192]
    test rax, rax
    jge L687
    movsxd rax, DWORD PTR [rbp-188]
    movsxd rcx, DWORD PTR [rbp-192]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-188], eax
L687:
    movsxd rax, DWORD PTR [rbp-192]
    movsxd rcx, DWORD PTR [rbp-188]
    cmp rax, rcx
    jle L688
    movsxd rax, DWORD PTR [rbp-192]
    mov DWORD PTR [rbp-188], eax
    mov DWORD PTR [rbp-184], -1
L688:
    movsxd rax, DWORD PTR [rbp-188]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-456], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-456]
    jg L691
    mov DWORD PTR [rbp-180], eax
L689:
    movsxd rax, DWORD PTR [rbp-192]
    test rax, rax
    jle L692
    movsxd rax, DWORD PTR [rbp-184]
    movsxd rcx, DWORD PTR [rbp-180]
    sub rax, rcx
    movsxd rax, eax
    cmp rax, -1
    jne L692
    mov r8d, 255
    lea rdx, [rbp-448]
    lea rcx, [rbp-712]
    call SYS__SAssign
    movzx edx, BYTE PTR RV_DecPt
    lea rcx, [rbp-712]
    call SYS__SAppendC
    lea rax, [rbp-712]
    mov rdx, rax
    mov r8d, 255
    lea rcx, [rbp-448]
    call SYS__SAssign
L692:
    lea rax, [rbp-448]
    mov QWORD PTR [rbp-464], rax
    mov r8d, 255
    lea rdx, [rbp-448]
    lea rcx, [rbp-720]
    call SYS__SAssign
    movsxd rax, DWORD PTR [rbp-184]
    movsxd rcx, DWORD PTR [rbp-180]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    lea rcx, [rbp-176]
    call RT_DigAt
    add rax, 48
    movsxd rax, eax
    movzx eax, al
    mov rdx, rax
    lea rcx, [rbp-720]
    call SYS__SAppendC
    lea rax, [rbp-720]
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-464]
    call SYS__SAssign
L690:
    movsxd rax, DWORD PTR [rbp-180]
    cmp rax, QWORD PTR [rbp-456]
    je L691
    inc DWORD PTR [rbp-180]
    jmp L689
L691:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 1
    movsx rax, ax
    test rax, rax
    je L693
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 4
    movsx rax, ax
    test rax, rax
    je L694
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 2
    movsx rax, ax
    test rax, rax
    jne L694
    movzx eax, BYTE PTR [rbp-168]
    test al, al
    jz L695
    mov r8d, 255
    lea rdx, [rbp-448]
    lea rcx, [rbp-704]
    call SYS__SAssign
    lea rdx, RC_S_16
    lea rcx, [rbp-704]
    call SYS__SAppend
    lea rax, [rbp-704]
    mov rdx, rax
    mov r8d, 255
    lea rcx, [rbp-448]
    call SYS__SAssign
    jmp L696
L695:
    mov r8d, 255
    lea rdx, [rbp-448]
    lea rcx, [rbp-704]
    call SYS__SAssign
    lea rdx, RC_S_18
    lea rcx, [rbp-704]
    call SYS__SAppend
    lea rax, [rbp-704]
    mov rdx, rax
    mov r8d, 255
    lea rcx, [rbp-448]
    call SYS__SAssign
L696:
    jmp L697
L694:
    movzx eax, BYTE PTR [rbp-168]
    test al, al
    jz L698
    mov r8d, 255
    lea rdx, RC_S_16
    lea rcx, [rbp-704]
    call SYS__SAssign
    lea rdx, [rbp-448]
    lea rcx, [rbp-704]
    call SYS__SAppend
    lea rax, [rbp-704]
    mov rdx, rax
    mov r8d, 255
    lea rcx, [rbp-448]
    call SYS__SAssign
    jmp L699
L698:
    mov r8d, 255
    lea rdx, RC_S_18
    lea rcx, [rbp-704]
    call SYS__SAssign
    lea rdx, [rbp-448]
    lea rcx, [rbp-704]
    call SYS__SAppend
    lea rax, [rbp-704]
    mov rdx, rax
    mov r8d, 255
    lea rcx, [rbp-448]
    call SYS__SAssign
L699:
L697:
L693:
    lea rcx, [rbp-448]
    call RT_Say
L667:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DispNum ENDP
)~~" },
{ "CB_Display", R"~~(
CB_Display PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    call RT_IsNum
    test al, al
    jz L701
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DispNum
    jmp L702
L701:
    movsxd r8, DWORD PTR [rbp+24]
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, SYS_Output
    call SYS__PutBuf
L702:
L700:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Display ENDP
)~~" },
{ "CB_DispLn", R"~~(
CB_DispLn PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    lea rcx, SYS_Output
    call SYS__WLn
    lea rcx, SYS_Output
    call SYS__WEnd
L703:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DispLn ENDP
)~~" },
{ "CB_DispEnd", R"~~(
CB_DispEnd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    lea rcx, SYS_Output
    call SYS__WEnd
L704:
    lea rsp, [rbp]
    pop rbp
    ret
CB_DispEnd ENDP
)~~" },
{ "RT_ReadLine", R"~~(
RT_ReadLine PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov DWORD PTR RV_LineLen, 0
L706:
    lea rcx, SYS_Input
    call SYS__Fill4
    test al, al
    jz L707
    lea rcx, SYS_Input
    call SYS__RChar
    mov BYTE PTR [rbp-1], al
    movzx eax, BYTE PTR [rbp-1]
    cmp rax, 10
    jne L708
    jmp L707
L708:
    movzx eax, BYTE PTR [rbp-1]
    cmp rax, 13
    jne L709
    lea rcx, SYS_Input
    call SYS__Peek
    cmp rax, 10
    jne L710
    lea rcx, SYS_Input
    call SYS__RChar
    mov BYTE PTR [rbp-1], al
L710:
    jmp L707
L709:
    movsxd rax, DWORD PTR RV_LineLen
    cmp rax, 8192
    jge L711
    movsxd rax, DWORD PTR RV_LineLen
    lea rcx, RV_LineBuf
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-16], rax
    movzx eax, BYTE PTR [rbp-1]
    mov rdx, QWORD PTR [rbp-16]
    mov BYTE PTR [rdx], al
    inc DWORD PTR RV_LineLen
L711:
    jmp L706
L707:
L705:
    lea rsp, [rbp]
    pop rbp
    ret
RT_ReadLine ENDP
)~~" },
{ "CB_Accept", R"~~(
CB_Accept PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    lea rcx, SYS_Output
    call SYS__Flush
    call RT_ReadLine
    mov BYTE PTR [rbp-24], 0
    mov BYTE PTR [rbp-23], 0
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rsp+40], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+16]
    lea r8, [rbp-24]
    movsxd rdx, DWORD PTR RV_LineLen
    lea rcx, RV_LineBuf
    call CB_Move
L712:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Accept ENDP
)~~" },
{ "RT_Put2", R"~~(
RT_Put2 PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp+32]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 48
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-8]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp+24]
    inc rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-8]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+32]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 48
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-16]
    mov BYTE PTR [rdx], al
L713:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Put2 ENDP
)~~" },
{ "RT_DayOfYear", R"~~(
RT_DayOfYear PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rax, DWORD PTR [rbp+24]
    lea rcx, RV_Before$1
    lea rax, [rcx+rax*2-2]
    movsx rax, WORD PTR [rax]
    movsxd rcx, DWORD PTR [rbp+32]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 2
    jle L715
    movsxd rax, DWORD PTR [rbp+16]
    mov ecx, 4
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    test rax, rax
    jne L715
    movsxd rax, DWORD PTR [rbp+16]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    test rax, rax
    jne L716
    movsxd rax, DWORD PTR [rbp+16]
    mov ecx, 400
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    test rax, rax
    jne L715
L716:
    inc DWORD PTR [rbp-8]
L715:
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rbp-4], eax
L714:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_DayOfYear ENDP
)~~" },
{ "CB_AcceptFrom", R"~~(
CB_AcceptFrom PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 928
    .allocstack 928
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    lea rcx, [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call GetLocalTime
    ldmxcsr DWORD PTR SYS__MxOn
    mov DWORD PTR [rbp-52], 0
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 0
    je L719
    cmp rax, 1
    je L720
    cmp rax, 2
    je L721
    cmp rax, 3
    je L721
    cmp rax, 4
    je L722
    cmp rax, 5
    je L723
    jmp L718
L719:
    movzx eax, WORD PTR [rbp-16]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, edx
    movzx eax, ax
    mov r8, rax
    xor edx, edx
    lea rcx, [rbp-48]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-14]
    mov edx, 2
    lea rcx, [rbp-48]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-10]
    mov edx, 4
    lea rcx, [rbp-48]
    call RT_Put2
    mov DWORD PTR [rbp-52], 6
    jmp L718
L720:
    movzx eax, WORD PTR [rbp-16]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, eax
    movzx eax, ax
    mov r8, rax
    xor edx, edx
    lea rcx, [rbp-48]
    call RT_Put2
    movzx eax, WORD PTR [rbp-16]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, edx
    movzx eax, ax
    mov r8, rax
    mov edx, 2
    lea rcx, [rbp-48]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-14]
    mov edx, 4
    lea rcx, [rbp-48]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-10]
    mov edx, 6
    lea rcx, [rbp-48]
    call RT_Put2
    mov DWORD PTR [rbp-52], 8
    jmp L718
L721:
    movzx r8d, WORD PTR [rbp-10]
    movzx edx, WORD PTR [rbp-14]
    movzx ecx, WORD PTR [rbp-16]
    call RT_DayOfYear
    mov DWORD PTR [rbp-56], eax
    mov DWORD PTR [rbp-52], 0
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 3
    jne L724
    movzx eax, WORD PTR [rbp-16]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, eax
    movzx eax, ax
    mov r8, rax
    xor edx, edx
    lea rcx, [rbp-48]
    call RT_Put2
    mov DWORD PTR [rbp-52], 2
L724:
    movzx eax, WORD PTR [rbp-16]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, edx
    movzx eax, ax
    mov r8, rax
    movsxd rdx, DWORD PTR [rbp-52]
    lea rcx, [rbp-48]
    call RT_Put2
    movsxd rax, DWORD PTR [rbp-52]
    add rax, 2
    movsxd rax, eax
    lea rax, [rbp+rax-48]
    mov QWORD PTR [rbp-344], rax
    movsxd rax, DWORD PTR [rbp-56]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov rcx, rax
    mov eax, 48
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-344]
    mov BYTE PTR [rdx], al
    movsxd rax, DWORD PTR [rbp-52]
    add rax, 3
    movsxd rax, eax
    mov QWORD PTR [rbp-344], rax
    movsxd rax, DWORD PTR [rbp-56]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-344]
    lea rcx, [rbp-48]
    call RT_Put2
    movsxd rax, DWORD PTR [rbp-52]
    add rax, 5
    movsxd rax, eax
    mov DWORD PTR [rbp-52], eax
    jmp L718
L722:
    movzx r8d, WORD PTR [rbp-8]
    xor edx, edx
    lea rcx, [rbp-48]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-6]
    mov edx, 2
    lea rcx, [rbp-48]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-4]
    mov edx, 4
    lea rcx, [rbp-48]
    call RT_Put2
    movzx eax, WORD PTR [rbp-2]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, eax
    movzx eax, ax
    mov r8, rax
    mov edx, 6
    lea rcx, [rbp-48]
    call RT_Put2
    mov DWORD PTR [rbp-52], 8
    jmp L718
L723:
    movzx eax, WORD PTR [rbp-12]
    mov DWORD PTR [rbp-56], eax
    movsxd rax, DWORD PTR [rbp-56]
    test rax, rax
    jne L725
    mov DWORD PTR [rbp-56], 7
L725:
    mov eax, 48
    movsxd rcx, DWORD PTR [rbp-56]
    add rax, rcx
    movsxd rax, eax
    mov BYTE PTR [rbp-48], al
    mov DWORD PTR [rbp-52], 1
L718:
    mov BYTE PTR [rbp-80], 0
    mov BYTE PTR [rbp-79], 0
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 6
    jne L726
    mov BYTE PTR [rbp-336], 0
    mov eax, 1
    mov QWORD PTR [rbp-344], rax
    call SYS_ParamCount
    mov QWORD PTR [rbp-352], rax
    mov rax, QWORD PTR [rbp-344]
    cmp rax, QWORD PTR [rbp-352]
    jg L729
    mov DWORD PTR [rbp-56], eax
L727:
    movsxd rax, DWORD PTR [rbp-56]
    cmp rax, 1
    jle L730
    mov r8d, 255
    lea rdx, [rbp-336]
    lea rcx, [rbp-608]
    call SYS__SAssign
    lea rdx, RC_S_19
    lea rcx, [rbp-608]
    call SYS__SAppend
    lea rax, [rbp-608]
    mov rdx, rax
    mov r8d, 255
    lea rcx, [rbp-336]
    call SYS__SAssign
L730:
    lea rax, [rbp-336]
    mov QWORD PTR [rbp-360], rax
    mov r8d, 255
    lea rdx, [rbp-336]
    lea rcx, [rbp-616]
    call SYS__SAssign
    movsxd rdx, DWORD PTR [rbp-56]
    lea rcx, [rbp-872]
    call SYS_ParamStr
    mov rdx, rax
    lea rcx, [rbp-616]
    call SYS__SAppend
    lea rax, [rbp-616]
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-360]
    call SYS__SAssign
L728:
    movsxd rax, DWORD PTR [rbp-56]
    cmp rax, QWORD PTR [rbp-352]
    je L729
    inc DWORD PTR [rbp-56]
    jmp L727
L729:
    movzx eax, BYTE PTR [rbp-336]
    mov rdx, rax
    mov rax, QWORD PTR [rbp+40]
    mov QWORD PTR [rsp+40], rax
    movsxd rax, DWORD PTR [rbp+32]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+24]
    lea r8, [rbp-80]
    lea rcx, [rbp-335]
    call CB_Move
    jmp L731
L726:
    mov rax, QWORD PTR [rbp+40]
    mov QWORD PTR [rsp+40], rax
    movsxd rax, DWORD PTR [rbp+32]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+24]
    lea r8, [rbp-80]
    movsxd rdx, DWORD PTR [rbp-52]
    lea rcx, [rbp-48]
    call CB_Move
L731:
L717:
    lea rsp, [rbp]
    pop rbp
    ret
CB_AcceptFrom ENDP
)~~" },
{ "CB_StrBegin", R"~~(
CB_StrBegin PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR RV_StD, rax
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR RV_StLen, eax
    movsxd rax, DWORD PTR [rbp+32]
    dec rax
    movsxd rax, eax
    mov DWORD PTR RV_StPos, eax
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 1
    jl L735
    movsxd rax, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    jle L733
L735:
    mov eax, 1
    jmp L734
L733:
    xor eax, eax
L734:
    mov BYTE PTR RV_StOver, al
L732:
    lea rsp, [rbp]
    pop rbp
    ret
CB_StrBegin ENDP
)~~" },
{ "RT_MatchAt", R"~~(
RT_MatchAt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov BYTE PTR [rbp-1], 0
    movsxd rax, DWORD PTR [rbp+48]
    test rax, rax
    jle L738
    movsxd rax, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+48]
    add rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp+32]
    cmp rax, rcx
    jle L737
L738:
    jmp L736
L737:
    movsxd rax, DWORD PTR [rbp+48]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L741
    mov DWORD PTR [rbp-8], eax
L739:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-8]
    add rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    cmp rax, rcx
    je L742
    jmp L736
L742:
L740:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-16]
    je L741
    inc DWORD PTR [rbp-8]
    jmp L739
L741:
    mov BYTE PTR [rbp-1], 1
L736:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
RT_MatchAt ENDP
)~~" },
{ "CB_StrAdd", R"~~(
CB_StrAdd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    movzx eax, BYTE PTR RV_StOver
    test al, al
    jz L744
    jmp L743
L744:
    movsxd rax, DWORD PTR [rbp+40]
    test rax, rax
    jle L745
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L748
    mov DWORD PTR [rbp-4], eax
L746:
    movsxd rax, DWORD PTR [rbp+40]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+32]
    movsxd r8, DWORD PTR [rbp+24]
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp+16]
    call RT_MatchAt
    test al, al
    jz L749
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rbp+24], eax
    jmp L748
L749:
L747:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L748
    inc DWORD PTR [rbp-4]
    jmp L746
L748:
L745:
    movsxd rax, DWORD PTR RV_StPos
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR RV_StLen
    cmp rax, rcx
    jle L750
    movsxd rax, DWORD PTR RV_StLen
    movsxd rcx, DWORD PTR RV_StPos
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp+24], eax
    mov BYTE PTR RV_StOver, 1
L750:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    movsxd rdx, DWORD PTR RV_StPos
    mov rcx, QWORD PTR RV_StD
    call RT_At
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp-16]
    call SYS__Move
    movsxd rax, DWORD PTR RV_StPos
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR RV_StPos, eax
L743:
    lea rsp, [rbp]
    pop rbp
    ret
CB_StrAdd ENDP
)~~" },
{ "CB_StrPtr", R"~~(
CB_StrPtr PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR RV_StPos
    inc rax
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L751:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_StrPtr ENDP
)~~" },
{ "CB_StrOver", R"~~(
CB_StrOver PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movzx eax, BYTE PTR RV_StOver
    mov BYTE PTR [rbp-1], al
L752:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_StrOver ENDP
)~~" },
{ "CB_UnBegin", R"~~(
CB_UnBegin PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR RV_UnS, rax
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR RV_UnLen, eax
    movsxd rax, DWORD PTR [rbp+32]
    dec rax
    movsxd rax, eax
    mov DWORD PTR RV_UnPos, eax
    mov DWORD PTR RV_UnNDel, 0
    mov DWORD PTR RV_UnTally, 0
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 1
    jl L756
    movsxd rax, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    jle L754
L756:
    mov eax, 1
    jmp L755
L754:
    xor eax, eax
L755:
    mov BYTE PTR RV_StOver, al
    mov BYTE PTR RV_SpaceDesc, 0
    mov BYTE PTR RV_SpaceDesc+1, 0
L753:
    lea rsp, [rbp]
    pop rbp
    ret
CB_UnBegin ENDP
)~~" },
{ "CB_UnDelim", R"~~(
CB_UnDelim PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rax, DWORD PTR RV_UnNDel
    cmp rax, 16
    jge L758
    movsxd rax, DWORD PTR RV_UnNDel
    lea rcx, RV_UnDel
    lea rax, [rcx+rax*8]
    mov rdx, rax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rdx], rax
    movsxd rax, DWORD PTR RV_UnNDel
    lea rcx, RV_UnDelL
    lea rax, [rcx+rax*4]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rdx], eax
    movsxd rax, DWORD PTR RV_UnNDel
    lea rcx, RV_UnAll
    lea rax, [rcx+rax]
    mov rdx, rax
    movzx eax, BYTE PTR [rbp+32]
    mov BYTE PTR [rdx], al
    inc DWORD PTR RV_UnNDel
L758:
L757:
    lea rsp, [rbp]
    pop rbp
    ret
CB_UnDelim ENDP
)~~" },
{ "CB_UnInto", R"~~(
CB_UnInto PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov BYTE PTR [rbp-1], 0
    movzx eax, BYTE PTR RV_StOver
    test al, al
    jnz L761
    movsxd rax, DWORD PTR RV_UnPos
    movsxd rcx, DWORD PTR RV_UnLen
    cmp rax, rcx
    jl L760
L761:
    jmp L759
L760:
    mov BYTE PTR [rbp-1], 1
    movsxd rax, DWORD PTR RV_UnPos
    mov DWORD PTR [rbp-16], eax
    mov DWORD PTR RV_UnHit, -1
    movsxd rax, DWORD PTR RV_UnNDel
    test rax, rax
    jne L762
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rbp-12], eax
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 1
    jne L763
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax+1]
    and rax, 4
    movsx rax, ax
    test rax, rax
    je L764
    dec DWORD PTR [rbp-12]
L764:
L763:
    movsxd rax, DWORD PTR RV_UnPos
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR RV_UnLen
    cmp rax, rcx
    jle L765
    movsxd rax, DWORD PTR RV_UnLen
    movsxd rcx, DWORD PTR RV_UnPos
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
L765:
    movsxd rax, DWORD PTR RV_UnPos
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR RV_UnPos, eax
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR RV_UnCnt, eax
    jmp L766
L762:
    movsxd rax, DWORD PTR RV_UnPos
    mov DWORD PTR [rbp-8], eax
L767:
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR RV_UnLen
    cmp rax, rcx
    jge L768
    movsxd rax, DWORD PTR RV_UnHit
    test rax, rax
    jge L768
    movsxd rax, DWORD PTR RV_UnNDel
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L771
    mov DWORD PTR [rbp-12], eax
L769:
    movsxd rax, DWORD PTR RV_UnHit
    test rax, rax
    jge L772
    movsxd rax, DWORD PTR [rbp-12]
    lea rcx, RV_UnDel
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-12]
    lea rcx, RV_UnDelL
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp-32]
    movsxd r8, DWORD PTR RV_UnLen
    movsxd rdx, DWORD PTR [rbp-8]
    mov rcx, QWORD PTR RV_UnS
    call RT_MatchAt
    test al, al
    jz L772
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR RV_UnHit, eax
L772:
L770:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-24]
    je L771
    inc DWORD PTR [rbp-12]
    jmp L769
L771:
    movsxd rax, DWORD PTR RV_UnHit
    test rax, rax
    jge L773
    inc DWORD PTR [rbp-8]
L773:
    jmp L767
L768:
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-16]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR RV_UnCnt, eax
    movsxd rax, DWORD PTR RV_UnHit
    test rax, rax
    jl L774
    movsxd rax, DWORD PTR RV_UnHit
    lea rcx, RV_UnDelL
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR RV_UnHit
    lea rcx, RV_UnAll
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test al, al
    jz L775
L776:
    movsxd rax, DWORD PTR RV_UnHit
    lea rcx, RV_UnDel
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR RV_UnHit
    lea rcx, RV_UnDelL
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp-24]
    movsxd r8, DWORD PTR RV_UnLen
    movsxd rdx, DWORD PTR [rbp-8]
    mov rcx, QWORD PTR RV_UnS
    call RT_MatchAt
    test al, al
    jz L777
    movsxd rax, DWORD PTR RV_UnHit
    lea rcx, RV_UnDelL
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    jmp L776
L777:
L775:
L774:
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR RV_UnPos, eax
L766:
    movsxd rax, DWORD PTR RV_UnCnt
    test rax, rax
    jle L778
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR RV_UnS
    call RT_At
    mov rcx, rax
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rsp+40], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+16]
    lea r8, RV_SpaceDesc
    movsxd rdx, DWORD PTR RV_UnCnt
    call CB_Move
    jmp L779
L778:
    mov rax, QWORD PTR [rbp+32]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    call RT_IsNum
    test al, al
    jz L780
    xor edx, edx
    mov rcx, QWORD PTR RV_UnS
    call RT_At
    mov rcx, rax
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rsp+40], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+16]
    lea r8, RV_SpaceDesc
    xor edx, edx
    call CB_Move
    jmp L781
L780:
    mov r8d, 32
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call SYS__Fill
L781:
L779:
    inc DWORD PTR RV_UnTally
L759:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_UnInto ENDP
)~~" },
{ "CB_UnDelIn", R"~~(
CB_UnDelIn PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rax, DWORD PTR RV_UnHit
    test rax, rax
    jl L783
    movsxd rax, DWORD PTR RV_UnHit
    lea rcx, RV_UnDel
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR RV_UnHit
    lea rcx, RV_UnDelL
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rsp+40], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+16]
    lea r8, RV_SpaceDesc
    mov rcx, QWORD PTR [rbp-8]
    call CB_Move
    jmp L784
L783:
    mov r8d, 32
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call SYS__Fill
L784:
L782:
    lea rsp, [rbp]
    pop rbp
    ret
CB_UnDelIn ENDP
)~~" },
{ "CB_UnCount", R"~~(
CB_UnCount PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR RV_UnCnt
    mov DWORD PTR [rbp-4], eax
L785:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_UnCount ENDP
)~~" },
{ "CB_UnTally", R"~~(
CB_UnTally PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR RV_UnTally
    mov DWORD PTR [rbp-4], eax
L786:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_UnTally ENDP
)~~" },
{ "CB_UnPtr", R"~~(
CB_UnPtr PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR RV_UnPos
    inc rax
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L787:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_UnPtr ENDP
)~~" },
{ "CB_UnOver", R"~~(
CB_UnOver PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movzx eax, BYTE PTR RV_StOver
    test al, al
    jnz L791
    movsxd rax, DWORD PTR RV_UnPos
    movsxd rcx, DWORD PTR RV_UnLen
    cmp rax, rcx
    jge L789
L791:
    mov eax, 1
    jmp L790
L789:
    xor eax, eax
L790:
    mov BYTE PTR [rbp-1], al
L788:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_UnOver ENDP
)~~" },
{ "CB_InBegin", R"~~(
CB_InBegin PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR RV_InP, rax
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR RV_InLen, eax
    movsxd rax, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR RV_InCap
    cmp rax, rcx
    jle L793
    mov rax, QWORD PTR RV_InMark
    test rax, rax
    je L794
    mov DWORD PTR SYS__Line, 1197
    mov rcx, QWORD PTR RV_InMark
    call SYS__FreeMem
L794:
    movsxd rax, DWORD PTR [rbp+24]
    add rax, 256
    movsxd rax, eax
    mov DWORD PTR RV_InCap, eax
    mov DWORD PTR SYS__Line, 1198
    movsxd rax, DWORD PTR RV_InCap
    imul rax, rax, 2
    movsxd rax, eax
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR RV_InMark, rax
L793:
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR RV_InMark
    call SYS__Fill
    mov rax, QWORD PTR RV_InMark
    movsxd rcx, DWORD PTR RV_InCap
    lea rax, [rax+rcx]
    mov QWORD PTR RV_InOrg, rax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR RV_InOrg
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp-8]
    call SYS_Move
L792:
    lea rsp, [rbp]
    pop rbp
    ret
CB_InBegin ENDP
)~~" },
{ "CB_InRange", R"~~(
CB_InRange PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov DWORD PTR RV_InLo, 0
    movsxd rax, DWORD PTR RV_InLen
    mov DWORD PTR RV_InHi, eax
L795:
    lea rsp, [rbp]
    pop rbp
    ret
CB_InRange ENDP
)~~" },
{ "CB_InBefore", R"~~(
CB_InBefore PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd rax, DWORD PTR RV_InLen
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L799
    mov DWORD PTR [rbp-4], eax
L797:
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+16]
    movsxd r8, DWORD PTR RV_InLen
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR RV_InOrg
    call RT_MatchAt
    test al, al
    jz L800
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR RV_InHi, eax
    jmp L796
L800:
L798:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L799
    inc DWORD PTR [rbp-4]
    jmp L797
L799:
L796:
    lea rsp, [rbp]
    pop rbp
    ret
CB_InBefore ENDP
)~~" },
{ "CB_InAfter", R"~~(
CB_InAfter PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd rax, DWORD PTR RV_InLen
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L804
    mov DWORD PTR [rbp-4], eax
L802:
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+16]
    movsxd r8, DWORD PTR RV_InLen
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR RV_InOrg
    call RT_MatchAt
    test al, al
    jz L805
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR RV_InLo, eax
    jmp L801
L805:
L803:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L804
    inc DWORD PTR [rbp-4]
    jmp L802
L804:
    movsxd rax, DWORD PTR RV_InLen
    mov DWORD PTR RV_InLo, eax
L801:
    lea rsp, [rbp]
    pop rbp
    ret
CB_InAfter ENDP
)~~" },
{ "RT_Free", R"~~(
RT_Free PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov BYTE PTR [rbp-1], 0
    movsxd rax, DWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, QWORD PTR [rbp-16]
    jg L809
    mov DWORD PTR [rbp-8], eax
L807:
    mov rax, QWORD PTR RV_InMark
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    je L810
    jmp L806
L810:
L808:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-16]
    je L809
    inc DWORD PTR [rbp-8]
    jmp L807
L809:
    mov BYTE PTR [rbp-1], 1
L806:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
RT_Free ENDP
)~~" },
{ "RT_Mark", R"~~(
RT_Mark PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L814
    mov DWORD PTR [rbp-4], eax
L812:
    mov rax, QWORD PTR RV_InMark
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 1
    mov rax, QWORD PTR [rbp+32]
    test rax, rax
    je L815
    mov rax, QWORD PTR RV_InP
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-32]
    mov BYTE PTR [rdx], al
L815:
L813:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L814
    inc DWORD PTR [rbp-4]
    jmp L812
L814:
L811:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Mark ENDP
)~~" },
{ "CB_InDo", R"~~(
CB_InDo PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov DWORD PTR [rbp-12], 0
    movsxd rax, DWORD PTR [rbp+16]
    test rax, rax
    jne L817
    movsxd rax, DWORD PTR RV_InHi
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR RV_InLo
    cmp rax, QWORD PTR [rbp-24]
    jg L820
    mov DWORD PTR [rbp-8], eax
L818:
    mov rax, QWORD PTR RV_InMark
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L821
    mov r8, QWORD PTR [rbp+40]
    mov edx, 1
    movsxd rcx, DWORD PTR [rbp-8]
    call RT_Mark
    inc DWORD PTR [rbp-12]
L821:
L819:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    je L820
    inc DWORD PTR [rbp-8]
    jmp L818
L820:
    jmp L822
L817:
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 4
    jne L823
    movsxd rax, DWORD PTR RV_InHi
    movsxd rcx, DWORD PTR [rbp+32]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
L824:
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR RV_InLo
    cmp rax, rcx
    jl L825
    movsxd rax, DWORD PTR [rbp+32]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+24]
    movsxd r8, DWORD PTR RV_InHi
    movsxd rdx, DWORD PTR [rbp-8]
    mov rcx, QWORD PTR RV_InP
    call RT_MatchAt
    test al, al
    jz L826
    movsxd rdx, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-8]
    call RT_Free
    test al, al
    jz L826
    mov r8, QWORD PTR [rbp+40]
    movsxd rdx, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-8]
    call RT_Mark
    inc DWORD PTR [rbp-12]
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+32]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    jmp L827
L826:
    jmp L825
L827:
    jmp L824
L825:
    jmp L828
L823:
    movsxd rax, DWORD PTR RV_InLo
    mov DWORD PTR [rbp-8], eax
L829:
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+32]
    add rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR RV_InHi
    cmp rax, rcx
    jg L830
    movsxd rax, DWORD PTR [rbp+32]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+24]
    movsxd r8, DWORD PTR RV_InHi
    movsxd rdx, DWORD PTR [rbp-8]
    mov rcx, QWORD PTR RV_InP
    call RT_MatchAt
    test al, al
    jz L831
    movsxd rdx, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-8]
    call RT_Free
    test al, al
    jz L831
    mov r8, QWORD PTR [rbp+40]
    movsxd rdx, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-8]
    call RT_Mark
    inc DWORD PTR [rbp-12]
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+32]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 3
    jne L832
    jmp L830
L832:
    jmp L833
L831:
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 2
    jne L834
    jmp L830
    jmp L835
L834:
    inc DWORD PTR [rbp-8]
L835:
L833:
    jmp L829
L830:
L828:
L822:
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-4], eax
L816:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_InDo ENDP
)~~" },
{ "CB_InConv", R"~~(
CB_InConv PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rax, DWORD PTR RV_InHi
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR RV_InLo
    cmp rax, QWORD PTR [rbp-16]
    jg L839
    mov DWORD PTR [rbp-4], eax
L837:
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L842
    mov DWORD PTR [rbp-8], eax
L840:
    mov rax, QWORD PTR RV_InP
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    cmp rax, rcx
    jne L843
    mov rax, QWORD PTR RV_InP
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-32]
    mov BYTE PTR [rdx], al
    jmp L842
L843:
L841:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    je L842
    inc DWORD PTR [rbp-8]
    jmp L840
L842:
L838:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L839
    inc DWORD PTR [rbp-4]
    jmp L837
L839:
L836:
    lea rsp, [rbp]
    pop rbp
    ret
CB_InConv ENDP
)~~" },
{ "RT_FnNew", R"~~(
RT_FnNew PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    movsxd rax, DWORD PTR RV_FnNext
    inc rax
    movsxd rax, eax
    and rax, 7
    movsxd rax, eax
    mov DWORD PTR RV_FnNext, eax
    movsxd rax, DWORD PTR RV_FnNext
    lea rcx, RV_FnCap
    lea rax, [rcx+rax*4]
    movsxd rax, DWORD PTR [rax]
    movsxd rcx, DWORD PTR [rbp+16]
    cmp rax, rcx
    jge L845
    movsxd rax, DWORD PTR RV_FnNext
    lea rcx, RV_FnBuf
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    test rax, rax
    je L846
    mov DWORD PTR SYS__Line, 1255
    movsxd rax, DWORD PTR RV_FnNext
    lea rcx, RV_FnBuf
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    call SYS__FreeMem
L846:
    movsxd rax, DWORD PTR RV_FnNext
    lea rcx, RV_FnCap
    lea rax, [rcx+rax*4]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+16]
    add rax, 64
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    movsxd rax, DWORD PTR RV_FnNext
    lea rcx, RV_FnBuf
    lea rax, [rcx+rax*8]
    mov QWORD PTR [rbp-16], rax
    mov DWORD PTR SYS__Line, 1256
    movsxd rax, DWORD PTR [rbp+16]
    add rax, 64
    movsxd rax, eax
    mov rcx, rax
    call SYS__GetMem
    mov rdx, QWORD PTR [rbp-16]
    mov QWORD PTR [rdx], rax
L845:
    movsxd rax, DWORD PTR [rbp+16]
    mov DWORD PTR RV_FnLen, eax
    movsxd rax, DWORD PTR RV_FnNext
    lea rcx, RV_FnBuf
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-8], rax
L844:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
RT_FnNew ENDP
)~~" },
{ "CB_FnLen", R"~~(
CB_FnLen PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR RV_FnLen
    mov DWORD PTR [rbp-4], eax
L847:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_FnLen ENDP
)~~" },
{ "CB_FnCase", R"~~(
CB_FnCase PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rcx, DWORD PTR [rbp+24]
    call RT_FnNew
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L851
    mov DWORD PTR [rbp-20], eax
L849:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-24], eax
    movsxd rax, DWORD PTR [rbp+32]
    test rax, rax
    jne L852
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, 97
    jl L852
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, 122
    jg L852
    movsxd rax, DWORD PTR [rbp-24]
    sub rax, 32
    movsxd rax, eax
    mov DWORD PTR [rbp-24], eax
L852:
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 1
    jne L853
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, 65
    jl L853
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, 90
    jg L853
    movsxd rax, DWORD PTR [rbp-24]
    add rax, 32
    movsxd rax, eax
    mov DWORD PTR [rbp-24], eax
L853:
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 2
    jne L854
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-40], rax
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-20]
    sub rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-40]
    lea rax, [rcx+rax]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
    jmp L855
L854:
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
L855:
L850:
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, QWORD PTR [rbp-32]
    je L851
    inc DWORD PTR [rbp-20]
    jmp L849
L851:
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-8], rax
L848:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_FnCase ENDP
)~~" },
{ "CB_FnTrim", R"~~(
CB_FnTrim PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov DWORD PTR [rbp-20], 0
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rbp-24], eax
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 1
    je L857
L858:
    movsxd rax, DWORD PTR [rbp-24]
    test rax, rax
    jle L859
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-24]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    jne L859
    dec DWORD PTR [rbp-24]
    jmp L858
L859:
L857:
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 2
    je L860
L861:
    movsxd rax, DWORD PTR [rbp-20]
    movsxd rcx, DWORD PTR [rbp-24]
    cmp rax, rcx
    jge L862
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    jne L862
    inc DWORD PTR [rbp-20]
    jmp L861
L862:
L860:
    movsxd rax, DWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp-20]
    sub rax, rcx
    movsxd rax, eax
    test rax, rax
    jne L863
    mov DWORD PTR [rbp-20], 0
    mov DWORD PTR [rbp-24], 1
    mov ecx, 1
    call RT_FnNew
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    mov BYTE PTR [rax], 32
    mov DWORD PTR RV_FnLen, 1
    jmp L864
L863:
    movsxd rax, DWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp-20]
    sub rax, rcx
    movsxd rax, eax
    mov rcx, rax
    call RT_FnNew
    mov QWORD PTR [rbp-16], rax
    movsxd rdx, DWORD PTR [rbp-20]
    mov rcx, QWORD PTR [rbp+16]
    call RT_At
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp-20]
    sub rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp-32]
    call SYS__Move
L864:
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-8], rax
L856:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_FnTrim ENDP
)~~" },
{ "CB_FnChar", R"~~(
CB_FnChar PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov ecx, 1
    call RT_FnNew
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    cmp rax, 1
    jl L867
    mov rax, QWORD PTR [rbp+16]
    cmp rax, 256
    jle L866
L867:
    mov rax, QWORD PTR [rbp-16]
    mov BYTE PTR [rax], 0
    jmp L868
L866:
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    dec rax
    mov rdx, QWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
L868:
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-8], rax
L865:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_FnChar ENDP
)~~" },
{ "CB_FnDate", R"~~(
CB_FnDate PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    lea rcx, [rbp-32]
    ldmxcsr DWORD PTR SYS__MxOff
    call GetLocalTime
    ldmxcsr DWORD PTR SYS__MxOn
    mov ecx, 21
    call RT_FnNew
    mov QWORD PTR [rbp-16], rax
    movzx eax, WORD PTR [rbp-32]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, eax
    movzx eax, ax
    mov r8, rax
    xor edx, edx
    mov rcx, QWORD PTR [rbp-16]
    call RT_Put2
    movzx eax, WORD PTR [rbp-32]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, edx
    movzx eax, ax
    mov r8, rax
    mov edx, 2
    mov rcx, QWORD PTR [rbp-16]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-30]
    mov edx, 4
    mov rcx, QWORD PTR [rbp-16]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-26]
    mov edx, 6
    mov rcx, QWORD PTR [rbp-16]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-24]
    mov edx, 8
    mov rcx, QWORD PTR [rbp-16]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-22]
    mov edx, 10
    mov rcx, QWORD PTR [rbp-16]
    call RT_Put2
    movzx r8d, WORD PTR [rbp-20]
    mov edx, 12
    mov rcx, QWORD PTR [rbp-16]
    call RT_Put2
    movzx eax, WORD PTR [rbp-18]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, eax
    movzx eax, ax
    mov r8, rax
    mov edx, 14
    mov rcx, QWORD PTR [rbp-16]
    call RT_Put2
    mov edx, 16
    mov rcx, QWORD PTR [rbp-16]
    call RT_At
    mov rcx, rax
    mov r8d, 48
    mov edx, 5
    call SYS__Fill
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-8], rax
L869:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_FnDate ENDP
)~~" },
{ "CB_CatBegin", R"~~(
CB_CatBegin PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR RV_CatP, 0
    mov DWORD PTR RV_CatN, 0
L870:
    lea rsp, [rbp]
    pop rbp
    ret
CB_CatBegin ENDP
)~~" },
{ "CB_CatAdd", R"~~(
CB_CatAdd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd rax, DWORD PTR RV_CatN
    mov DWORD PTR [rbp-20], eax
    mov rax, QWORD PTR RV_CatP
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp-20]
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR RV_CatN, eax
    mov DWORD PTR SYS__Line, 1304
    movsxd rax, DWORD PTR RV_CatN
    inc rax
    movsxd rax, eax
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp-20]
    test rax, rax
    jle L872
    movsxd r8, DWORD PTR [rbp-20]
    mov rdx, QWORD PTR [rbp-8]
    mov rcx, QWORD PTR [rbp-16]
    call SYS__Move
L872:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-32], rax
    movsxd rdx, DWORD PTR [rbp-20]
    mov rcx, QWORD PTR [rbp-8]
    call RT_At
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp-32]
    call SYS__Move
    mov rax, QWORD PTR [rbp-16]
    test rax, rax
    je L873
    mov DWORD PTR SYS__Line, 1307
    mov rcx, QWORD PTR [rbp-16]
    call SYS__FreeMem
L873:
    mov rax, QWORD PTR [rbp-8]
    mov QWORD PTR RV_CatP, rax
L871:
    lea rsp, [rbp]
    pop rbp
    ret
CB_CatAdd ENDP
)~~" },
{ "CB_CatEnd", R"~~(
CB_CatEnd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rcx, DWORD PTR RV_CatN
    call RT_FnNew
    mov QWORD PTR [rbp-16], rax
    movsxd r8, DWORD PTR RV_CatN
    mov rdx, QWORD PTR [rbp-16]
    mov rcx, QWORD PTR RV_CatP
    call SYS__Move
    mov rax, QWORD PTR RV_CatP
    test rax, rax
    je L875
    mov DWORD PTR SYS__Line, 1312
    mov rcx, QWORD PTR RV_CatP
    call SYS__FreeMem
L875:
    mov QWORD PTR RV_CatP, 0
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-8], rax
L874:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_CatEnd ENDP
)~~" },
{ "CB_DText", R"~~(
CB_DText PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 256
    .allocstack 256
    .endprolog
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, rax
    lea rcx, [rbp-184]
    call RT_DigFromDec
    dec DWORD PTR RV_SP
    mov DWORD PTR [rbp-196], 0
L877:
    movsxd rax, DWORD PTR [rbp-184]
    dec rax
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-180]
    sub rax, rcx
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-196]
    cmp rax, rcx
    jge L878
    movsxd rax, DWORD PTR [rbp-196]
    lea rax, [rbp+rax-175]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L878
    inc DWORD PTR [rbp-196]
    jmp L877
L878:
L879:
    movsxd rax, DWORD PTR [rbp-180]
    test rax, rax
    jle L880
    movsxd rax, DWORD PTR [rbp-184]
    cmp rax, 1
    jle L880
    movsxd rax, DWORD PTR [rbp-184]
    dec rax
    movsxd rax, eax
    lea rax, [rbp+rax-175]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L880
    dec DWORD PTR [rbp-184]
    dec DWORD PTR [rbp-180]
    jmp L879
L880:
    mov ecx, 200
    call RT_FnNew
    mov QWORD PTR [rbp-192], rax
    mov DWORD PTR [rbp-204], 0
    movzx eax, BYTE PTR [rbp-176]
    test al, al
    jz L881
    mov rax, QWORD PTR [rbp-192]
    mov BYTE PTR [rax], 45
    mov DWORD PTR [rbp-204], 1
L881:
    movsxd rax, DWORD PTR [rbp-184]
    dec rax
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-180]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-200], eax
    movsxd rax, DWORD PTR [rbp-200]
    test rax, rax
    jge L882
    mov rax, QWORD PTR [rbp-192]
    movsxd rcx, DWORD PTR [rbp-204]
    lea rax, [rax+rcx]
    mov BYTE PTR [rax], 48
    inc DWORD PTR [rbp-204]
L882:
L883:
    movsxd rax, DWORD PTR [rbp-196]
    movsxd rcx, DWORD PTR [rbp-200]
    cmp rax, rcx
    jg L884
    mov rax, QWORD PTR [rbp-192]
    movsxd rcx, DWORD PTR [rbp-204]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-216], rax
    movsxd rax, DWORD PTR [rbp-196]
    lea rax, [rbp+rax-175]
    movzx eax, BYTE PTR [rax]
    add rax, 48
    movsx rax, ax
    mov rdx, QWORD PTR [rbp-216]
    mov BYTE PTR [rdx], al
    inc DWORD PTR [rbp-204]
    inc DWORD PTR [rbp-196]
    jmp L883
L884:
    movsxd rax, DWORD PTR [rbp-180]
    test rax, rax
    jle L885
    mov rax, QWORD PTR [rbp-192]
    movsxd rcx, DWORD PTR [rbp-204]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-216], rax
    movzx eax, BYTE PTR RV_DecPt
    mov rdx, QWORD PTR [rbp-216]
    mov BYTE PTR [rdx], al
    inc DWORD PTR [rbp-204]
    movsxd rax, DWORD PTR [rbp-180]
    mov QWORD PTR [rbp-216], rax
    mov eax, 1
    cmp rax, QWORD PTR [rbp-216]
    jg L888
    mov DWORD PTR [rbp-196], eax
L886:
    mov rax, QWORD PTR [rbp-192]
    movsxd rcx, DWORD PTR [rbp-204]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-224], rax
    movsxd rax, DWORD PTR [rbp-196]
    neg rax
    movsxd rax, eax
    mov rdx, rax
    lea rcx, [rbp-184]
    call RT_DigAt
    add rax, 48
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-224]
    mov BYTE PTR [rdx], al
    inc DWORD PTR [rbp-204]
L887:
    movsxd rax, DWORD PTR [rbp-196]
    cmp rax, QWORD PTR [rbp-216]
    je L888
    inc DWORD PTR [rbp-196]
    jmp L886
L888:
L885:
    movsxd rax, DWORD PTR [rbp-204]
    mov DWORD PTR RV_FnLen, eax
    mov rax, QWORD PTR [rbp-192]
    mov QWORD PTR [rbp-8], rax
L876:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_DText ENDP
)~~" },
{ "RT_DInteger", R"~~(
RT_DInteger PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 208
    .allocstack 208
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    test rax, rax
    jg L890
    jmp L889
L890:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-165], al
    mov rax, QWORD PTR [rbp+16]
    mov rsi, rax
    lea rdi, [rbp-80]
    mov ecx, 73
    cld
    rep movsb
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-176], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+1]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-176]
    call RT_DDown
    mov DWORD PTR [rbp-164], eax
    movzx eax, BYTE PTR [rbp-165]
    test al, al
    jz L891
    mov rax, QWORD PTR [rbp+16]
    mov rsi, rax
    lea rdi, [rbp-160]
    mov ecx, 73
    cld
    rep movsb
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    setg al
    movzx eax, al
    mov BYTE PTR [rbp-160], al
    lea rdx, [rbp-80]
    lea rcx, [rbp-160]
    call RT_DAlign
    lea rdx, [rbp-80]
    lea rcx, [rbp-160]
    call RT_DCmpAbs
    test rax, rax
    je L892
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-176], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    setg al
    movzx eax, al
    mov rdx, QWORD PTR [rbp-176]
    mov BYTE PTR [rdx], al
    xor r8d, r8d
    mov rdx, -1
    lea rcx, [rbp-160]
    call RT_DSet
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    lea rdx, [rbp-160]
    call RT_DAdd
L892:
L891:
L889:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DInteger ENDP
)~~" },
{ "RT_IntOfDate", R"~~(
RT_IntOfDate PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rax, DWORD PTR [rbp+16]
    sub rax, 1601
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp-8]
    imul rax, rax, 365
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp-8]
    mov ecx, 4
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    add rax, rcx
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-8]
    mov ecx, 100
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    sub rax, rcx
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-8]
    mov ecx, 400
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    add rax, rcx
    movsxd rax, eax
    mov QWORD PTR [rbp-40], rax
    movsxd r8, DWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+16]
    call RT_DayOfYear
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L893:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IntOfDate ENDP
)~~" },
{ "RT_DateOfInt", R"~~(
RT_DateOfInt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+16]
    mov ecx, 366
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov rcx, rax
    mov eax, 1601
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
L895:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov r8d, 1
    mov edx, 1
    call RT_IntOfDate
    movsxd rcx, DWORD PTR [rbp+16]
    cmp rax, rcx
    jg L896
    mov rax, QWORD PTR [rbp+24]
    inc DWORD PTR [rax]
    jmp L895
L896:
    mov rax, QWORD PTR [rbp+32]
    mov DWORD PTR [rax], 12
L897:
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    mov r8d, 1
    mov rcx, QWORD PTR [rbp-16]
    call RT_IntOfDate
    movsxd rcx, DWORD PTR [rbp+16]
    cmp rax, rcx
    jle L898
    mov rax, QWORD PTR [rbp+32]
    dec DWORD PTR [rax]
    jmp L897
L898:
    mov rax, QWORD PTR [rbp+40]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+32]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    mov r8d, 1
    mov rcx, QWORD PTR [rbp-32]
    call RT_IntOfDate
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    sub rax, rcx
    movsxd rax, eax
    inc rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
L894:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DateOfInt ENDP
)~~" },
{ "CB_Fn1", R"~~(
CB_Fn1 PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 176
    .allocstack 176
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 1
    je L901
    cmp rax, 2
    je L902
    cmp rax, 3
    je L903
    cmp rax, 4
    je L904
    cmp rax, 20
    je L905
    cmp rax, 21
    je L906
    cmp rax, 22
    je L907
    cmp rax, 23
    je L908
    cmp rax, 24
    je L909
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_DToDouble
    movsd QWORD PTR [rbp-8], xmm0
    xorpd xmm0, xmm0
    movsd QWORD PTR [rbp-16], xmm0
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 5
    je L911
    cmp rax, 6
    je L912
    cmp rax, 7
    je L913
    cmp rax, 8
    je L914
    cmp rax, 9
    je L915
    cmp rax, 10
    je L916
    cmp rax, 11
    je L917
    cmp rax, 12
    je L918
    cmp rax, 13
    je L919
    cmp rax, 14
    je L920
    cmp rax, 15
    je L921
    jmp L910
L911:
    movsd xmm0, QWORD PTR [rbp-8]
    xorpd xmm1, xmm1
    ucomisd xmm0, xmm1
    jae L922
    mov BYTE PTR RV_DivZero, 1
    jmp L923
L922:
    mov DWORD PTR SYS__Line, 1378
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS_Sqrt
    movsd QWORD PTR [rbp-16], xmm0
L923:
    jmp L910
L912:
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS_Sin
    movsd QWORD PTR [rbp-16], xmm0
    jmp L910
L913:
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS_Cos
    movsd QWORD PTR [rbp-16], xmm0
    jmp L910
L914:
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS_Sin
    movsd QWORD PTR [rbp-128], xmm0
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS_Cos
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR [rbp-128]
    xorpd xmm2, xmm2
    ucomisd xmm1, xmm2
    je E924
    divsd xmm0, xmm1
    movsd QWORD PTR [rbp-16], xmm0
    jmp L910
L915:
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS_ArcTan
    movsd QWORD PTR [rbp-16], xmm0
    jmp L910
L916:
    movsd xmm0, QWORD PTR [rbp-8]
    movsd QWORD PTR [rbp-128], xmm0
    btr QWORD PTR [rbp-128], 63
    movsd xmm0, QWORD PTR [rbp-128]
    movsd xmm1, QWORD PTR RC_R_1
    ucomisd xmm0, xmm1
    jne L925
    movsd xmm0, QWORD PTR [rbp-8]
    movsd xmm1, QWORD PTR RC_R_2
    mulsd xmm0, xmm1
    movsd xmm1, QWORD PTR RC_R_3
    divsd xmm0, xmm1
    movsd QWORD PTR [rbp-16], xmm0
    jmp L926
L925:
    movsd xmm0, QWORD PTR [rbp-8]
    movsd QWORD PTR [rbp-128], xmm0
    mov DWORD PTR SYS__Line, 1381
    movsd xmm0, QWORD PTR [rbp-8]
    movsd xmm1, QWORD PTR [rbp-8]
    mulsd xmm0, xmm1
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR RC_R_1
    subsd xmm0, xmm1
    call SYS_Sqrt
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR [rbp-128]
    xorpd xmm2, xmm2
    ucomisd xmm1, xmm2
    je E927
    divsd xmm0, xmm1
    call SYS_ArcTan
    movsd QWORD PTR [rbp-16], xmm0
L926:
    jmp L910
L917:
    movsd xmm0, QWORD PTR [rbp-8]
    movsd xmm1, QWORD PTR RC_R_1
    ucomisd xmm0, xmm1
    jne L928
    xorpd xmm0, xmm0
    movsd QWORD PTR [rbp-16], xmm0
    jmp L929
L928:
    movsd xmm0, QWORD PTR [rbp-8]
    movsd xmm1, QWORD PTR RC_R_4
    ucomisd xmm0, xmm1
    jne L930
    movsd xmm0, QWORD PTR RC_R_2
    movsd QWORD PTR [rbp-16], xmm0
    jmp L931
L930:
    movsd xmm0, QWORD PTR RC_R_5
    movsd QWORD PTR [rbp-128], xmm0
    movsd xmm0, QWORD PTR [rbp-8]
    movsd QWORD PTR [rbp-136], xmm0
    mov DWORD PTR SYS__Line, 1382
    movsd xmm0, QWORD PTR [rbp-8]
    movsd xmm1, QWORD PTR [rbp-8]
    mulsd xmm0, xmm1
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR RC_R_1
    subsd xmm0, xmm1
    call SYS_Sqrt
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR [rbp-136]
    xorpd xmm2, xmm2
    ucomisd xmm1, xmm2
    je E932
    divsd xmm0, xmm1
    call SYS_ArcTan
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR [rbp-128]
    subsd xmm0, xmm1
    movsd QWORD PTR [rbp-16], xmm0
L931:
L929:
    jmp L910
L918:
    movsd xmm0, QWORD PTR [rbp-8]
    xorpd xmm1, xmm1
    ucomisd xmm0, xmm1
    ja L933
    mov BYTE PTR RV_DivZero, 1
    jmp L934
L933:
    mov DWORD PTR SYS__Line, 1383
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS_Ln
    movsd QWORD PTR [rbp-16], xmm0
L934:
    jmp L910
L919:
    movsd xmm0, QWORD PTR [rbp-8]
    xorpd xmm1, xmm1
    ucomisd xmm0, xmm1
    ja L935
    mov BYTE PTR RV_DivZero, 1
    jmp L936
L935:
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS__Log10
    movsd QWORD PTR [rbp-16], xmm0
L936:
    jmp L910
L920:
    mov DWORD PTR SYS__Line, 1385
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS_Exp
    movsd QWORD PTR [rbp-16], xmm0
    jmp L910
L921:
    movsd xmm0, QWORD PTR [rbp-8]
    movsd QWORD PTR [rbp-128], xmm0
    movsd xmm0, QWORD PTR [rbp-8]
    call SYS_Int
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR [rbp-128]
    ucomisd xmm0, xmm1
    jne L937
    mov DWORD PTR SYS__Line, 1386
    movsd xmm0, QWORD PTR [rbp-8]
    movsd QWORD PTR [rbp-128], xmm0
    mov DWORD PTR SYS__Line, 1386
    movsd xmm0, QWORD PTR RC_R_6
    call SYS_Ln
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR [rbp-128]
    mulsd xmm0, xmm1
    call SYS_Exp
    movsd QWORD PTR [rbp-16], xmm0
    jmp L938
L937:
    mov DWORD PTR SYS__Line, 1386
    movsd xmm0, QWORD PTR [rbp-8]
    movsd QWORD PTR [rbp-128], xmm0
    mov DWORD PTR SYS__Line, 1386
    movsd xmm0, QWORD PTR RC_R_6
    call SYS_Ln
    movapd xmm1, xmm0
    movsd xmm0, QWORD PTR [rbp-128]
    mulsd xmm0, xmm1
    call SYS_Exp
    movsd QWORD PTR [rbp-16], xmm0
L938:
L910:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    movsd xmm1, QWORD PTR [rbp-16]
    call RT_DFromDouble
    jmp L900
L901:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 0
    jmp L900
L902:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_DInteger
    jmp L900
L903:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    test rax, rax
    jle L939
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-128], rax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-128]
    call RT_DDown
    mov DWORD PTR [rbp-20], eax
L939:
    jmp L900
L904:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+1]
    test rax, rax
    jle L940
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-120]
    mov ecx, 73
    cld
    rep movsb
    movsxd rdx, DWORD PTR [rbp-119]
    lea rcx, [rbp-120]
    call RT_DDown
    mov DWORD PTR [rbp-20], eax
    movsxd rax, DWORD PTR [rbp-115]
    test rax, rax
    setg al
    movzx eax, al
    mov BYTE PTR [rbp-120], al
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test al, al
    jz L941
    mov BYTE PTR [rbp-120], 0
L941:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    lea rdx, [rbp-120]
    call RT_DAdd
    jmp L942
L940:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    xor r8d, r8d
    xor edx, edx
    call RT_DSet
L942:
    jmp L900
L905:
    call CB_DToInt
    mov QWORD PTR [rbp-40], rax
    xor edx, edx
    mov ecx, 1
    call CB_DInt
    mov rax, QWORD PTR [rbp-40]
    mov QWORD PTR [rbp-128], rax
    mov eax, 2
    cmp rax, QWORD PTR [rbp-128]
    jg L945
    mov DWORD PTR [rbp-20], eax
L943:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp-20]
    call RT_DMulSmall
L944:
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, QWORD PTR [rbp-128]
    je L945
    inc DWORD PTR [rbp-20]
    jmp L943
L945:
    jmp L900
L906:
    call CB_DToInt
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-40]
    mov ecx, 10000
    cqo
    idiv rcx
    mov DWORD PTR [rbp-24], eax
    mov rax, QWORD PTR [rbp-40]
    mov ecx, 100
    cqo
    idiv rcx
    mov ecx, 100
    cqo
    idiv rcx
    mov rax, rdx
    mov DWORD PTR [rbp-28], eax
    mov rax, QWORD PTR [rbp-40]
    mov ecx, 100
    cqo
    idiv rcx
    mov rax, rdx
    mov DWORD PTR [rbp-32], eax
    movsxd r8, DWORD PTR [rbp-32]
    movsxd rdx, DWORD PTR [rbp-28]
    movsxd rcx, DWORD PTR [rbp-24]
    call RT_IntOfDate
    mov rcx, rax
    xor edx, edx
    call CB_DInt
    jmp L900
L907:
    call CB_DToInt
    mov QWORD PTR [rbp-40], rax
    lea r9, [rbp-32]
    lea r8, [rbp-28]
    lea rdx, [rbp-24]
    mov rcx, QWORD PTR [rbp-40]
    call RT_DateOfInt
    movsxd rax, DWORD PT)~~" },
{ "CB_Fn1", R"~~(R [rbp-24]
    imul rax, rax, 10000
    mov QWORD PTR [rbp-128], rax
    movsxd rax, DWORD PTR [rbp-28]
    imul rax, rax, 100
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-128]
    add rax, rcx
    movsxd rcx, DWORD PTR [rbp-32]
    add rax, rcx
    mov rcx, rax
    xor edx, edx
    call CB_DInt
    jmp L900
L908:
    call CB_DToInt
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-40]
    mov ecx, 1000
    cqo
    idiv rcx
    mov DWORD PTR [rbp-24], eax
    mov r8d, 1
    mov edx, 1
    movsxd rcx, DWORD PTR [rbp-24]
    call RT_IntOfDate
    mov QWORD PTR [rbp-128], rax
    mov rax, QWORD PTR [rbp-40]
    mov ecx, 1000
    cqo
    idiv rcx
    mov rax, rdx
    mov rcx, rax
    mov rax, QWORD PTR [rbp-128]
    add rax, rcx
    dec rax
    mov rcx, rax
    xor edx, edx
    call CB_DInt
    jmp L900
L909:
    call CB_DToInt
    mov QWORD PTR [rbp-40], rax
    lea r9, [rbp-32]
    lea r8, [rbp-28]
    lea rdx, [rbp-24]
    mov rcx, QWORD PTR [rbp-40]
    call RT_DateOfInt
    movsxd rax, DWORD PTR [rbp-24]
    imul rax, rax, 1000
    mov QWORD PTR [rbp-128], rax
    movsxd r8, DWORD PTR [rbp-32]
    movsxd rdx, DWORD PTR [rbp-28]
    movsxd rcx, DWORD PTR [rbp-24]
    call RT_DayOfYear
    mov rcx, rax
    mov rax, QWORD PTR [rbp-128]
    add rax, rcx
    mov rcx, rax
    xor edx, edx
    call CB_DInt
L900:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_DNorm
L899:
    lea rsp, [rbp]
    pop rbp
    ret
E924:
    mov ecx, 200
    mov edx, 1379
    call SYS__RunErr
    int 3
E927:
    mov ecx, 200
    mov edx, 1381
    call SYS__RunErr
    int 3
E932:
    mov ecx, 200
    mov edx, 1382
    call SYS__RunErr
    int 3
CB_Fn1 ENDP
)~~" },
{ "CB_FnN", R"~~(
CB_FnN PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 320
    .allocstack 320
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd rax, DWORD PTR RV_SP
    movsxd rcx, DWORD PTR [rbp+24]
    sub rax, rcx
    movsxd rax, eax
    inc rax
    movsxd rax, eax
    mov DWORD PTR [rbp-252], eax
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 0
    je L948
    cmp rax, 1
    je L948
    cmp rax, 6
    je L948
    cmp rax, 7
    je L948
    cmp rax, 2
    je L949
    cmp rax, 3
    je L949
    cmp rax, 4
    je L950
    cmp rax, 5
    je L950
    cmp rax, 8
    je L951
    cmp rax, 9
    je L952
    jmp L947
L948:
    movsxd rax, DWORD PTR [rbp-252]
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp-252]
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-264], rax
    movsxd rax, DWORD PTR RV_SP
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp-264]
    cmp rax, QWORD PTR [rbp-272]
    jg L955
    mov DWORD PTR [rbp-4], eax
L953:
    movsxd rax, DWORD PTR [rbp+16]
    test rax, rax
    je L957
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 6
    jne L956
L957:
    movsxd rdx, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp-8]
    mov r10, rbp
    call CB_FnN$Less
    test al, al
    jz L958
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rbp-8], eax
L958:
    jmp L959
L956:
    movsxd rdx, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-4]
    mov r10, rbp
    call CB_FnN$Less
    test al, al
    jz L960
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rbp-8], eax
L960:
L959:
L954:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-272]
    je L955
    inc DWORD PTR [rbp-4]
    jmp L953
L955:
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 6
    jl L961
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-252]
    sub rax, rcx
    movsxd rax, eax
    inc rax
    movsxd rax, eax
    mov rdx, rax
    xor r8d, r8d
    lea rcx, [rbp-88]
    call RT_DSet
    jmp L962
L961:
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-88]
    mov ecx, 73
    cld
    rep movsb
L962:
    jmp L947
L949:
    xor r8d, r8d
    xor edx, edx
    lea rcx, [rbp-88]
    call RT_DSet
    movsxd rax, DWORD PTR RV_SP
    mov QWORD PTR [rbp-264], rax
    movsxd rax, DWORD PTR [rbp-252]
    cmp rax, QWORD PTR [rbp-264]
    jg L965
    mov DWORD PTR [rbp-4], eax
L963:
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-168]
    mov ecx, 73
    cld
    rep movsb
    lea rdx, [rbp-168]
    lea rcx, [rbp-88]
    call RT_DAdd
L964:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-264]
    je L965
    inc DWORD PTR [rbp-4]
    jmp L963
L965:
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 3
    jne L966
    movsxd rax, DWORD PTR [rbp-252]
    mov DWORD PTR RV_SP, eax
    movsxd rax, DWORD PTR [rbp-252]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-264], rax
    mov rdx, QWORD PTR [rbp-264]
    lea rsi, [rbp-88]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
    xor edx, edx
    movsxd rcx, DWORD PTR [rbp+24]
    call CB_DInt
    call CB_DDiv
    jmp L946
L966:
    jmp L947
L950:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L967
    mov BYTE PTR RV_DivZero, 1
    xor r8d, r8d
    xor edx, edx
    lea rcx, [rbp-88]
    call RT_DSet
    jmp L968
L967:
    movsxd rax, DWORD PTR [rbp-252]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-88]
    mov ecx, 73
    cld
    rep movsb
    movsxd rax, DWORD PTR [rbp-252]
    inc rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-168]
    mov ecx, 73
    cld
    rep movsb
    mov DWORD PTR [rbp-12], 0
    lea rdx, [rbp-168]
    lea rcx, [rbp-88]
    call RT_DAlign
    movsxd rax, DWORD PTR [rbp-87]
    mov DWORD PTR [rbp-256], eax
    lea rsi, [rbp-168]
    lea rdi, [rbp-248]
    mov ecx, 73
    cld
    rep movsb
    lea r8, [rbp-168]
    lea rdx, [rbp-248]
    lea rcx, [rbp-88]
    call RT_DQuot
    movsxd rax, DWORD PTR [rbp-256]
    mov DWORD PTR [rbp-87], eax
    lea rcx, [rbp-88]
    call RT_DNorm
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 4
    jne L969
    movsxd rax, DWORD PTR [rbp-83]
    test rax, rax
    jle L969
    movsxd rax, DWORD PTR [rbp-252]
    inc rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    movzx eax, BYTE PTR [rbp-88]
    cmp rax, rcx
    je L969
    movsxd rax, DWORD PTR [rbp-252]
    inc rax
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-168]
    mov ecx, 73
    cld
    rep movsb
    lea rdx, [rbp-168]
    lea rcx, [rbp-88]
    call RT_DAdd
L969:
L968:
    jmp L947
L951:
    movsxd rax, DWORD PTR [rbp-252]
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp-252]
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp-252]
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-264], rax
    movsxd rax, DWORD PTR RV_SP
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp-264]
    cmp rax, QWORD PTR [rbp-272]
    jg L972
    mov DWORD PTR [rbp-4], eax
L970:
    movsxd rdx, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp-8]
    mov r10, rbp
    call CB_FnN$Less
    test al, al
    jz L973
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rbp-8], eax
L973:
    movsxd rdx, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp-4]
    mov r10, rbp
    call CB_FnN$Less
    test al, al
    jz L974
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rbp-12], eax
L974:
L971:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-272]
    je L972
    inc DWORD PTR [rbp-4]
    jmp L970
L972:
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-88]
    mov ecx, 73
    cld
    rep movsb
    movsxd rax, DWORD PTR [rbp-12]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-168]
    mov ecx, 73
    cld
    rep movsb
    movsxd rax, DWORD PTR [rbp-163]
    test rax, rax
    jle L975
    movzx eax, BYTE PTR [rbp-168]
    xor eax, 1
    mov BYTE PTR [rbp-168], al
L975:
    lea rdx, [rbp-168]
    lea rcx, [rbp-88]
    call RT_DAdd
    jmp L947
L952:
    movsxd rax, DWORD PTR RV_SP
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-264], rax
    movsxd rax, DWORD PTR [rbp-252]
    cmp rax, QWORD PTR [rbp-264]
    jg L978
    mov DWORD PTR [rbp-4], eax
L976:
    movsxd rax, DWORD PTR [rbp-4]
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-272], rax
    movsxd rax, DWORD PTR RV_SP
    mov QWORD PTR [rbp-280], rax
    mov rax, QWORD PTR [rbp-272]
    cmp rax, QWORD PTR [rbp-280]
    jg L981
    mov DWORD PTR [rbp-12], eax
L979:
    movsxd rdx, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp-12]
    mov r10, rbp
    call CB_FnN$Less
    test al, al
    jz L982
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-88]
    mov ecx, 73
    cld
    rep movsb
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-288], rax
    movsxd rax, DWORD PTR [rbp-12]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, QWORD PTR [rbp-288]
    mov rsi, rax
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
    movsxd rax, DWORD PTR [rbp-12]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-288], rax
    mov rdx, QWORD PTR [rbp-288]
    lea rsi, [rbp-88]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
L982:
L980:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-280]
    je L981
    inc DWORD PTR [rbp-12]
    jmp L979
L981:
L977:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-264]
    je L978
    inc DWORD PTR [rbp-4]
    jmp L976
L978:
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 2
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-252]
    add rax, rcx
    movsxd rax, eax
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-88]
    mov ecx, 73
    cld
    rep movsb
    movsxd rax, DWORD PTR [rbp+24]
    and eax, 1
    test al, al
    jnz L983
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 2
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-252]
    add rax, rcx
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    lea rcx, R)~~" },
{ "CB_FnN", R"~~(V_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rsi, rax
    lea rdi, [rbp-168]
    mov ecx, 73
    cld
    rep movsb
    lea rdx, [rbp-168]
    lea rcx, [rbp-88]
    call RT_DAdd
    movsxd rax, DWORD PTR [rbp-252]
    mov DWORD PTR RV_SP, eax
    movsxd rax, DWORD PTR [rbp-252]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-264], rax
    mov rdx, QWORD PTR [rbp-264]
    lea rsi, [rbp-88]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
    xor edx, edx
    mov ecx, 2
    call CB_DInt
    call CB_DDiv
    jmp L946
L983:
L947:
    movsxd rax, DWORD PTR [rbp-252]
    mov DWORD PTR RV_SP, eax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-264], rax
    mov rdx, QWORD PTR [rbp-264]
    lea rsi, [rbp-88]
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
L946:
    lea rsp, [rbp]
    pop rbp
    ret
CB_FnN ENDP
)~~" },
{ "CB_FnN$Less", R"~~(
CB_FnN$Less PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp-8], r10
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    call RT_Push
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+16]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, QWORD PTR [rbp-24]
    mov rsi, rax
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
    call RT_Push
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+24]
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rdx, QWORD PTR [rbp-24]
    mov rsi, rax
    mov rdi, rdx
    mov ecx, 73
    cld
    rep movsb
    call CB_DCmp
    test rax, rax
    setl al
    movzx eax, al
    mov BYTE PTR [rbp-9], al
L984:
    movzx eax, BYTE PTR [rbp-9]
    lea rsp, [rbp]
    pop rbp
    ret
CB_FnN$Less ENDP
)~~" },
{ "CB_FnRandom", R"~~(
CB_FnRandom PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movzx eax, BYTE PTR [rbp+24]
    test al, al
    jz L986
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR SYS_RandSeed, eax
L986:
    call RT_Push
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-8], rax
    call SYS__RandR
    movapd xmm1, xmm0
    mov rcx, QWORD PTR [rbp-8]
    call RT_DFromDouble
L985:
    lea rsp, [rbp]
    pop rbp
    ret
CB_FnRandom ENDP
)~~" },
{ "CB_FnNumVal", R"~~(
CB_FnNumVal PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 256
    .allocstack 256
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd r8, DWORD PTR [rbp+24]
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, [rbp-176]
    call RT_DigFromText
    call RT_Push
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    xor r8d, r8d
    xor edx, edx
    call RT_DSet
    movsxd rax, DWORD PTR [rbp-176]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-208], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-208]
    jg L990
    mov DWORD PTR [rbp-180], eax
L988:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov rcx, rax
    mov edx, 10
    call RT_DMulSmall
    movsxd rax, DWORD PTR [rbp-180]
    lea rax, [rbp+rax-167]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jle L991
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-200], rax
    mov rax, QWORD PTR [rbp-200]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jne L992
    mov rax, QWORD PTR [rbp-200]
    mov DWORD PTR [rax+5], 1
    mov rax, QWORD PTR [rbp-200]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-216], rax
    movsxd rax, DWORD PTR [rbp-180]
    lea rax, [rbp+rax-167]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-216]
    mov DWORD PTR [rdx], eax
    jmp L993
L992:
    mov rax, QWORD PTR [rbp-200]
    lea rax, [rax+9]
    mov QWORD PTR [rbp-216], rax
    mov rax, QWORD PTR [rbp-200]
    movsxd rax, DWORD PTR [rax+9]
    mov QWORD PTR [rbp-224], rax
    movsxd rax, DWORD PTR [rbp-180]
    lea rax, [rbp+rax-167]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-224]
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-216]
    mov DWORD PTR [rdx], eax
L993:
L991:
L989:
    movsxd rax, DWORD PTR [rbp-180]
    cmp rax, QWORD PTR [rbp-208]
    je L990
    inc DWORD PTR [rbp-180]
    jmp L988
L990:
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    lea rdx, [rax+1]
    movsxd rax, DWORD PTR [rbp-172]
    mov DWORD PTR [rdx], eax
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-208], rax
    movzx eax, BYTE PTR [rbp-168]
    test al, al
    jz L994
    movsxd rax, DWORD PTR RV_SP
    lea rcx, RV_DS
    imul rax, rax, 73
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+5]
    test rax, rax
    jle L994
    mov eax, 1
    jmp L995
L994:
    xor eax, eax
L995:
    mov rdx, QWORD PTR [rbp-208]
    mov BYTE PTR [rdx], al
L987:
    lea rsp, [rbp]
    pop rbp
    ret
CB_FnNumVal ENDP
)~~" },
{ "RT_ScGet", R"~~(
RT_ScGet PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    lea rdx, RV_ScInfo
    mov rcx, QWORD PTR RV_ScOut
    ldmxcsr DWORD PTR SYS__MxOff
    call GetConsoleScreenBufferInfo
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L996:
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScGet ENDP
)~~" },
{ "RT_ScXY", R"~~(
RT_ScXY PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsx rax, WORD PTR RV_ScInfo+12
    movsxd rcx, DWORD PTR [rbp+16]
    add rax, rcx
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    shl rax, 16
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    movsx rax, WORD PTR RV_ScInfo+10
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    and rax, 65535
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    or rax, rcx
    mov DWORD PTR [rbp-4], eax
L997:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScXY ENDP
)~~" },
{ "RT_ScRows", R"~~(
RT_ScRows PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsx rax, WORD PTR RV_ScInfo+16
    movsx rcx, WORD PTR RV_ScInfo+12
    sub rax, rcx
    movsx rax, ax
    inc rax
    movsx rax, ax
    mov DWORD PTR [rbp-4], eax
L998:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScRows ENDP
)~~" },
{ "RT_ScCols", R"~~(
RT_ScCols PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsx rax, WORD PTR RV_ScInfo+14
    movsx rcx, WORD PTR RV_ScInfo+10
    sub rax, rcx
    movsx rax, ax
    inc rax
    movsx rax, ax
    mov DWORD PTR [rbp-4], eax
L999:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScCols ENDP
)~~" },
{ "RT_ScDone", R"~~(
RT_ScDone PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov rax, QWORD PTR RV_ScOld
    mov QWORD PTR SYS_ExitProc, rax
    lea rcx, SYS_Output
    call SYS__Flush
    call RT_ScGet
    movsxd rax, DWORD PTR RV_ScLast
    mov DWORD PTR [rbp-8], eax
    movsx rax, WORD PTR RV_ScInfo+6
    movsx rcx, WORD PTR RV_ScInfo+12
    sub rax, rcx
    movsx rax, ax
    inc rax
    movsx rax, ax
    movsxd rcx, DWORD PTR [rbp-8]
    cmp rax, rcx
    jle L1001
    movsx rax, WORD PTR RV_ScInfo+6
    movsx rcx, WORD PTR RV_ScInfo+12
    sub rax, rcx
    movsx rax, ax
    inc rax
    movsx rax, ax
    mov DWORD PTR [rbp-8], eax
L1001:
    movsxd rax, DWORD PTR [rbp-8]
    mov QWORD PTR [rbp-16], rax
    call RT_ScRows
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jle L1002
    call RT_ScRows
    mov DWORD PTR [rbp-8], eax
L1002:
    movsxd rdx, DWORD PTR RV_ScDef
    mov rcx, QWORD PTR RV_ScOut
    ldmxcsr DWORD PTR SYS__MxOff
    call SetConsoleTextAttribute
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR RV_ScOut
    mov QWORD PTR [rbp-16], rax
    mov edx, 1
    movsxd rcx, DWORD PTR [rbp-8]
    call RT_ScXY
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call SetConsoleCursorPosition
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    lea rcx, SYS_Output
    call SYS__WLn
    lea rcx, SYS_Output
    call SYS__Flush
L1000:
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScDone ENDP
)~~" },
{ "RT_ScStart", R"~~(
RT_ScStart PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    lea rcx, SYS_Output
    call SYS__Flush
    movzx eax, BYTE PTR RV_ScInit
    test al, al
    jnz L1004
    mov BYTE PTR RV_ScInit, 1
    mov rcx, -10
    ldmxcsr DWORD PTR SYS__MxOff
    call GetStdHandle
    ldmxcsr DWORD PTR SYS__MxOn
    mov QWORD PTR RV_ScIn, rax
    mov rcx, -11
    ldmxcsr DWORD PTR SYS__MxOff
    call GetStdHandle
    ldmxcsr DWORD PTR SYS__MxOn
    mov QWORD PTR RV_ScOut, rax
    mov DWORD PTR [rbp-4], 0
    lea rdx, [rbp-4]
    mov rcx, QWORD PTR RV_ScOut
    ldmxcsr DWORD PTR SYS__MxOff
    call GetConsoleMode
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    test rax, rax
    je L1005
    lea rdx, [rbp-4]
    mov rcx, QWORD PTR RV_ScIn
    ldmxcsr DWORD PTR SYS__MxOff
    call GetConsoleMode
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    test rax, rax
    je L1005
    mov eax, 1
    jmp L1006
L1005:
    xor eax, eax
L1006:
    mov BYTE PTR RV_ScCon, al
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jz L1007
    call RT_ScGet
    movsx rax, WORD PTR RV_ScInfo+8
    and rax, 255
    movsx rax, ax
    mov DWORD PTR RV_ScDef, eax
    mov rax, QWORD PTR SYS_ExitProc
    mov QWORD PTR RV_ScOld, rax
    lea rax, RT_ScDone
    mov QWORD PTR SYS_ExitProc, rax
    jmp L1008
L1007:
    mov DWORD PTR RV_ScDef, 7
L1008:
    mov DWORD PTR RV_ScLast, 1
L1004:
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jz L1009
    call RT_ScGet
L1009:
L1003:
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScStart ENDP
)~~" },
{ "CB_ScBegin", R"~~(
CB_ScBegin PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    call RT_ScStart
    movzx eax, BYTE PTR [rbp+16]
    mov BYTE PTR RV_ScAcc, al
    mov DWORD PTR RV_NFld, 0
    mov DWORD PTR RV_ScRow, 1
    mov DWORD PTR RV_ScCol, 1
    mov DWORD PTR RV_ScEnd, 0
L1010:
    lea rsp, [rbp]
    pop rbp
    ret
CB_ScBegin ENDP
)~~" },
{ "CB_ScPos", R"~~(
CB_ScPos PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 1
    jne L1012
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR RV_ScRow, eax
    jmp L1013
L1012:
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 2
    jne L1014
    movsxd rax, DWORD PTR RV_ScRow
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR RV_ScRow, eax
L1014:
L1013:
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 1
    jne L1015
    movsxd rax, DWORD PTR [rbp+40]
    mov DWORD PTR RV_ScCol, eax
    jmp L1016
L1015:
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 2
    jne L1017
    movsxd rax, DWORD PTR RV_ScEnd
    movsxd rcx, DWORD PTR [rbp+40]
    add rax, rcx
    movsxd rax, eax
    mov DWORD PTR RV_ScCol, eax
    jmp L1018
L1017:
    movsxd rax, DWORD PTR [rbp+16]
    test rax, rax
    je L1019
    mov DWORD PTR RV_ScCol, 1
    jmp L1020
L1019:
    movsxd rax, DWORD PTR RV_ScEnd
    inc rax
    movsxd rax, eax
    mov DWORD PTR RV_ScCol, eax
L1020:
L1018:
L1016:
    movsxd rax, DWORD PTR RV_ScRow
    cmp rax, 1
    jge L1021
    mov DWORD PTR RV_ScRow, 1
L1021:
    movsxd rax, DWORD PTR RV_ScCol
    cmp rax, 1
    jge L1022
    mov DWORD PTR RV_ScCol, 1
L1022:
    movsxd rax, DWORD PTR RV_ScCol
    dec rax
    movsxd rax, eax
    mov DWORD PTR RV_ScEnd, eax
L1011:
    lea rsp, [rbp]
    pop rbp
    ret
CB_ScPos ENDP
)~~" },
{ "CB_ScHere", R"~~(
CB_ScHere PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jz L1024
    movsx rax, WORD PTR RV_ScInfo+6
    movsx rcx, WORD PTR RV_ScInfo+12
    sub rax, rcx
    movsx rax, ax
    inc rax
    movsx rax, ax
    mov DWORD PTR RV_ScRow, eax
    movsx rax, WORD PTR RV_ScInfo+4
    movsx rcx, WORD PTR RV_ScInfo+10
    sub rax, rcx
    movsx rax, ax
    inc rax
    movsx rax, ax
    mov DWORD PTR RV_ScCol, eax
L1024:
    movsxd rax, DWORD PTR RV_ScCol
    dec rax
    movsxd rax, eax
    mov DWORD PTR RV_ScEnd, eax
L1023:
    lea rsp, [rbp]
    pop rbp
    ret
CB_ScHere ENDP
)~~" },
{ "RT_ScFill", R"~~(
RT_ScFill PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 1
    jge L1026
    jmp L1025
L1026:
    mov rax, QWORD PTR RV_ScOut
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+32]
    mov QWORD PTR [rbp-24], rax
    movsxd rdx, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+16]
    call RT_ScXY
    mov r9, rax
    lea rax, [rbp-8]
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-24]
    mov edx, 32
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call FillConsoleOutputCharacterA
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR RV_ScOut
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+40]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+32]
    mov QWORD PTR [rbp-32], rax
    movsxd rdx, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+16]
    call RT_ScXY
    mov r9, rax
    lea rax, [rbp-8]
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-32]
    mov rdx, QWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call FillConsoleOutputAttribute
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L1025:
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScFill ENDP
)~~" },
{ "RT_ScText", R"~~(
RT_ScText PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    movsxd rax, DWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    call RT_ScRows
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jg L1029
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rbp-24], rax
    call RT_ScCols
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jle L1028
L1029:
    jmp L1027
L1028:
    movsxd rax, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+40]
    add rax, rcx
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    call RT_ScCols
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jle L1030
    call RT_ScCols
    movsxd rcx, DWORD PTR [rbp+24]
    sub rax, rcx
    movsxd rax, eax
    inc rax
    movsxd rax, eax
    mov DWORD PTR [rbp+40], eax
L1030:
    movsxd rax, DWORD PTR [rbp+40]
    cmp rax, 1
    jge L1031
    jmp L1027
L1031:
    mov rax, QWORD PTR RV_ScOut
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+32]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+40]
    mov QWORD PTR [rbp-32], rax
    movsxd rdx, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+16]
    call RT_ScXY
    mov r9, rax
    lea rax, [rbp-8]
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-32]
    mov rdx, QWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call WriteConsoleOutputCharacterA
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR RV_ScOut
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+48]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+40]
    mov QWORD PTR [rbp-32], rax
    movsxd rdx, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+16]
    call RT_ScXY
    mov r9, rax
    lea rax, [rbp-8]
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-32]
    mov rdx, QWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call FillConsoleOutputAttribute
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR RV_ScLast
    cmp rax, rcx
    jle L1032
    movsxd rax, DWORD PTR [rbp+16]
    mov DWORD PTR RV_ScLast, eax
L1032:
L1027:
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScText ENDP
)~~" },
{ "RT_ScCursor", R"~~(
RT_ScCursor PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd rax, DWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    call RT_ScRows
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jle L1034
    call RT_ScRows
    mov DWORD PTR [rbp+16], eax
L1034:
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rbp-16], rax
    call RT_ScCols
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jle L1035
    call RT_ScCols
    mov DWORD PTR [rbp+24], eax
L1035:
    mov rax, QWORD PTR RV_ScOut
    mov QWORD PTR [rbp-16], rax
    movsxd rdx, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+16]
    call RT_ScXY
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call SetConsoleCursorPosition
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L1033:
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScCursor ENDP
)~~" },
{ "RT_ScField", R"~~(
RT_ScField PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 336
    .allocstack 336
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-272], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-272]
    jg L1039
    mov DWORD PTR [rbp-260], eax
L1037:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-260]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    jne L1040
    movsxd rax, DWORD PTR [rbp-260]
    lea rax, [rbp+rax-256]
    mov BYTE PTR [rax], 95
    jmp L1041
L1040:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+12]
    and rax, 1024
    movsxd rax, eax
    test rax, rax
    je L1042
    movsxd rax, DWORD PTR [rbp-260]
    lea rax, [rbp+rax-256]
    mov BYTE PTR [rax], 42
    jmp L1043
L1042:
    movsxd rax, DWORD PTR [rbp-260]
    lea rax, [rbp+rax-256]
    mov QWORD PTR [rbp-280], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-260]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-280]
    mov BYTE PTR [rdx], al
L1043:
L1041:
L1038:
    movsxd rax, DWORD PTR [rbp-260]
    cmp rax, QWORD PTR [rbp-272]
    je L1039
    inc DWORD PTR [rbp-260]
    jmp L1037
L1039:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov QWORD PTR [rbp-280], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+8]
    mov QWORD PTR [rbp-288], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+16]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp-288]
    lea r8, [rbp-256]
    mov rdx, QWORD PTR [rbp-280]
    mov rcx, QWORD PTR [rbp-272]
    call RT_ScText
L1036:
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScField ENDP
)~~" },
{ "RT_ScAttr", R"~~(
RT_ScAttr PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rax, DWORD PTR [rbp+24]
    test rax, rax
    jge L1045
    movsxd rax, DWORD PTR RV_ScDef
    and rax, 15
    movsxd rax, eax
    mov DWORD PTR [rbp+24], eax
L1045:
    movsxd rax, DWORD PTR [rbp+32]
    test rax, rax
    jge L1046
    movsxd rax, DWORD PTR RV_ScDef
    mov eax, eax
    shr rax, 4
    movsxd rax, eax
    and rax, 15
    movsxd rax, eax
    mov DWORD PTR [rbp+32], eax
L1046:
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 1
    movsxd rax, eax
    test rax, rax
    je L1047
    movsxd rax, DWORD PTR [rbp+24]
    or rax, 8
    movsxd rax, eax
    mov DWORD PTR [rbp+24], eax
L1047:
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 2
    movsxd rax, eax
    test rax, rax
    je L1048
    movsxd rax, DWORD PTR [rbp+24]
    and rax, 7
    movsxd rax, eax
    mov DWORD PTR [rbp+24], eax
L1048:
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 16
    movsxd rax, eax
    test rax, rax
    je L1049
    movsxd rax, DWORD PTR [rbp+32]
    or rax, 8
    movsxd rax, eax
    mov DWORD PTR [rbp+32], eax
L1049:
    movsxd rax, DWORD PTR [rbp+24]
    and rax, 15
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+32]
    and rax, 15
    movsxd rax, eax
    shl rax, 4
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    or rax, rcx
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 4
    movsxd rax, eax
    test rax, rax
    je L1050
    movsxd rax, DWORD PTR [rbp+32]
    and rax, 15
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+24]
    and rax, 15
    movsxd rax, eax
    shl rax, 4
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    or rax, rcx
    mov DWORD PTR [rbp-8], eax
L1050:
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 8
    movsxd rax, eax
    test rax, rax
    je L1051
    movsxd rax, DWORD PTR [rbp-8]
    or rax, 32768
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
L1051:
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rbp-4], eax
L1044:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScAttr ENDP
)~~" },
{ "CB_ScItem", R"~~(
CB_ScItem PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    movsxd r8, DWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+16]
    call RT_ScAttr
    mov DWORD PTR [rbp-4], eax
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jz L1053
    movzx eax, BYTE PTR RV_ScAcc
    test al, al
    jnz L1053
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 32
    movsxd rax, eax
    test rax, rax
    je L1054
    mov eax, 1
    mov QWORD PTR [rbp-32], rax
    call RT_ScRows
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-32]
    cmp rax, QWORD PTR [rbp-40]
    jg L1057
    mov DWORD PTR [rbp-8], eax
L1055:
    movsxd rax, DWORD PTR [rbp-8]
    mov QWORD PTR [rbp-48], rax
    call RT_ScCols
    mov r8, rax
    movsxd r9, DWORD PTR [rbp-4]
    mov edx, 1
    mov rcx, QWORD PTR [rbp-48]
    call RT_ScFill
L1056:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-40]
    je L1057
    inc DWORD PTR [rbp-8]
    jmp L1055
L1057:
    mov DWORD PTR RV_ScLast, 1
L1054:
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 64
    movsxd rax, eax
    test rax, rax
    je L1058
    movsxd rax, DWORD PTR RV_ScRow
    mov QWORD PTR [rbp-32], rax
    call RT_ScCols
    mov r8, rax
    movsxd r9, DWORD PTR [rbp-4]
    mov edx, 1
    mov rcx, QWORD PTR [rbp-32]
    call RT_ScFill
L1058:
L1053:
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 512
    movsxd rax, eax
    test rax, rax
    je L1059
    movzx eax, BYTE PTR RV_ScAcc
    test al, al
    jnz L1059
    mov edx, 80
    mov ecx, 800
    ldmxcsr DWORD PTR SYS__MxOff
    call Beep
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
L1059:
    mov rax, QWORD PTR [rbp+40]
    test rax, rax
    je L1060
    mov rax, QWORD PTR [rbp+56]
    test rax, rax
    je L1060
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 16384
    movsxd rax, eax
    test rax, rax
    jne L1060
    mov rax, QWORD PTR [rbp+56]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    call RT_IsNum
    test al, al
    jz L1061
    lea rax, RV_ScNumBuf
    mov QWORD PTR RV_Capt, rax
    mov DWORD PTR RV_CaptN, 0
    mov r8, QWORD PTR [rbp+56]
    movsxd rdx, DWORD PTR [rbp+48]
    mov rcx, QWORD PTR [rbp+40]
    call RT_DispNum
    mov QWORD PTR RV_Capt, 0
    lea rax, RV_ScNumBuf
    mov QWORD PTR [rbp+40], rax
    movsxd rax, DWORD PTR RV_CaptN
    mov DWORD PTR [rbp+48], eax
L1061:
L1060:
    movsxd rax, DWORD PTR [rbp+48]
    cmp rax, 255
    jle L1062
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 16384
    movsxd rax, eax
    test rax, rax
    je L1063
    mov DWORD PTR [rbp+48], 255
L1063:
L1062:
    mov rax, QWORD PTR [rbp+40]
    test rax, rax
    je L1064
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 16384
    movsxd rax, eax
    test rax, rax
    je L1065
    movsxd rax, DWORD PTR RV_NFld
    cmp rax, 255
    jg L1066
    movsxd rax, DWORD PTR RV_NFld
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-24]
    mov rdx, rax
    movsxd rax, DWORD PTR RV_ScRow
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rdx, [rax+4]
    movsxd rax, DWORD PTR RV_ScCol
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rdx, [rax+8]
    movsxd rax, DWORD PTR [rbp+48]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rdx, [rax+12]
    movsxd rax, DWORD PTR [rbp+16]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rdx, [rax+16]
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rdx, [rax+20]
    mov rax, QWORD PTR [rbp+40]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp-24]
    lea rdx, [rax+28]
    mov rax, QWORD PTR [rbp+56]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp-24]
    lea rax, [rax+36]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+56]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    call RT_IsNum
    test al, al
    jnz L1069
    mov rax, QWORD PTR [rbp+56]
    movzx eax, BYTE PTR [rax]
    cmp rax, 6
    jne L1067
L1069:
    mov eax, 1
    jmp L1068
L1067:
    xor eax, eax
L1068:
    mov rdx, QWORD PTR [rbp-32]
    mov BYTE PTR [rdx], al
L1066:
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jz L1070
    movsxd rax, DWORD PTR RV_NFld
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_ScField
    jmp L1071
L1070:
    movzx eax, BYTE PTR RV_ScAcc
    test al, al
    jnz L1072
    movsxd r8, DWORD PTR [rbp+48]
    mov rdx, QWORD PTR [rbp+40]
    lea rcx, SYS_Output
    call SYS__PutBuf
    lea rcx, SYS_Output
    call SYS__WLn
L1072:
L1071:
    movsxd rax, DWORD PTR RV_NFld
    cmp rax, 255
    jge L1073
    inc DWORD PTR RV_NFld
L1073:
    jmp L1074
L1065:
    movzx eax, BYTE PTR RV_ScAcc
    test al, al
    jnz L1075
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jz L1076
    movsxd rax, DWORD PTR [rbp-4]
    mov QWORD PTR [rsp+32], rax
    movsxd r9, DWORD PTR [rbp+48]
    mov r8, QWORD PTR [rbp+40]
    movsxd rdx, DWORD PTR RV_ScCol
    movsxd rcx, DWORD PTR RV_ScRow
    call RT_ScText
    jmp L1077
L1076:
    movsxd r8, DWORD PTR [rbp+48]
    mov rdx, QWORD PTR [rbp+40]
    lea rcx, SYS_Output
    call SYS__PutBuf
    lea rcx, SYS_Output
    call SYS__WLn
L1077:
L1075:
L1074:
    movsxd rax, DWORD PTR RV_ScCol
    movsxd rcx, DWORD PTR [rbp+48]
    add rax, rcx
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    mov DWORD PTR RV_ScEnd, eax
L1064:
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jz L1078
    movzx eax, BYTE PTR RV_ScAcc
    test al, al
    jnz L1078
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 128
    movsxd rax, eax
    test rax, rax
    je L1079
    movsxd rax, DWORD PTR RV_ScRow
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR RV_ScEnd
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-40], rax
    call RT_ScCols
    movsxd rcx, DWORD PTR RV_ScEnd
    sub rax, rcx
    movsxd rax, eax
    mov r8, rax
    movsxd r9, DWORD PTR [rbp-4]
    mov rdx, QWORD PTR [rbp-40]
    mov rcx, QWORD PTR [rbp-32]
    call RT_ScFill
L1079:
    movsxd rax, DWORD PTR [rbp+16]
    and rax, 256
    movsxd rax, eax
    test rax, rax
    je L1080
    movsxd rax, DWORD PTR RV_ScRow
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR RV_ScEnd
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-40], rax
    call RT_ScCols
    movsxd rcx, DWORD PTR RV_ScEnd
    sub rax, rcx
    movsxd rax, eax
    mov r8, rax
    movsxd r9, DWORD PTR [rbp-4]
    mov rdx, QWORD PTR [rbp-40]
    mov rcx, QWORD PTR [rbp-32]
    call RT_ScFill
    movsxd rax, DWORD PTR RV_ScRow
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    call RT_ScRows
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-32]
    cmp rax, QWORD PTR [rbp-40]
    jg L1083
    mov DWORD PTR [rbp-8], eax
L1081:
    movsxd rax, DWORD PTR [rbp-8]
    mov QWORD PTR [rbp-48], rax
    call RT_ScCols
    mov r8, rax
    movsxd r9, DWORD PTR [rbp-4]
    mov edx, 1
    mov rcx, QWORD PTR [rbp-48]
    call RT_ScFill
L1082:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-40]
    je L1083
    inc DWORD PTR [rbp-8]
    jmp L1081
L1083:
L1080:
L1078:
L1052:
    lea rsp, [rbp]
    pop rbp
    ret
CB_ScItem ENDP
)~~" },
{ "CB_ScShow", R"~~(
CB_ScShow PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jz L1085
    movsxd rax, DWORD PTR RV_ScEnd
    inc rax
    movsxd rax, eax
    mov rdx, rax
    movsxd rcx, DWORD PTR RV_ScRow
    call RT_ScCursor
L1085:
L1084:
    lea rsp, [rbp]
    pop rbp
    ret
CB_ScShow ENDP
)~~" },
{ "RT_ScStore", R"~~(
RT_ScStore PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 384
    .allocstack 384
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+36]
    test al, al
    jnz L1087
    jmp L1086
L1087:
    mov DWORD PTR [rbp-264], 0
    mov BYTE PTR [rbp-313], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-328], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-328]
    jg L1090
    mov DWORD PTR [rbp-260], eax
L1088:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-260]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    je L1091
    movsxd rax, DWORD PTR [rbp-264]
    lea rax, [rbp+rax-256]
    mov QWORD PTR [rbp-336], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-260]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-336]
    mov BYTE PTR [rdx], al
    movsxd rax, DWORD PTR [rbp-264]
    lea rax, [rbp+rax-256]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-336], rax
    movzx eax, BYTE PTR RV_DecPt
    mov rcx, rax
    mov rax, QWORD PTR [rbp-336]
    cmp rax, rcx
    jne L1092
    mov BYTE PTR [rbp-313], 1
L1092:
    inc DWORD PTR [rbp-264]
L1091:
L1089:
    movsxd rax, DWORD PTR [rbp-260]
    cmp rax, QWORD PTR [rbp-328]
    je L1090
    inc DWORD PTR [rbp-260]
    jmp L1088
L1090:
    movsxd rax, DWORD PTR [rbp-264]
    test rax, rax
    jne L1093
    mov BYTE PTR [rbp-256], 48
    mov DWORD PTR [rbp-264], 1
L1093:
    mov BYTE PTR [rbp-288], 0
    mov BYTE PTR [rbp-287], 0
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+28]
    mov rsi, rax
    lea rdi, [rbp-312]
    mov ecx, 20
    cld
    rep movsb
    movzx eax, BYTE PTR [rbp-312]
    cmp rax, 1
    jne L1094
    movzx eax, BYTE PTR [rbp-313]
    test al, al
    jnz L1094
    mov BYTE PTR [rbp-309], 0
L1094:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+20]
    mov QWORD PTR [rbp-328], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+8]
    mov QWORD PTR [rsp+32], rax
    lea rax, [rbp-312]
    mov QWORD PTR [rsp+40], rax
    mov r9, QWORD PTR [rbp-328]
    lea r8, [rbp-288]
    movsxd rdx, DWORD PTR [rbp-264]
    lea rcx, [rbp-256]
    call CB_Move
L1086:
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScStore ENDP
)~~" },
{ "RT_ScKey", R"~~(
RT_ScKey PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
L1096:
    mov DWORD PTR [rbp-32], 0
    lea r9, [rbp-32]
    mov r8d, 1
    lea rdx, [rbp-24]
    mov rcx, QWORD PTR RV_ScIn
    ldmxcsr DWORD PTR SYS__MxOff
    call ReadConsoleInputA
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-28], eax
    movsxd rax, DWORD PTR [rbp-28]
    test rax, rax
    je L1100
    movsxd rax, DWORD PTR [rbp-32]
    test rax, rax
    jne L1099
L1100:
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax], 0
    mov DWORD PTR [rbp-4], 27
    jmp L1095
L1099:
L1097:
    movsx rax, WORD PTR [rbp-24]
    cmp rax, 1
    jne L1096
    movsx rax, WORD PTR [rbp-20]
    test rax, rax
    je L1096
    movsx rax, WORD PTR [rbp-14]
    cmp rax, 16
    je L1096
    movsx rax, WORD PTR [rbp-14]
    cmp rax, 17
    je L1096
    movsx rax, WORD PTR [rbp-14]
    cmp rax, 18
    je L1096
L1098:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-40], rax
    movsx rax, WORD PTR [rbp-10]
    and rax, 255
    movsx rax, ax
    mov rdx, QWORD PTR [rbp-40]
    mov DWORD PTR [rdx], eax
    movsx rax, WORD PTR [rbp-14]
    mov DWORD PTR [rbp-32], eax
    movsxd rax, DWORD PTR [rbp-32]
    cmp rax, 9
    jne L1101
    movsx rax, WORD PTR [rbp-8]
    and rax, 16
    movsx rax, ax
    test rax, rax
    je L1101
    mov DWORD PTR [rbp-32], 1009
L1101:
    movsxd rax, DWORD PTR [rbp-32]
    cmp rax, 112
    jl L1102
    movsxd rax, DWORD PTR [rbp-32]
    cmp rax, 123
    jg L1102
    movsx rax, WORD PTR [rbp-8]
    and rax, 16
    movsx rax, ax
    test rax, rax
    je L1102
    movsxd rax, DWORD PTR [rbp-32]
    add rax, 12
    movsxd rax, eax
    mov DWORD PTR [rbp-32], eax
L1102:
    movsxd rax, DWORD PTR [rbp-32]
    mov DWORD PTR [rbp-4], eax
L1095:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_ScKey ENDP
)~~" },
{ "RT_Filled", R"~~(
RT_Filled PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+8]
    mov DWORD PTR [rbp-8], eax
L1104:
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    jle L1105
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+20]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    jne L1105
    dec DWORD PTR [rbp-8]
    jmp L1104
L1105:
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rbp-4], eax
L1103:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_Filled ENDP
)~~" },
{ "RT_FieldOK", R"~~(
RT_FieldOK PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call RT_Filled
    mov DWORD PTR [rbp-8], eax
    mov BYTE PTR [rbp-1], 1
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+12]
    and rax, 4096
    movsxd rax, eax
    test rax, rax
    je L1107
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    jne L1107
    mov BYTE PTR [rbp-1], 0
L1107:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+12]
    and rax, 8192
    movsxd rax, eax
    test rax, rax
    je L1108
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    jle L1108
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, rcx
    jge L1108
    mov BYTE PTR [rbp-1], 0
L1108:
L1106:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
RT_FieldOK ENDP
)~~" },
{ "CB_ScAccept", R"~~(
CB_ScAccept PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 112
    .allocstack 112
    .endprolog
    mov BYTE PTR [rbp-1], 1
    mov DWORD PTR RV_CrtStat, 0
    movsxd rax, DWORD PTR RV_NFld
    test rax, rax
    jne L1110
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jz L1111
L1112:
    lea rcx, [rbp-20]
    call RT_ScKey
    mov DWORD PTR [rbp-16], eax
L1113:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 13
    je L1115
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 27
    jne L1112
L1115:
L1114:
    jmp L1116
L1111:
    call RT_ReadLine
L1116:
    jmp L1109
L1110:
    movzx eax, BYTE PTR RV_ScCon
    test al, al
    jnz L1117
    lea rcx, SYS_Output
    call SYS__Flush
    movsxd rax, DWORD PTR RV_NFld
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-48], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-48]
    jg L1120
    mov DWORD PTR [rbp-8], eax
L1118:
    call RT_ReadLine
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-56], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-56]
    jg L1123
    mov DWORD PTR [rbp-24], eax
L1121:
    movsxd rax, DWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR RV_LineLen
    cmp rax, rcx
    jge L1124
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-24]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-64], rax
    movsxd rax, DWORD PTR [rbp-24]
    lea rcx, RV_LineBuf
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-64]
    mov BYTE PTR [rdx], al
    jmp L1125
L1124:
    movsxd rax, DWORD PTR RV_LineLen
    test rax, rax
    jg L1127
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax+36]
    test al, al
    jnz L1126
L1127:
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-24]
    lea rax, [rax+rcx]
    mov BYTE PTR [rax], 32
L1126:
L1125:
L1122:
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, QWORD PTR [rbp-56]
    je L1123
    inc DWORD PTR [rbp-24]
    jmp L1121
L1123:
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_ScStore
L1119:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-48]
    je L1120
    inc DWORD PTR [rbp-8]
    jmp L1118
L1120:
    jmp L1109
L1117:
    mov DWORD PTR [rbp-8], 0
    mov DWORD PTR [rbp-12], 0
    mov BYTE PTR [rbp-30], 0
    mov BYTE PTR [rbp-29], 1
L1128:
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+4]
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-48]
    call RT_ScCursor
    lea rcx, [rbp-20]
    call RT_ScKey
    mov DWORD PTR [rbp-16], eax
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 32
    jl L1131
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 127
    je L1131
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+12]
    and rax, 32768
    movsxd rax, eax
    test rax, rax
    je L1132
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 97
    jl L1133
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 122
    jg L1133
    movsxd rax, DWORD PTR [rbp-20]
    sub rax, 32
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
L1133:
L1132:
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+12]
    and rax, 65536
    movsxd rax, eax
    test rax, rax
    je L1134
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 65
    jl L1135
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 90
    jg L1135
    movsxd rax, DWORD PTR [rbp-20]
    add rax, 32
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
L1135:
L1134:
    mov rax, QWORD PTR [rbp-40]
    movzx eax, BYTE PTR [rax+36]
    test al, al
    jz L1136
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 48
    jl L1137
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 57
    jle L1136
L1137:
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 43
    je L1136
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 45
    je L1136
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 32
    je L1136
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 44
    je L1136
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 46
    je L1136
    movzx eax, BYTE PTR RV_CurSym
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, rcx
    je L1136
    mov edx, 80
    mov ecx, 800
    ldmxcsr DWORD PTR SYS__MxOff
    call Beep
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-28], eax
    jmp L1138
L1136:
    mov rax, QWORD PTR [rbp-40]
    movzx eax, BYTE PTR [rax+36]
    test al, al
    jz L1139
    movzx eax, BYTE PTR [rbp-29]
    test al, al
    jz L1139
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    mov rdx, rax
    mov r8d, 32
    mov rcx, QWORD PTR [rbp-48]
    call SYS__Fill
    mov DWORD PTR [rbp-12], 0
L1139:
    mov BYTE PTR [rbp-29], 0
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, rcx
    jl L1140
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
L1140:
    movzx eax, BYTE PTR RV_ScIns
    test al, al
    jz L1141
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp-12]
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp-48]
    cmp rax, QWORD PTR [rbp-56]
    jl L1144
    mov DWORD PTR [rbp-24], eax
L1142:
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-24]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-64], rax
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    mov QWORD PTR [rbp-72], rax
    movsxd rax, DWORD PTR [rbp-24]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-72]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-64]
    mov BYTE PTR [rdx], al
L1143:
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, QWORD PTR [rbp-56]
    je L1144
    dec DWORD PTR [rbp-24]
    jmp L1142
L1144:
L1141:
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-20]
    mov BYTE PTR [rdx], al
    inc DWORD PTR [rbp-12]
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_ScField
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, rcx
    jl L1145
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+12]
    and rax, 2048
    movsxd rax, eax
    test rax, rax
    je L1146
    movsxd rax, DWORD PTR RV_NFld
    dec rax
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, rcx
    jne L1147
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_FieldOK
    test al, al
    jz L1148
    xor ecx, ecx
    mov r10, rbp
    call CB_ScAccept$Finish
L1148:
    jmp L1149
L1147:
    movsxd rax, DWORD PTR [rbp-8]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov r10, rbp
    call CB_ScAccept$Go
L1149:
    jmp L1150
L1146:
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
L1150:
L1145:
L1138:
    jmp L1151
L1131:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 13
    je L1153
    cmp rax, 27
    je L1154
    cmp rax, 33
    je L1155
    cmp rax, 34
    je L1156
    cmp rax, 9
    je L1157
    cmp rax, 40
    je L1157
    cmp rax, 1009
    je L1158
    cmp rax, 38
    je L1158
    cmp rax, 37
    je L1159
    cmp rax, 39
    je L1160
    cmp rax, 36
    je L1161
    cmp rax, 35
    je L1162
    cmp rax, 45
    je L1163
    cmp rax, 46
    je L1164
    cmp rax, 8
    je L1165
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 112
    jl L1166
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, 135
    jg L1166
    mov eax, 1001
    movsxd rcx, DWORD PTR [rbp-16]
    add rax, rcx
    movsxd rax, eax
    sub rax, 112
    movsxd rax, eax
    mov rcx, rax
    mov r10, rbp
    call CB_ScAccept$Finish
L1166:
    jmp L1152
L1153:
    xo)~~" },
{ "CB_ScAccept", R"~~(r ecx, ecx
    mov r10, rbp
    call CB_ScAccept$Finish
    jmp L1152
L1154:
    mov ecx, 2005
    mov r10, rbp
    call CB_ScAccept$Finish
    jmp L1152
L1155:
    mov ecx, 2001
    mov r10, rbp
    call CB_ScAccept$Finish
    jmp L1152
L1156:
    mov ecx, 2002
    mov r10, rbp
    call CB_ScAccept$Finish
    jmp L1152
L1157:
    movsxd rax, DWORD PTR [rbp-8]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov r10, rbp
    call CB_ScAccept$Go
    jmp L1152
L1158:
    movsxd rax, DWORD PTR [rbp-8]
    dec rax
    movsxd rax, eax
    mov rcx, rax
    mov r10, rbp
    call CB_ScAccept$Go
    jmp L1152
L1159:
    mov BYTE PTR [rbp-29], 0
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    jle L1167
    dec DWORD PTR [rbp-12]
L1167:
    jmp L1152
L1160:
    mov BYTE PTR [rbp-29], 0
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, rcx
    jge L1168
    inc DWORD PTR [rbp-12]
L1168:
    jmp L1152
L1161:
    mov BYTE PTR [rbp-29], 0
    mov DWORD PTR [rbp-12], 0
    jmp L1152
L1162:
    mov BYTE PTR [rbp-29], 0
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_Filled
    mov DWORD PTR [rbp-12], eax
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, rcx
    jl L1169
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
L1169:
    jmp L1152
L1163:
    movzx eax, BYTE PTR RV_ScIns
    xor eax, 1
    mov BYTE PTR RV_ScIns, al
    jmp L1152
L1164:
    mov BYTE PTR [rbp-29], 0
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    sub rax, 2
    movsxd rax, eax
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-48]
    jg L1172
    mov DWORD PTR [rbp-24], eax
L1170:
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-24]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    mov QWORD PTR [rbp-64], rax
    movsxd rax, DWORD PTR [rbp-24]
    inc rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-64]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-56]
    mov BYTE PTR [rdx], al
L1171:
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, QWORD PTR [rbp-48]
    je L1172
    inc DWORD PTR [rbp-24]
    jmp L1170
L1172:
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-48]
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 32
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_ScField
    jmp L1152
L1165:
    mov BYTE PTR [rbp-29], 0
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, rcx
    jne L1173
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    je L1173
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    mov BYTE PTR [rax], 32
    jmp L1174
L1173:
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    jle L1175
    dec DWORD PTR [rbp-12]
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    sub rax, 2
    movsxd rax, eax
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-48]
    jg L1178
    mov DWORD PTR [rbp-24], eax
L1176:
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    movsxd rcx, DWORD PTR [rbp-24]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    mov QWORD PTR [rbp-64], rax
    movsxd rax, DWORD PTR [rbp-24]
    inc rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-64]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-56]
    mov BYTE PTR [rdx], al
L1177:
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, QWORD PTR [rbp-48]
    je L1178
    inc DWORD PTR [rbp-24]
    jmp L1176
L1178:
    mov rax, QWORD PTR [rbp-40]
    mov rax, QWORD PTR [rax+20]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-40]
    movsxd rax, DWORD PTR [rax+8]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-48]
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 32
L1175:
L1174:
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_ScField
L1152:
L1151:
L1129:
    movzx eax, BYTE PTR [rbp-30]
    test al, al
    jz L1128
L1130:
    movsxd rax, DWORD PTR RV_NFld
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-48], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-48]
    jg L1181
    mov DWORD PTR [rbp-8], eax
L1179:
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_ScStore
    movsxd rax, DWORD PTR [rbp-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_ScField
L1180:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-48]
    je L1181
    inc DWORD PTR [rbp-8]
    jmp L1179
L1181:
    call RT_ScGet
    movsxd rax, DWORD PTR RV_NFld
    dec rax
    movsxd rax, eax
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR RV_NFld
    dec rax
    movsxd rax, eax
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+4]
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR RV_NFld
    dec rax
    movsxd rax, eax
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-56]
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-48]
    call RT_ScCursor
    movsxd rax, DWORD PTR RV_CrtStat
    test rax, rax
    sete al
    movzx eax, al
    mov BYTE PTR [rbp-1], al
L1109:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_ScAccept ENDP
)~~" },
{ "CB_ScAccept$Go", R"~~(
CB_ScAccept$Go PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp-8], r10
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_FieldOK
    test al, al
    jnz L1183
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax-28]
    mov QWORD PTR [rbp-16], rax
    mov edx, 80
    mov ecx, 800
    ldmxcsr DWORD PTR SYS__MxOff
    call Beep
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    jmp L1182
L1183:
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_ScStore
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_ScField
    mov rax, QWORD PTR [rbp-8]
    lea rdx, [rax-8]
    movsxd rax, DWORD PTR [rbp+16]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rax-12], 0
    mov rax, QWORD PTR [rbp-8]
    mov BYTE PTR [rax-29], 1
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    test rax, rax
    jge L1184
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax-8]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR RV_NFld
    dec rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
L1184:
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    movsxd rcx, DWORD PTR RV_NFld
    cmp rax, rcx
    jl L1185
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rax-8], 0
L1185:
L1182:
    lea rsp, [rbp]
    pop rbp
    ret
CB_ScAccept$Go ENDP
)~~" },
{ "CB_ScAccept$Finish", R"~~(
CB_ScAccept$Finish PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp-8], r10
    mov QWORD PTR [rbp+16], rcx
    movsxd rax, DWORD PTR [rbp+16]
    test rax, rax
    jne L1187
    movsxd rax, DWORD PTR RV_NFld
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L1190
    mov DWORD PTR [rbp-12], eax
L1188:
    movsxd rax, DWORD PTR [rbp-12]
    lea rcx, RV_Fld
    imul rax, rax, 37
    lea rax, [rcx+rax]
    mov rcx, rax
    call RT_FieldOK
    test al, al
    jnz L1191
    mov rax, QWORD PTR [rbp-8]
    lea rdx, [rax-8]
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rax-12], 0
    mov rax, QWORD PTR [rbp-8]
    mov BYTE PTR [rax-29], 1
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax-28]
    mov QWORD PTR [rbp-32], rax
    mov edx, 80
    mov ecx, 800
    ldmxcsr DWORD PTR SYS__MxOff
    call Beep
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-32]
    mov DWORD PTR [rdx], eax
    jmp L1186
L1191:
L1189:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-24]
    je L1190
    inc DWORD PTR [rbp-12]
    jmp L1188
L1190:
L1187:
    movsxd rax, DWORD PTR [rbp+16]
    mov DWORD PTR RV_CrtStat, eax
    mov rax, QWORD PTR [rbp-8]
    mov BYTE PTR [rax-30], 1
L1186:
    lea rsp, [rbp]
    pop rbp
    ret
CB_ScAccept$Finish ENDP
)~~" },
{ "RT_SetStat", R"~~(
RT_SetStat PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+192]
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+32]
    test rax, rax
    je L1193
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+32]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov rcx, rax
    mov eax, 48
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-8]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+32]
    lea rax, [rax+1]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov ecx, 10
    cdq
    idiv ecx
    movsxd rax, edx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 48
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-8]
    mov BYTE PTR [rdx], al
L1193:
L1192:
    lea rsp, [rbp]
    pop rbp
    ret
RT_SetStat ENDP
)~~" },
{ "CB_FCode", R"~~(
CB_FCode PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    mov DWORD PTR [rbp-4], eax
L1194:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
CB_FCode ENDP
)~~" },
{ "CB_FCheck", R"~~(
CB_FCheck PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 816
    .allocstack 816
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    cmp rax, 10
    jl L1197
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+32]
    test rax, rax
    je L1196
L1197:
    jmp L1195
L1196:
    lea rax, [rbp-256]
    mov QWORD PTR [rbp-520], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    mov rdx, rax
    lea rcx, [rbp-776]
    call SYS__FmtInt
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-520]
    call SYS__SAssign
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    cmp rax, 10
    je L1199
    cmp rax, 35
    je L1200
    cmp rax, 37
    je L1201
    cmp rax, 41
    je L1202
    cmp rax, 42
    je L1203
    cmp rax, 22
    je L1204
    cmp rax, 23
    je L1205
    cmp rax, 21
    je L1206
    cmp rax, 43
    je L1207
    cmp rax, 46
    je L1208
    cmp rax, 47
    je L1209
    cmp rax, 48
    je L1210
    cmp rax, 39
    je L1211
    cmp rax, 49
    je L1212
    cmp rax, 30
    je L1213
    mov r8d, 255
    lea rdx, RC_S_20
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1199:
    mov r8d, 255
    lea rdx, RC_S_21
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1200:
    mov r8d, 255
    lea rdx, RC_S_22
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1201:
    mov r8d, 255
    lea rdx, RC_S_23
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1202:
    mov r8d, 255
    lea rdx, RC_S_24
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1203:
    mov r8d, 255
    lea rdx, RC_S_25
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1204:
    mov r8d, 255
    lea rdx, RC_S_26
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1205:
    mov r8d, 255
    lea rdx, RC_S_27
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1206:
    mov r8d, 255
    lea rdx, RC_S_28
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1207:
    mov r8d, 255
    lea rdx, RC_S_29
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1208:
    mov r8d, 255
    lea rdx, RC_S_30
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1209:
    mov r8d, 255
    lea rdx, RC_S_31
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1210:
    mov r8d, 255
    lea rdx, RC_S_32
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1211:
    mov r8d, 255
    lea rdx, RC_S_33
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1212:
    mov r8d, 255
    lea rdx, RC_S_34
    lea rcx, [rbp-512]
    call SYS__SAssign
    jmp L1198
L1213:
    mov r8d, 255
    lea rdx, RC_S_35
    lea rcx, [rbp-512]
    call SYS__SAssign
L1198:
    mov r8d, 255
    lea rdx, RC_S_36
    lea rcx, [rbp-768]
    call SYS__SAssign
    lea rdx, [rbp-256]
    lea rcx, [rbp-768]
    call SYS__SAppend
    lea rdx, RC_S_37
    lea rcx, [rbp-768]
    call SYS__SAppend
    lea rdx, [rbp-512]
    lea rcx, [rbp-768]
    call SYS__SAppend
    lea rax, [rbp-768]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp+24]
    call RT_Fatal
L1195:
    lea rsp, [rbp]
    pop rbp
    ret
CB_FCheck ENDP
)~~" },
{ "RT_FFlush", R"~~(
RT_FFlush PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+201]
    test rax, rax
    jle L1215
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+209]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+201]
    mov r8, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-4]
    mov rdx, QWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call WriteFile
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    test rax, rax
    jne L1216
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1216:
L1215:
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+201], 0
L1214:
    lea rsp, [rbp]
    pop rbp
    ret
RT_FFlush ENDP
)~~" },
{ "RT_FPut", R"~~(
RT_FPut PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
L1218:
    movsxd rax, DWORD PTR [rbp+32]
    test rax, rax
    jle L1219
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+201]
    cmp rax, 32768
    jne L1220
    mov rcx, QWORD PTR [rbp+16]
    call RT_FFlush
L1220:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+201]
    mov rcx, rax
    mov eax, 32768
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+32]
    cmp rax, rcx
    jle L1221
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR [rbp-4], eax
L1221:
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+209]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+201]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-24]
    call RT_At
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp-16]
    call SYS__Move
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+201]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+201]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp+24]
    call RT_At
    mov QWORD PTR [rbp+24], rax
    movsxd rax, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp+32], eax
    jmp L1218
L1219:
L1217:
    lea rsp, [rbp]
    pop rbp
    ret
RT_FPut ENDP
)~~" },
{ "RT_FGetC", R"~~(
RT_FGetC PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+201]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+205]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jl L1223
    mov DWORD PTR [rbp-8], 0
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+217]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+217]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+205]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    add rax, rcx
    mov rdx, QWORD PTR [rbp-16]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+209]
    mov rdx, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-8]
    mov r8d, 32768
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call ReadFile
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    test rax, rax
    jne L1224
    mov DWORD PTR [rbp-8], 0
L1224:
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+201], 0
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+205]
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    jne L1225
    mov DWORD PTR [rbp-4], -1
    jmp L1222
L1225:
L1223:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+209]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+201]
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR [rbp+16]
    inc DWORD PTR [rax+201]
L1222:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_FGetC ENDP
)~~" },
{ "RT_FSeek", R"~~(
RT_FSeek PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov rcx, rax
    xor r9d, r9d
    xor r8d, r8d
    mov rdx, QWORD PTR [rbp+24]
    ldmxcsr DWORD PTR SYS__MxOff
    call SetFilePointerEx
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L1226:
    lea rsp, [rbp]
    pop rbp
    ret
RT_FSeek ENDP
)~~" },
{ "RT_Grow", R"~~(
RT_Grow PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+245]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, rcx
    jg L1228
    jmp L1227
L1228:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+245]
    imul rax, rax, 2
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 64
    jge L1229
    mov DWORD PTR [rbp-4], 64
L1229:
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    jge L1230
    movsxd rax, DWORD PTR [rbp+24]
    add rax, 64
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L1230:
    mov DWORD PTR SYS__Line, 1825
    movsxd rax, DWORD PTR [rbp-4]
    imul rax, rax, 8
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR [rbp-16], rax
    mov DWORD PTR SYS__Line, 1825
    movsxd rcx, DWORD PTR [rbp-4]
    call SYS__GetMem
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-4]
    imul rax, rax, 8
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp-16]
    call SYS__Fill
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp-24]
    call SYS__Fill
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+245]
    test rax, rax
    jle L1231
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+245]
    imul rax, rax, 8
    mov r8, rax
    mov rdx, QWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp-32]
    call SYS__Move
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+245]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp-32]
    call SYS__Move
    mov DWORD PTR SYS__Line, 1829
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    mov rcx, rax
    call SYS__FreeMem
    mov DWORD PTR SYS__Line, 1829
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov rcx, rax
    call SYS__FreeMem
L1231:
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+225]
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+233]
    mov rax, QWORD PTR [rbp-24]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+245]
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rdx], eax
L1227:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Grow ENDP
)~~" },
{ "RT_PutSlot", R"~~(
RT_PutSlot PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    imul rax, rcx
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_FSeek
    mov BYTE PTR [rbp-5], 32
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    je L1233
    mov BYTE PTR [rbp-5], 42
L1233:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov rcx, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-4]
    mov r8d, 1
    lea rdx, [rbp-5]
    ldmxcsr DWORD PTR SYS__MxOff
    call WriteFile
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    test rax, rax
    jne L1234
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1234:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    test rax, rax
    je L1235
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-4]
    mov rdx, QWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call WriteFile
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    test rax, rax
    jne L1236
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1236:
L1235:
L1232:
    lea rsp, [rbp]
    pop rbp
    ret
RT_PutSlot ENDP
)~~" },
{ "RT_LoadKeyed", R"~~(
RT_LoadKeyed PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov DWORD PTR [rbp-12], 0
L1238:
    mov rcx, QWORD PTR [rbp+16]
    call RT_FGetC
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jge L1241
    jmp L1240
L1241:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 42
    sete al
    movzx eax, al
    mov BYTE PTR [rbp-25], al
    mov DWORD PTR SYS__Line, 1850
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-40], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-40]
    jg L1244
    mov DWORD PTR [rbp-8], eax
L1242:
    mov rcx, QWORD PTR [rbp+16]
    call RT_FGetC
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jge L1245
    mov DWORD PTR [rbp-4], 32
L1245:
    mov rax, QWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-4]
    mov BYTE PTR [rdx], al
L1243:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-40]
    je L1244
    inc DWORD PTR [rbp-8]
    jmp L1242
L1244:
    movsxd rax, DWORD PTR [rbp-12]
    inc rax
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_Grow
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*8]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-24]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    mov QWORD PTR [rbp-40], rax
    movzx eax, BYTE PTR [rbp-25]
    mov rdx, QWORD PTR [rbp-40]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+241]
    mov QWORD PTR [rbp-40], rax
    movsxd rax, DWORD PTR [rbp-12]
    inc rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-40]
    mov DWORD PTR [rdx], eax
    inc DWORD PTR [rbp-12]
L1239:
    jmp L1238
L1240:
L1237:
    lea rsp, [rbp]
    pop rbp
    ret
RT_LoadKeyed ENDP
)~~" },
{ "RT_FreeKeyed", R"~~(
RT_FreeKeyed PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L1249
    mov DWORD PTR [rbp-4], eax
L1247:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    test rax, rax
    je L1250
    mov DWORD PTR SYS__Line, 1860
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    call SYS__FreeMem
L1250:
L1248:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L1249
    inc DWORD PTR [rbp-4]
    jmp L1247
L1249:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+245]
    test rax, rax
    jle L1251
    mov DWORD PTR SYS__Line, 1862
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    mov rcx, rax
    call SYS__FreeMem
    mov DWORD PTR SYS__Line, 1862
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov rcx, rax
    call SYS__FreeMem
L1251:
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+245], 0
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+241], 0
L1246:
    lea rsp, [rbp]
    pop rbp
    ret
RT_FreeKeyed ENDP
)~~" },
{ "RT_GetL", R"~~(
RT_GetL PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_At
    movsxd rax, DWORD PTR [rax]
    mov DWORD PTR [rbp-4], eax
L1252:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_GetL ENDP
)~~" },
{ "RT_PutL", R"~~(
RT_PutL PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_At
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR [rdx], eax
L1253:
    lea rsp, [rbp]
    pop rbp
    ret
RT_PutL ENDP
)~~" },
{ "RT_XRead", R"~~(
RT_XRead PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    xor r9d, r9d
    xor r8d, r8d
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    ldmxcsr DWORD PTR SYS__MxOff
    call SetFilePointerEx
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov DWORD PTR [rbp-12], 0
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-12]
    movsxd r8, DWORD PTR [rbp+40]
    mov rdx, QWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+16]
    ldmxcsr DWORD PTR SYS__MxOff
    call ReadFile
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    test rax, rax
    jne L1255
    mov DWORD PTR [rbp-12], 0
L1255:
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-4], eax
L1254:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_XRead ENDP
)~~" },
{ "RT_XWrite", R"~~(
RT_XWrite PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    xor r9d, r9d
    xor r8d, r8d
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    ldmxcsr DWORD PTR SYS__MxOff
    call SetFilePointerEx
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    mov DWORD PTR [rbp-12], 0
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-12]
    movsxd r8, DWORD PTR [rbp+40]
    mov rdx, QWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+16]
    ldmxcsr DWORD PTR SYS__MxOff
    call WriteFile
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    je L1257
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp+40]
    cmp rax, rcx
    jne L1257
    mov eax, 1
    jmp L1258
L1257:
    xor eax, eax
L1258:
    mov BYTE PTR [rbp-1], al
L1256:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
RT_XWrite ENDP
)~~" },
{ "RT_XSize", R"~~(
RT_XSize PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp-24], 0
    mov r9d, 2
    lea r8, [rbp-24]
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    ldmxcsr DWORD PTR SYS__MxOff
    call SetFilePointerEx
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    mov rax, QWORD PTR [rbp-24]
    mov QWORD PTR [rbp-8], rax
L1259:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
RT_XSize ENDP
)~~" },
{ "RT_IxFlushFrame", R"~~(
RT_IxFlushFrame PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx+1109]
    movzx eax, BYTE PTR [rax]
    test al, al
    jz L1261
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*4+85]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    imul rax, rcx
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*8+1365]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+8]
    mov r9, rax
    mov r8, QWORD PTR [rbp-40]
    mov rdx, QWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp-16]
    call RT_XWrite
    test al, al
    jnz L1262
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1262:
L1261:
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx+1109]
    mov BYTE PTR [rax], 0
L1260:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxFlushFrame ENDP
)~~" },
{ "RT_IxPage", R"~~(
RT_IxPage PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+24]
    and rax, 255
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*8+1365]
    mov rax, QWORD PTR [rax]
    test rax, rax
    jne L1264
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*8+1365]
    mov QWORD PTR [rbp-32], rax
    mov DWORD PTR SYS__Line, 1901
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    call SYS__GetMem
    mov rdx, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*4+85]
    mov DWORD PTR [rax], 0
L1264:
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*4+85]
    movsxd rax, DWORD PTR [rax]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    je L1265
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*4+85]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    je L1266
    movsxd rdx, DWORD PTR [rbp-20]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFlushFrame
L1266:
    mov rax, QWORD PTR [rbp-16]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    imul rax, rcx
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*8+1365]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+8]
    mov r9, rax
    mov r8, QWORD PTR [rbp-56]
    mov rdx, QWORD PTR [rbp-48]
    mov rcx, QWORD PTR [rbp-32]
    call RT_XRead
    mov DWORD PTR [rbp-24], eax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, rcx
    jge L1267
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*8+1365]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp-24]
    call RT_At
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+8]
    movsxd rcx, DWORD PTR [rbp-24]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp-32]
    call SYS__Fill
L1267:
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*4+85]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rdx], eax
L1265:
    movzx eax, BYTE PTR [rbp+32]
    test al, al
    jz L1268
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx+1109]
    mov BYTE PTR [rax], 1
L1268:
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-20]
    lea rax, [rax+rcx*8+1365]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-8], rax
L1263:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxPage ENDP
)~~" },
{ "RT_IxHeader", R"~~(
RT_IxHeader PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3437]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+8]
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp-24]
    call SYS__Fill
    mov rax, QWORD PTR [rbp-24]
    mov BYTE PTR [rax], 67
    mov rax, QWORD PTR [rbp-24]
    mov BYTE PTR [rax+1], 79
    mov rax, QWORD PTR [rbp-24]
    mov BYTE PTR [rax+2], 66
    mov rax, QWORD PTR [rbp-24]
    mov BYTE PTR [rax+3], 54
    mov rax, QWORD PTR [rbp-24]
    mov BYTE PTR [rax+4], 52
    mov rax, QWORD PTR [rbp-24]
    mov BYTE PTR [rax+5], 73
    mov rax, QWORD PTR [rbp-24]
    mov BYTE PTR [rax+6], 88
    mov rax, QWORD PTR [rbp-24]
    mov BYTE PTR [rax+7], 49
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+8]
    mov r8, rax
    mov edx, 8
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    mov edx, 12
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    mov r8, rax
    mov edx, 16
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    movzx eax, BYTE PTR [rbp+24]
    mov r8, rax
    mov edx, 20
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+12]
    mov r8, rax
    mov edx, 24
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+16]
    mov r8, rax
    mov edx, 28
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+20]
    mov r8, rax
    mov edx, 32
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+24]
    mov r8, rax
    mov edx, 36
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    mov edx, 40
    mov rcx, QWORD PTR [rbp-24]
    call RT_At
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+28]
    mov rdx, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L1272
    mov DWORD PTR [rbp-12], eax
L1270:
    movsxd rax, DWORD PTR [rbp-12]
    imul rax, rax, 16
    movsxd rax, eax
    mov rcx, rax
    mov eax, 48
    add rax, rcx
    movsxd rax, eax
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-40]
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    movsxd rax, DWORD PTR [rbp-12]
    imul rax, rax, 16
    movsxd rax, eax
    mov rcx, rax
    mov eax, 52
    add rax, rcx
    movsxd rax, eax
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-40]
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    movsxd rax, DWORD PTR [rbp-12]
    imul rax, rax, 16
    movsxd rax, eax
    mov rcx, rax
    mov eax, 56
    add rax, rcx
    movsxd rax, eax
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+8]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-40]
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    movsxd rax, DWORD PTR [rbp-12]
    imul rax, rax, 16
    movsxd rax, eax
    mov rcx, rax
    mov eax, 60
    add rax, rcx
    movsxd rax, eax
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*4+36]
    movsxd rax, DWORD PTR [rax]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-40]
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
L1271:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-32]
    je L1272
    inc DWORD PTR [rbp-12]
    jmp L1270
L1272:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+8]
    mov r9, rax
    mov r8, QWORD PTR [rbp-24]
    xor edx, edx
    mov rcx, QWORD PTR [rbp-32]
    call RT_XWrite
    test al, al
    jnz L1273
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1273:
    mov rax, QWORD PTR [rbp-8]
    lea rdx, [rax+68]
    movzx eax, BYTE PTR [rbp+24]
    mov BYTE PTR [rdx], al
L1269:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxHeader ENDP
)~~" },
{ "RT_IxTouch", R"~~(
RT_IxTouch PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    movzx eax, BYTE PTR [rax+68]
    test al, al
    jnz L1275
    mov edx, 1
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxHeader
L1275:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    inc DWORD PTR [rax+69]
L1274:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxTouch ENDP
)~~" },
{ "RT_IxNew", R"~~(
RT_IxNew PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+12]
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+12]
    mov rdx, rax
    mov r8d, 1
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+8]
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp-24]
    call SYS__Fill
    mov rax, QWORD PTR [rbp-16]
    inc DWORD PTR [rax+12]
L1276:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxNew ENDP
)~~" },
{ "RT_IxCmp", R"~~(
RT_IxCmp PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov DWORD PTR [rbp-4], 0
    movsxd rax, DWORD PTR [rbp+32]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L1280
    mov DWORD PTR [rbp-8], eax
L1278:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    sub rax, rcx
    movsx rax, ax
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    je L1281
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-4], eax
    jmp L1277
L1281:
L1279:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    je L1280
    inc DWORD PTR [rbp-8]
    jmp L1278
L1280:
L1277:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxCmp ENDP
)~~" },
{ "RT_IxPos", R"~~(
RT_IxPos PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov DWORD PTR [rbp-8], 0
    mov edx, 4
    mov rcx, QWORD PTR [rbp+16]
    call RT_GetL
    mov DWORD PTR [rbp-12], eax
L1283:
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    cmp rax, rcx
    jge L1284
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    mov eax, eax
    shr rax, 1
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
    movsxd rax, DWORD PTR [rbp+32]
    add rax, 12
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-16]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_At
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp+32]
    add rax, 8
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp-32]
    call RT_IxCmp
    mov DWORD PTR [rbp-20], eax
    movsxd rax, DWORD PTR [rbp-20]
    test rax, rax
    jl L1286
    movzx eax, BYTE PTR [rbp+40]
    test al, al
    jz L1285
    movsxd rax, DWORD PTR [rbp-20]
    test rax, rax
    jne L1285
L1286:
    movsxd rax, DWORD PTR [rbp-16]
    inc rax
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    jmp L1287
L1285:
    movsxd rax, DWORD PTR [rbp-16]
    mov DWORD PTR [rbp-12], eax
L1287:
    jmp L1283
L1284:
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rbp-4], eax
L1282:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxPos ENDP
)~~" },
{ "RT_IxMake", R"~~(
RT_IxMake PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-8], eax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+32]
    call RT_At
    mov rcx, rax
    movsxd r8, DWORD PTR [rbp-8]
    mov rdx, QWORD PTR [rbp+40]
    call SYS__Move
    mov eax, 7
    mov DWORD PTR [rbp-4], eax
L1289:
    mov rax, QWORD PTR [rbp+40]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+48]
    and rax, 255
    mov rdx, QWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+48]
    shr rax, 8
    mov QWORD PTR [rbp+48], rax
L1290:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 0
    je L1291
    dec DWORD PTR [rbp-4]
    jmp L1289
L1291:
L1288:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxMake ENDP
)~~" },
{ "RT_IxFind", R"~~(
RT_IxFind PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*4+36]
    movsxd rax, DWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+48]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-8], rax
L1293:
    mov rax, QWORD PTR [rbp-8]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1294
    mov r9d, 1
    movsxd r8, DWORD PTR [rbp-16]
    mov rdx, QWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp-8]
    call RT_IxPos
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    jge L1295
    mov DWORD PTR [rbp-12], 0
L1295:
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-16]
    add rax, 12
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-12]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-16]
    add rax, rcx
    movsxd rax, eax
    add rax, 8
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-8]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+48]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-8], rax
    jmp L1293
L1294:
    mov rax, QWORD PTR [rbp+56]
    mov QWORD PTR [rbp-24], rax
    movzx r9d, BYTE PTR [rbp+40]
    movsxd r8, DWORD PTR [rbp-16]
    mov rdx, QWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp-8]
    call RT_IxPos
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
L1296:
    mov rax, QWORD PTR [rbp+56]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-24], rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-8]
    call RT_GetL
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jl L1297
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rbp-24], rax
    mov edx, 8
    mov rcx, QWORD PTR [rbp-8]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+56]
    mov DWORD PTR [rax], 0
    mov rax, QWORD PTR [rbp+48]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    jne L1298
    jmp L1292
L1298:
    mov rax, QWORD PTR [rbp+48]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-8], rax
    jmp L1296
L1297:
L1292:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxFind ENDP
)~~" },
{ "RT_IxFindBack", R"~~(
RT_IxFindBack PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*4+36]
    movsxd rax, DWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+48]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-8], rax
L1300:
    mov rax, QWORD PTR [rbp-8]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1301
    mov rax, QWORD PTR [rbp+32]
    test rax, rax
    jne L1302
    mov edx, 4
    mov rcx, QWORD PTR [rbp-8]
    call RT_GetL
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    jmp L1303
L1302:
    mov r9d, 1
    movsxd r8, DWORD PTR [rbp-16]
    mov rdx, QWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp-8]
    call RT_IxPos
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
L1303:
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    jge L1304
    mov DWORD PTR [rbp-12], 0
L1304:
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-16]
    add rax, 12
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-12]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-16]
    add rax, rcx
    movsxd rax, eax
    add rax, 8
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-8]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+48]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-8], rax
    jmp L1300
L1301:
    mov rax, QWORD PTR [rbp+32]
    test rax, rax
    jne L1305
    mov rax, QWORD PTR [rbp+56]
    mov QWORD PTR [rbp-24], rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-8]
    call RT_GetL
    dec rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    jmp L1306
L1305:
    mov rax, QWORD PTR [rbp+56]
    mov QWORD PTR [rbp-24], rax
    movzx r9d, BYTE PTR [rbp+40]
    movsxd r8, DWORD PTR [rbp-16]
    mov rdx, QWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp-8]
    call RT_IxPos
    dec rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
L1306:
L1307:
    mov rax, QWORD PTR [rbp+56]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    jge L1308
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rbp-24], rax
    mov edx, 12
    mov rcx, QWORD PTR [rbp-8]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+48]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    jne L1309
    jmp L1299
L1309:
    mov rax, QWORD PTR [rbp+48]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    xor r8d, r8d
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+56]
    mov QWORD PTR [rbp-24], rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-8]
    call RT_GetL
    dec rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    jmp L1307
L1308:
L1299:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxFindBack ENDP
)~~" },
{ "RT_IxEntry", R"~~(
RT_IxEntry PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    add rax, 12
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_At
    mov QWORD PTR [rbp-8], rax
L1310:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxEntry ENDP
)~~" },
{ "RT_IxSlot", R"~~(
RT_IxSlot PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    movsxd r9, DWORD PTR [rbp+40]
    movsxd r8, DWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxEntry
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    add rax, 8
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_GetL
    mov DWORD PTR [rbp-4], eax
L1311:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxSlot ENDP
)~~" },
{ "RT_IxPut", R"~~(
RT_IxPut PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+56]
    mov BYTE PTR [rax], 0
    mov r8d, 1
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-16], rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-16]
    call RT_GetL
    mov DWORD PTR [rbp-20], eax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+8]
    sub rax, 16
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp+40]
    test rcx, rcx
    jz E1313
    cqo
    idiv rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-24], eax
    movsxd rax, DWORD PTR [rbp-20]
    movsxd rcx, DWORD PTR [rbp-24]
    cmp rax, rcx
    jge L1314
    movsxd rax, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_At
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp+32]
    inc rax
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_At
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp-20]
    movsxd rcx, DWORD PTR [rbp+32]
    sub rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-56]
    mov rcx, QWORD PTR [rbp-48]
    call SYS__Move
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_At
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+40]
    mov rcx, QWORD PTR [rbp-48]
    call SYS__Move
    movsxd rax, DWORD PTR [rbp-20]
    inc rax
    movsxd rax, eax
    mov r8, rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-16]
    call RT_PutL
    jmp L1312
L1314:
    mov edx, 16
    mov rcx, QWORD PTR [rbp-16]
    call RT_At
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3437]
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-56]
    mov rcx, QWORD PTR [rbp-48]
    call SYS__Move
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3437]
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-56]
    call RT_At
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+40]
    mov rcx, QWORD PTR [rbp-48]
    call SYS__Move
    movsxd rax, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_At
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3437]
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp+32]
    inc rax
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-56]
    call RT_At
    mov QWORD PTR [rbp-64], rax
    movsxd rax, DWORD PTR [rbp-20]
    movsxd rcx, DWORD PTR [rbp+32]
    sub rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-64]
    mov rcx, QWORD PTR [rbp-48]
    call SYS__Move
    inc DWORD PTR [rbp-20]
    mov rax, QWORD PTR [rbp-16]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-37], al
    mov edx, 8
    mov rcx, QWORD PTR [rbp-16]
    call RT_GetL
    mov DWORD PTR [rbp-36], eax
    movsxd rax, DWORD PTR [rbp-20]
    mov ecx, 2
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov DWORD PTR [rbp-28], eax
    movsxd rax, DWORD PTR [rbp-20]
    dec rax
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, rcx
    jne L1315
    movsxd rax, DWORD PTR [rbp-36]
    test rax, rax
    jne L1315
    movsxd rax, DWORD PTR [rbp-20]
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-28], eax
L1315:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3437]
    mov QWORD PTR [rbp-48], rax
    mov edx, 16
    mov rcx, QWORD PTR [rbp-16]
    call RT_At
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp-28]
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-56]
    mov rcx, QWORD PTR [rbp-48]
    call SYS__Move
    movsxd r8, DWORD PTR [rbp-28]
    mov edx, 4
    mov rcx, QWORD PTR [rbp-16]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+12]
    mov r8, rax
    mov edx, 8
    mov rcx, QWORD PTR [rbp-16]
    call RT_PutL
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxNew
    mov DWORD PTR [rbp-32], eax
    mov r8d, 1
    movsxd rdx, DWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    mov rdx, rax
    movzx eax, BYTE PTR [rbp-37]
    mov BYTE PTR [rdx], al
    movsxd rax, DWORD PTR [rbp-20]
    movsxd rcx, DWORD PTR [rbp-28]
    sub rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-16]
    call RT_PutL
    movsxd r8, DWORD PTR [rbp-36]
    mov edx, 8
    mov rcx, QWORD PTR [rbp-16]
    call RT_PutL
    movsxd r8, DWORD PTR [rbp+24]
    mov edx, 12
    mov rcx, QWORD PTR [rbp-16]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3437]
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp-28]
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-48]
    call RT_At
    mov QWORD PTR [rbp-56], rax
    mov edx, 16
    mov rcx, QWORD PTR [rbp-16]
    call RT_At
    mov QWORD PTR [rbp-64], rax
    movsxd rax, DWORD PTR [rbp-20]
    movsxd rcx, DWORD PTR [rbp-28]
    sub rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-64]
    mov rcx, QWORD PTR [rbp-56]
    call SYS__Move
    movsxd rax, DWORD PTR [rbp-36]
    test rax, rax
    je L1316
    mov r8d, 1
    movsxd rdx, DWORD PTR [rbp-36]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-16], rax
    movsxd r8, DWORD PTR [rbp-32]
    mov edx, 12
    mov rcx, QWORD PTR [rbp-16]
    call RT_PutL
L1316:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3437]
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp-28]
    movsxd rcx, DWORD PTR [rbp+40]
    imul rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-48]
    call RT_At
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3429]
    mov QWORD PTR [rbp-64], rax
    movsxd rax, DWORD PTR [rbp+40]
    sub rax, 4
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-64]
    mov rcx, QWORD PTR [rbp-56]
    call SYS__Move
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3429]
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp+40]
    sub rax, 4
    movsxd rax, eax
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp-48]
    call RT_PutL
    mov rax, QWORD PTR [rbp+56]
    mov BYTE PTR [rax], 1
L1312:
    lea rsp, [rbp]
    pop rbp
    ret
E1313:
    mov ecx, 200
    mov edx, 2005
    call SYS__RunErr
    int 3
RT_IxPut ENDP
)~~" },
{ "RT_IxIns", R"~~(
RT_IxIns PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-16], eax
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp-8]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    je L1318
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+32]
    mov QWORD PTR [rbp-32], rax
    mov r9d, 1
    movsxd r8, DWORD PTR [rbp-16]
    mov rdx, QWORD PTR [rbp+40]
    mov rcx, QWORD PTR [rbp-8]
    call RT_IxPos
    mov QWORD PTR [rbp-40], rax
    movsxd rax, DWORD PTR [rbp-16]
    add rax, 12
    movsxd rax, eax
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rsp+40], rax
    mov rax, QWORD PTR [rbp+40]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp-48]
    mov r8, QWORD PTR [rbp-40]
    mov rdx, QWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp-24]
    call RT_IxPut
    jmp L1317
L1318:
    mov r9d, 1
    movsxd r8, DWORD PTR [rbp-16]
    mov rdx, QWORD PTR [rbp+40]
    mov rcx, QWORD PTR [rbp-8]
    call RT_IxPos
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    jge L1319
    mov DWORD PTR [rbp-12], 0
L1319:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-16]
    add rax, 12
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-12]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-16]
    add rax, rcx
    movsxd rax, eax
    add rax, 8
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-8]
    call RT_GetL
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp+40]
    mov r8, QWORD PTR [rbp-40]
    mov rdx, QWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp-24]
    call RT_IxIns
    mov rax, QWORD PTR [rbp+48]
    movzx eax, BYTE PTR [rax]
    test al, al
    jz L1320
    movsxd rax, DWORD PTR [rbp-12]
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-16]
    add rax, 12
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov rax, QWORD PTR [rax+3429]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rsp+40], rax
    mov rax, QWORD PTR [rbp-40]
    mov QWORD PTR [rsp+32], rax
    mov r9, QWORD PTR [rbp-32]
    mov r8, QWORD PTR [rbp-24]
    movsxd rdx, DWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPut
L1320:
L1317:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxIns ENDP
)~~" },
{ "RT_IxAdd", R"~~(
RT_IxAdd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-12], eax
    mov QWORD PTR [rbp-40], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+8]
    test rax, rax
    je L1322
    mov rax, QWORD PTR [rbp-8]
    inc QWORD PTR [rax+28]
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+28]
    mov QWORD PTR [rbp-40], rax
L1322:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov r9, rax
    mov rax, QWORD PTR [rbp-40]
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxMake
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp-12]
    add rax, 8
    movsxd rax, eax
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+40]
    mov rcx, QWORD PTR [rbp-48]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*4+36]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov r9, rax
    lea rax, [rbp-17]
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-48]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxIns
    movzx eax, BYTE PTR [rbp-17]
    test al, al
    jz L1323
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxNew
    mov DWORD PTR [rbp-16], eax
    mov r8d, 1
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-32], rax
    mov r8d, 2
    mov edx, 4
    mov rcx, QWORD PTR [rbp-32]
    call RT_PutL
    mov eax, 16
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    add rax, 8
    movsxd rax, eax
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*4+36]
    movsxd rax, DWORD PTR [rax]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-48]
    mov rcx, QWORD PTR [rbp-32]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3429]
    mov QWORD PTR [rbp-48], rax
    mov eax, 16
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    add rax, 12
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-32]
    call RT_At
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp-12]
    add rax, 12
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-56]
    mov rcx, QWORD PTR [rbp-48]
    call SYS__Move
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*4+36]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
L1323:
L1321:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxAdd ENDP
)~~" },
{ "RT_IxDel", R"~~(
RT_IxDel PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 112
    .allocstack 112
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-12], eax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov r9, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxMake
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov r8, rax
    lea rax, [rbp-20]
    mov QWORD PTR [rsp+40], rax
    lea rax, [rbp-16]
    mov QWORD PTR [rsp+32], rax
    xor r9d, r9d
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFind
L1325:
    movsxd rax, DWORD PTR [rbp-16]
    test rax, rax
    je L1326
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-32], rax
L1327:
    movsxd rax, DWORD PTR [rbp-20]
    mov QWORD PTR [rbp-40], rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-32]
    call RT_GetL
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    cmp rax, rcx
    jge L1328
    movsxd rax, DWORD PTR [rbp-12]
    add rax, 12
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-20]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-12]
    add rax, rcx
    movsxd rax, eax
    add rax, 8
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-32]
    call RT_GetL
    movsxd rcx, DWORD PTR [rbp+40]
    cmp rax, rcx
    jne L1329
    mov r8d, 1
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-32], rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-32]
    call RT_GetL
    mov DWORD PTR [rbp-24], eax
    movsxd rax, DWORD PTR [rbp-20]
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-40], rax
    movsxd rax, DWORD PTR [rbp-12]
    add rax, 12
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-32]
    call RT_At
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp-12]
    add rax, 12
    movsxd rax, eax
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-20]
    imul rax, rcx
    movsxd rax, eax
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-32]
    call RT_At
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp-20]
    sub rax, rcx
    movsxd rax, eax
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-64], rax
    movsxd rax, DWORD PTR [rbp-12]
    add rax, 12
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-64]
    imul rax, rcx
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-56]
    mov rcx, QWORD PTR [rbp-48]
    call SYS__Move
    movsxd rax, DWORD PTR [rbp-24]
    dec rax
    movsxd rax, eax
    mov r8, rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-32]
    call RT_PutL
    jmp L1324
L1329:
    inc DWORD PTR [rbp-20]
    jmp L1327
L1328:
    mov edx, 8
    mov rcx, QWORD PTR [rbp-32]
    call RT_GetL
    mov DWORD PTR [rbp-16], eax
    mov DWORD PTR [rbp-20], 0
    jmp L1325
L1326:
L1324:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxDel ENDP
)~~" },
{ "RT_IxHas", R"~~(
RT_IxHas PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    mov rax, QWORD PTR [rax+3421]
    mov r9, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxMake
    mov rax, QWORD PTR [rbp-16]
    mov rax, QWORD PTR [rax+3421]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+40]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+48]
    mov QWORD PTR [rsp+40], rax
    mov rax, QWORD PTR [rbp-32]
    mov QWORD PTR [rsp+32], rax
    xor r9d, r9d
    mov r8, QWORD PTR [rbp-24]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFind
    mov BYTE PTR [rbp-1], 0
    mov rax, QWORD PTR [rbp+40]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    je L1331
    mov rax, QWORD PTR [rbp+40]
    movsxd rax, DWORD PTR [rax]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+48]
    movsxd rax, DWORD PTR [rax]
    mov r9, rax
    mov r8, QWORD PTR [rbp-24]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxEntry
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-16]
    mov rax, QWORD PTR [rax+3421]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-40]
    mov rcx, QWORD PTR [rbp-32]
    call RT_IxCmp
    test rax, rax
    sete al
    movzx eax, al
    mov BYTE PTR [rbp-1], al
L1331:
L1330:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxHas ENDP
)~~" },
{ "RT_DatRead", R"~~(
RT_DatRead PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    imul rax, rcx
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov r9, rax
    mov r8, QWORD PTR [rbp+32]
    mov rdx, QWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp-16]
    call RT_XRead
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    cmp rax, rcx
    sete al
    movzx eax, al
    mov BYTE PTR [rbp-1], al
L1332:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
RT_DatRead ENDP
)~~" },
{ "RT_DatWrite", R"~~(
RT_DatWrite PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov rax, QWORD PTR [rax+3445]
    mov rcx, rax
    mov rax, QWORD PTR [rbp+32]
    cmp rax, rcx
    je L1334
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov rax, QWORD PTR [rax+3445]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-8]
    mov rcx, QWORD PTR [rbp+32]
    call SYS__Move
L1334:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov rax, QWORD PTR [rax+3445]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, QWORD PTR [rbp-8]
    lea rax, [rcx+rax]
    mov rdx, rax
    movzx eax, BYTE PTR [rbp+40]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    imul rax, rcx
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov rax, QWORD PTR [rax+3445]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov r9, rax
    mov r8, QWORD PTR [rbp-32]
    mov rdx, QWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp-8]
    call RT_XWrite
    test al, al
    jnz L1335
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1335:
L1333:
    lea rsp, [rbp]
    pop rbp
    ret
RT_DatWrite ENDP
)~~" },
{ "RT_IxStart", R"~~(
RT_IxStart PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov DWORD PTR SYS__Line, 2087
    mov ecx, 3453
    call SYS__GetMem
    mov QWORD PTR [rbp-8], rax
    xor r8d, r8d
    mov edx, 3453
    mov rcx, QWORD PTR [rbp-8]
    call SYS__Fill
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+249]
    mov rax, QWORD PTR [rbp-8]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp-8]
    mov rdx, rax
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR [rdx], rax
    mov DWORD PTR [rbp-16], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L1339
    mov DWORD PTR [rbp-12], eax
L1337:
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    add rax, 12
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-16]
    cmp rax, rcx
    jle L1340
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    add rax, 12
    movsxd rax, eax
    mov DWORD PTR [rbp-16], eax
L1340:
L1338:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-24]
    je L1339
    inc DWORD PTR [rbp-12]
    jmp L1337
L1339:
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rax+8], 4096
L1341:
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+8]
    sub rax, 16
    movsxd rax, eax
    movsxd rcx, DWORD PTR [rbp-16]
    test rcx, rcx
    jz E1343
    cqo
    idiv rcx
    movsxd rax, eax
    cmp rax, 8
    jge L1342
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+8]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+8]
    imul rax, rax, 2
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    jmp L1341
L1342:
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+3413]
    mov QWORD PTR [rbp-24], rax
    mov DWORD PTR SYS__Line, 2091
    movsxd rcx, DWORD PTR [rbp-16]
    call SYS__GetMem
    mov rdx, QWORD PTR [rbp-24]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+3421]
    mov QWORD PTR [rbp-24], rax
    mov DWORD PTR SYS__Line, 2091
    movsxd rcx, DWORD PTR [rbp-16]
    call SYS__GetMem
    mov rdx, QWORD PTR [rbp-24]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+3429]
    mov QWORD PTR [rbp-24], rax
    mov DWORD PTR SYS__Line, 2091
    movsxd rcx, DWORD PTR [rbp-16]
    call SYS__GetMem
    mov rdx, QWORD PTR [rbp-24]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+3437]
    mov QWORD PTR [rbp-24], rax
    mov DWORD PTR SYS__Line, 2091
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+8]
    movsxd rcx, DWORD PTR [rbp-16]
    add rax, rcx
    movsxd rax, eax
    mov rcx, rax
    call SYS__GetMem
    mov rdx, QWORD PTR [rbp-24]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+3445]
    mov QWORD PTR [rbp-24], rax
    mov DWORD PTR SYS__Line, 2091
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    call SYS__GetMem
    mov rdx, QWORD PTR [rbp-24]
    mov QWORD PTR [rdx], rax
L1336:
    lea rsp, [rbp]
    pop rbp
    ret
E1343:
    mov ecx, 200
    mov edx, 2090
    call SYS__RunErr
    int 3
RT_IxStart ENDP
)~~" },
{ "RT_IxEmpty", R"~~(
RT_IxEmpty PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    xor r9d, r9d
    xor r8d, r8d
    xor edx, edx
    ldmxcsr DWORD PTR SYS__MxOff
    call SetFilePointerEx
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    ldmxcsr DWORD PTR SYS__MxOff
    call SetEndOfFile
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rax+12], 1
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rax+16], 0
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rax+20], 0
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rax+24], 0
    mov rax, QWORD PTR [rbp-8]
    mov QWORD PTR [rax+28], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L1347
    mov DWORD PTR [rbp-12], eax
L1345:
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxNew
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*4+36]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    mov r8d, 1
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-24]
    mov BYTE PTR [rax], 1
L1346:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-32]
    je L1347
    inc DWORD PTR [rbp-12]
    jmp L1345
L1347:
    mov edx, 1
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxHeader
L1344:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxEmpty ENDP
)~~" },
{ "RT_IxStop", R"~~(
RT_IxStop PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp-8]
    test rax, rax
    jne L1349
    jmp L1348
L1349:
    movzx eax, BYTE PTR [rbp+24]
    test al, al
    jz L1350
    mov rax, QWORD PTR [rbp-8]
    movzx eax, BYTE PTR [rax+68]
    test al, al
    jz L1350
    xor eax, eax
    mov DWORD PTR [rbp-12], eax
L1351:
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*8+1365]
    mov rax, QWORD PTR [rax]
    test rax, rax
    je L1354
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*4+85]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    je L1355
    movsxd rdx, DWORD PTR [rbp-12]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFlushFrame
L1355:
L1354:
L1352:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 255
    je L1353
    inc DWORD PTR [rbp-12]
    jmp L1351
L1353:
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxHeader
L1350:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
    xor eax, eax
    mov DWORD PTR [rbp-12], eax
L1356:
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*8+1365]
    mov rax, QWORD PTR [rax]
    test rax, rax
    je L1359
    mov DWORD PTR SYS__Line, 2111
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*8+1365]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    call SYS__FreeMem
L1359:
L1357:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, 255
    je L1358
    inc DWORD PTR [rbp-12]
    jmp L1356
L1358:
    mov DWORD PTR SYS__Line, 2112
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3413]
    mov rcx, rax
    call SYS__FreeMem
    mov DWORD PTR SYS__Line, 2112
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov rcx, rax
    call SYS__FreeMem
    mov DWORD PTR SYS__Line, 2112
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3429]
    mov rcx, rax
    call SYS__FreeMem
    mov DWORD PTR SYS__Line, 2112
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3437]
    mov rcx, rax
    call SYS__FreeMem
    mov DWORD PTR SYS__Line, 2112
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3445]
    mov rcx, rax
    call SYS__FreeMem
    mov DWORD PTR SYS__Line, 2113
    mov rcx, QWORD PTR [rbp-8]
    call SYS__FreeMem
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rax+249], 0
L1348:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxStop ENDP
)~~" },
{ "RT_IxRebuild", R"~~(
RT_IxRebuild PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxEmpty
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov DWORD PTR [rbp-12], 0
    mov DWORD PTR SYS__Line, 2118
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR [rbp-24], rax
L1361:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-12]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    imul rax, rcx
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov r9, rax
    mov r8, QWORD PTR [rbp-24]
    mov rdx, QWORD PTR [rbp-48]
    mov rcx, QWORD PTR [rbp-32]
    call RT_XRead
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-56]
    cmp rax, rcx
    jl L1362
    mov rax, QWORD PTR [rbp-24]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    je L1363
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L1366
    mov DWORD PTR [rbp-16], eax
L1364:
    movsxd r9, DWORD PTR [rbp-12]
    mov r8, QWORD PTR [rbp-24]
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxAdd
L1365:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-32]
    je L1366
    inc DWORD PTR [rbp-16]
    jmp L1364
L1366:
    mov rax, QWORD PTR [rbp-8]
    inc DWORD PTR [rax+24]
    jmp L1367
L1363:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    cmp rax, 4
    jl L1368
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+20]
    mov r8, rax
    xor edx, edx
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+20]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-12]
    inc rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-32]
    mov DWORD PTR [rdx], eax
    xor r9d, r9d
    mov r8, QWORD PTR [rbp-24]
    movsxd rdx, DWORD PTR [rbp-12]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DatWrite
L1368:
L1367:
    inc DWORD PTR [rbp-12]
    jmp L1361
L1362:
    mov rax, QWORD PTR [rbp-8]
    lea rdx, [rax+16]
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rdx], eax
    mov DWORD PTR SYS__Line, 2126
    mov rcx, QWORD PTR [rbp-24]
    call SYS__FreeMem
L1360:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxRebuild ENDP
)~~" },
{ "RT_XOpen", R"~~(
RT_XOpen PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, 080000000h
    mov QWORD PTR [rbp-16], rax
    movzx eax, BYTE PTR [rbp+24]
    test al, al
    jz L1370
    mov rax, 0C0000000h
    mov QWORD PTR [rbp-16], rax
L1370:
    xor eax, eax
    mov QWORD PTR [rsp+48], rax
    mov eax, 128
    mov QWORD PTR [rsp+40], rax
    movsxd rax, DWORD PTR [rbp+32]
    mov QWORD PTR [rsp+32], rax
    xor r9d, r9d
    mov r8d, 1
    mov rdx, QWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    ldmxcsr DWORD PTR SYS__MxOff
    call CreateFileA
    ldmxcsr DWORD PTR SYS__MxOn
    mov QWORD PTR [rbp-8], rax
L1369:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
RT_XOpen ENDP
)~~" },
{ "RT_OldLayout", R"~~(
RT_OldLayout PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov BYTE PTR [rbp-1], 0
    mov r8d, 3
    xor edx, edx
    mov rcx, QWORD PTR [rbp+24]
    call RT_XOpen
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, -1
    jne L1372
    jmp L1371
L1372:
    mov DWORD PTR SYS__Line, 2137
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR [rbp-32], rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_XSize
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    test rcx, rcx
    jz E1374
    cqo
    idiv rcx
    mov rax, rdx
    test rax, rax
    jne L1373
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov r9, rax
    mov r8, QWORD PTR [rbp-32]
    xor edx, edx
    mov rcx, QWORD PTR [rbp-16]
    call RT_XRead
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-48]
    cmp rax, rcx
    jne L1373
    mov rax, QWORD PTR [rbp-32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 42
    je L1377
    mov rax, QWORD PTR [rbp-32]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    jne L1375
L1377:
    mov rax, QWORD PTR [rbp-32]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, QWORD PTR [rbp-40]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    je L1375
    mov rax, QWORD PTR [rbp-32]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, QWORD PTR [rbp-48]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 10
    je L1375
    mov rax, QWORD PTR [rbp-32]
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, QWORD PTR [rbp-56]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    jl L1375
    mov eax, 1
    jmp L1376
L1375:
    xor eax, eax
L1376:
    mov BYTE PTR [rbp-1], al
L1373:
    mov DWORD PTR SYS__Line, 2140
    mov rcx, QWORD PTR [rbp-32]
    call SYS__FreeMem
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
L1371:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
E1374:
    mov ecx, 200
    mov edx, 2138
    call SYS__RunErr
    int 3
RT_OldLayout ENDP
)~~" },
{ "RT_Convert", R"~~(
RT_Convert PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 112
    .allocstack 112
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    lea rcx, RV_PathO
    ldmxcsr DWORD PTR SYS__MxOff
    call DeleteFileA
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
    lea rdx, RV_PathO
    mov rcx, QWORD PTR [rbp+24]
    ldmxcsr DWORD PTR SYS__MxOff
    call MoveFileA
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
    mov r8d, 3
    xor edx, edx
    lea rcx, RV_PathO
    call RT_XOpen
    mov QWORD PTR [rbp-8], rax
    mov r8d, 2
    mov edx, 1
    lea rcx, RV_PathD
    call RT_XOpen
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-8]
    cmp rax, -1
    je L1379
    mov rax, QWORD PTR [rbp-16]
    cmp rax, -1
    je L1379
    mov DWORD PTR SYS__Line, 2148
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    add rax, 2
    movsxd rax, eax
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR [rbp-40], rax
    mov DWORD PTR [rbp-24], 0
    mov DWORD PTR [rbp-28], 0
L1380:
    movsxd rax, DWORD PTR [rbp-24]
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-56]
    imul rax, rcx
    mov QWORD PTR [rbp-64], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov r9, rax
    mov r8, QWORD PTR [rbp-40]
    mov rdx, QWORD PTR [rbp-64]
    mov rcx, QWORD PTR [rbp-8]
    call RT_XRead
    mov QWORD PTR [rbp-72], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-72]
    cmp rax, rcx
    jne L1381
    mov rax, QWORD PTR [rbp-40]
    movzx eax, BYTE PTR [rax]
    cmp rax, 42
    jne L1382
    mov rax, QWORD PTR [rbp-40]
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-56]
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 10
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-56], rax
    movsxd rax, DWORD PTR [rbp-28]
    mov QWORD PTR [rbp-64], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-64]
    imul rax, rcx
    mov QWORD PTR [rbp-72], rax
    mov edx, 1
    mov rcx, QWORD PTR [rbp-40]
    call RT_At
    mov QWORD PTR [rbp-80], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov r9, rax
    mov r8, QWORD PTR [rbp-80]
    mov rdx, QWORD PTR [rbp-72]
    mov rcx, QWORD PTR [rbp-56]
    call RT_XWrite
    mov BYTE PTR [rbp-42], al
    inc DWORD PTR [rbp-28]
L1382:
    inc DWORD PTR [rbp-24]
    jmp L1380
L1381:
    mov DWORD PTR SYS__Line, 2153
    mov rcx, QWORD PTR [rbp-40]
    call SYS__FreeMem
L1379:
    mov rax, QWORD PTR [rbp-8]
    cmp rax, -1
    je L1383
    mov rcx, QWORD PTR [rbp-8]
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
L1383:
    mov rax, QWORD PTR [rbp-16]
    cmp rax, -1
    je L1384
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
L1384:
L1378:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Convert ENDP
)~~" },
{ "RT_Paths", R"~~(
RT_Paths PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    movsxd rax, DWORD PTR [rbp+16]
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp+16]
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L1386:
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jle L1387
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_TmpName
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 92
    je L1387
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_TmpName
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 47
    je L1387
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_TmpName
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 46
    je L1387
    dec DWORD PTR [rbp-4]
    jmp L1386
L1387:
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jle L1388
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_TmpName
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 46
    jne L1389
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    lea rcx, RV_TmpName
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 46
    je L1389
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    lea rcx, RV_TmpName
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 92
    je L1389
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    lea rcx, RV_TmpName
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 47
    je L1389
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rbp-8], eax
L1389:
L1388:
    mov r9d, 84
    mov r8d, 65
    mov edx, 68
    lea rcx, RV_PathD
    mov r10, rbp
    call RT_Paths$Ext
    mov r9d, 88
    mov r8d, 68
    mov edx, 73
    lea rcx, RV_PathI
    mov r10, rbp
    call RT_Paths$Ext
    mov r9d, 68
    mov r8d, 76
    mov edx, 79
    lea rcx, RV_PathO
    mov r10, rbp
    call RT_Paths$Ext
L1385:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Paths ENDP
)~~" },
{ "RT_Paths$Ext", R"~~(
RT_Paths$Ext PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp-8], r10
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    mov r8, rax
    mov rdx, QWORD PTR [rbp+16]
    lea rcx, RV_TmpName
    call SYS__Move
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 46
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    inc rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax]
    mov rdx, rax
    movzx eax, BYTE PTR [rbp+24]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    add rax, 2
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax]
    mov rdx, rax
    movzx eax, BYTE PTR [rbp+32]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    add rax, 3
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax]
    mov rdx, rax
    movzx eax, BYTE PTR [rbp+40]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax-8]
    add rax, 4
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-16]
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 0
L1390:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Paths$Ext ENDP
)~~" },
{ "RT_OpenError", R"~~(
RT_OpenError PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    ldmxcsr DWORD PTR SYS__MxOff
    call GetLastError
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 2
    je L1393
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 3
    jne L1392
L1393:
    mov edx, 35
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1394
L1392:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 5
    je L1396
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 32
    jne L1395
L1396:
    mov edx, 37
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1397
L1395:
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1397:
L1394:
L1391:
    lea rsp, [rbp]
    pop rbp
    ret
RT_OpenError ENDP
)~~" },
{ "RT_IxOpen", R"~~(
RT_IxOpen PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 128
    .allocstack 128
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 2
    je L1399
    mov r8d, 3
    xor edx, edx
    lea rcx, RV_PathD
    call RT_XOpen
    mov QWORD PTR [rbp-8], rax
    mov DWORD PTR [rbp-32], 0
    mov rax, QWORD PTR [rbp-8]
    cmp rax, -1
    je L1400
    mov rcx, QWORD PTR [rbp-8]
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-32], eax
    mov DWORD PTR [rbp-32], 1
L1400:
    movsxd rax, DWORD PTR [rbp-32]
    test rax, rax
    jne L1401
    lea rdx, RV_PathI
    mov rcx, QWORD PTR [rbp+16]
    call RT_OldLayout
    test al, al
    jz L1402
    lea rdx, RV_PathI
    mov rcx, QWORD PTR [rbp+16]
    call RT_Convert
    jmp L1403
L1402:
    lea rdx, RV_TmpName
    mov rcx, QWORD PTR [rbp+16]
    call RT_OldLayout
    test al, al
    jz L1404
    lea rdx, RV_TmpName
    mov rcx, QWORD PTR [rbp+16]
    call RT_Convert
L1404:
L1403:
    jmp L1405
L1401:
    lea rdx, RV_PathD
    mov rcx, QWORD PTR [rbp+16]
    call RT_OldLayout
    test al, al
    jz L1406
    mov r8d, 3
    xor edx, edx
    lea rcx, RV_PathI
    call RT_XOpen
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, -1
    jne L1407
    lea rdx, RV_PathD
    mov rcx, QWORD PTR [rbp+16]
    call RT_Convert
    jmp L1408
L1407:
    mov rcx, QWORD PTR [rbp-16]
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-32], eax
L1408:
L1406:
L1405:
L1399:
    mov DWORD PTR [rbp-28], 3
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 2
    jne L1409
    mov DWORD PTR [rbp-28], 2
L1409:
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 4
    je L1411
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 3
    jne L1410
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+16]
    test rax, rax
    je L1410
L1411:
    mov DWORD PTR [rbp-28], 4
L1410:
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+180]
    mov QWORD PTR [rbp-64], rax
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 1
    setne al
    movzx eax, al
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp-28]
    lea rcx, RV_PathD
    call RT_XOpen
    mov rdx, QWORD PTR [rbp-64]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    cmp rax, -1
    jne L1412
    mov rcx, QWORD PTR [rbp+16]
    call RT_OpenError
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    cmp rax, 35
    jne L1413
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 1
    jne L1413
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+16]
    test rax, rax
    je L1413
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+188], 1
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 1
    mov edx, 5
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1413:
    jmp L1398
L1412:
    mov DWORD PTR [rbp-28], 4
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 2
    jne L1414
    mov DWORD PTR [rbp-28], 2
L1414:
    movsxd r8, DWORD PTR [rbp-28]
    mov edx, 1
    lea rcx, RV_PathI
    call RT_XOpen
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, -1
    jne L1415
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 1
    jne L1416
    mov r8d, 3
    xor edx, edx
    lea rcx, RV_PathI
    call RT_XOpen
    mov QWORD PTR [rbp-16], rax
L1416:
L1415:
    mov rax, QWORD PTR [rbp-16]
    cmp rax, -1
    jne L1417
    mov rcx, QWORD PTR [rbp+16]
    call RT_OpenError
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov rcx, rax
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-32], eax
    jmp L1398
L1417:
    mov rdx, QWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxStart
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-24]
    mov rax, QWORD PTR [rax+3437]
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 2
    jne L1418
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxEmpty
    jmp L1419
L1418:
    mov r9d, 176
    mov r8, QWORD PTR [rbp-48]
    xor edx, edx
    mov rcx, QWORD PTR [rbp-16]
    call RT_XRead
    mov DWORD PTR [rbp-36], eax
    movsxd rax, DWORD PTR [rbp-36]
    test rax, rax
    jne L1420
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxRebuild
    jmp L1421
L1420:
    movsxd rax, DWORD PTR [rbp-36]
    cmp rax, 176
    jne L1422
    xor edx, edx
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    cmp rax, 910315331
    jne L1422
    mov edx, 4
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    cmp rax, 827869492
    jne L1422
    mov edx, 12
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov QWORD PTR [rbp-64], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-64]
    cmp rax, rcx
    jne L1422
    mov edx, 16
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov QWORD PTR [rbp-72], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-72]
    cmp rax, rcx
    jne L1422
    mov eax, 1
    jmp L1423
L1422:
    xor eax, eax
L1423:
    mov BYTE PTR [rbp-49], al
    movzx eax, BYTE PTR [rbp-49]
    test al, al
    jz L1424
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-64], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-64]
    jg L1427
    mov DWORD PTR [rbp-28], eax
L1425:
    movsxd rax, DWORD PTR [rbp-28]
    imul rax, rax, 16
    movsxd rax, eax
    mov rcx, rax
    mov eax, 48
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov QWORD PTR [rbp-72], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-28]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-72]
    cmp rax, rcx
    jne L1429
    movsxd rax, DWORD PTR [rbp-28]
    imul rax, rax, 16
    movsxd rax, eax
    mov rcx, rax
    mov eax, 52
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov QWORD PTR [rbp-80], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-28]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-80]
    cmp rax, rcx
    jne L1429
    movsxd rax, DWORD PTR [rbp-28]
    imul rax, rax, 16
    movsxd rax, eax
    mov rcx, rax
    mov eax, 56
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov QWORD PTR [rbp-88], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-28]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-88]
    cmp rax, rcx
    je L1428
L1429:
    mov BYTE PTR [rbp-49], 0
L1428:
L1426:
    movsxd rax, DWORD PTR [rbp-28]
    cmp rax, QWORD PTR [rbp-64]
    je L1427
    inc DWORD PTR [rbp-28]
    jmp L1425
L1427:
L1424:
    movzx eax, BYTE PTR [rbp-49]
    test al, al
    jnz L1430
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxStop
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov rcx, rax
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-32], eax
    mov edx, 39
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1398
L1430:
    mov rax, QWORD PTR [rbp-24]
    lea rax, [rax+8]
    mov QWORD PTR [rbp-64], rax
    mov edx, 8
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-64]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rax, [rax+12]
    mov QWORD PTR [rbp-64], rax
    mov edx, 24
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-64]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rax, [rax+16]
    mov QWORD PTR [rbp-64], rax
    mov edx, 28
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-64]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rax, [rax+20]
    mov QWORD PTR [rbp-64], rax
    mov edx, 32
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-64]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rax, [rax+24]
    mov QWORD PTR [rbp-64], rax
    mov edx, 36
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-64]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-24]
    lea rax, [rax+28]
    mov QWORD PTR [rbp-64], rax
    mov edx, 40
    mov rcx, QWORD PTR [rbp-48])~~" },
{ "RT_IxOpen", R"~~(
    call RT_At
    mov rax, QWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-64]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-64], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-64]
    jg L1433
    mov DWORD PTR [rbp-28], eax
L1431:
    mov rax, QWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp-28]
    lea rax, [rax+rcx*4+36]
    mov QWORD PTR [rbp-72], rax
    movsxd rax, DWORD PTR [rbp-28]
    imul rax, rax, 16
    movsxd rax, eax
    mov rcx, rax
    mov eax, 60
    add rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    mov rdx, QWORD PTR [rbp-72]
    mov DWORD PTR [rdx], eax
L1432:
    movsxd rax, DWORD PTR [rbp-28]
    cmp rax, QWORD PTR [rbp-64]
    je L1433
    inc DWORD PTR [rbp-28]
    jmp L1431
L1433:
    mov edx, 20
    mov rcx, QWORD PTR [rbp-48]
    call RT_GetL
    test rax, rax
    jne L1435
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov rcx, rax
    call RT_XSize
    mov QWORD PTR [rbp-64], rax
    mov rax, QWORD PTR [rbp-24]
    movsxd rax, DWORD PTR [rax+16]
    mov QWORD PTR [rbp-72], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    inc rax
    movsxd rax, eax
    mov rcx, rax
    mov rax, QWORD PTR [rbp-72]
    imul rax, rcx
    mov rcx, rax
    mov rax, QWORD PTR [rbp-64]
    cmp rax, rcx
    je L1434
L1435:
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxRebuild
L1434:
L1421:
L1419:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    cmp rax, 10
    jl L1436
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxStop
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov rcx, rax
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-32], eax
    jmp L1398
L1436:
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+188]
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 3
    mov rax, QWORD PTR [rbp-24]
    mov DWORD PTR [rax+81], -1
L1398:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxOpen ENDP
)~~" },
{ "RT_IxDeliver", R"~~(
RT_IxDeliver PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    movsxd r9, DWORD PTR [rbp+40]
    movsxd r8, DWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxEntry
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3413]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    add rax, 8
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp-16]
    call SYS__Move
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    add rax, 8
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call RT_GetL
    mov DWORD PTR [rbp-20], eax
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+265]
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 0
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 0
    mov rax, QWORD PTR [rbp-8]
    lea rdx, [rax+73]
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-8]
    lea rdx, [rax+77]
    movsxd rax, DWORD PTR [rbp+40]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+81]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+69]
    mov rdx, QWORD PTR [rbp-32]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+197]
    movsxd rax, DWORD PTR [rbp-20]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov r8, rax
    movsxd rdx, DWORD PTR [rbp-20]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DatRead
    test al, al
    jz L1438
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1439
L1438:
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1439:
L1437:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxDeliver ENDP
)~~" },
{ "RT_IxStep", R"~~(
RT_IxStep PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+265]
    mov DWORD PTR [rbp-12], eax
    movzx eax, BYTE PTR [rbp+24]
    test al, al
    jnz L1441
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+274]
    cmp rax, 4
    jne L1442
    mov DWORD PTR [rbp-16], 0
    jmp L1443
L1442:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+274]
    cmp rax, 3
    jne L1444
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*4+36]
    movsxd rax, DWORD PTR [rax]
    mov DWORD PTR [rbp-16], eax
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-32], rax
L1445:
    mov rax, QWORD PTR [rbp-32]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1446
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    mov eax, 16
    add rax, rcx
    movsxd rax, eax
    add rax, 8
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-32]
    call RT_GetL
    mov DWORD PTR [rbp-16], eax
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-32], rax
    jmp L1445
L1446:
    mov DWORD PTR [rbp-20], -1
    jmp L1447
L1444:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+274]
    test rax, rax
    jne L1448
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+81]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+69]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    cmp rax, rcx
    jne L1448
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+73]
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+77]
    mov DWORD PTR [rbp-20], eax
    jmp L1449
L1448:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3413]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+274]
    test rax, rax
    sete al
    movzx eax, al
    mov r9, rax
    lea rax, [rbp-20]
    mov QWORD PTR [rsp+40], rax
    lea rax, [rbp-16]
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-40]
    movsxd rdx, DWORD PTR [rbp-12]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFind
    dec DWORD PTR [rbp-20]
L1449:
L1447:
L1443:
    movsxd rax, DWORD PTR [rbp-16]
    test rax, rax
    je L1450
    inc DWORD PTR [rbp-20]
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-32], rax
L1451:
    movsxd rax, DWORD PTR [rbp-20]
    mov QWORD PTR [rbp-40], rax
    mov edx, 4
    mov rcx, QWORD PTR [rbp-32]
    call RT_GetL
    mov rcx, rax
    mov rax, QWORD PTR [rbp-40]
    cmp rax, rcx
    jl L1452
    mov edx, 8
    mov rcx, QWORD PTR [rbp-32]
    call RT_GetL
    mov DWORD PTR [rbp-16], eax
    mov DWORD PTR [rbp-20], 0
    movsxd rax, DWORD PTR [rbp-16]
    test rax, rax
    jne L1453
    jmp L1452
L1453:
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxPage
    mov QWORD PTR [rbp-32], rax
    jmp L1451
L1452:
L1450:
    movsxd rax, DWORD PTR [rbp-16]
    test rax, rax
    jne L1454
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 4
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 1
L1454:
    jmp L1455
L1441:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+274]
    cmp rax, 3
    jne L1456
    mov DWORD PTR [rbp-16], 0
    jmp L1457
L1456:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+274]
    cmp rax, 4
    jne L1458
    lea rax, [rbp-20]
    mov QWORD PTR [rsp+40], rax
    lea rax, [rbp-16]
    mov QWORD PTR [rsp+32], rax
    xor r9d, r9d
    xor r8d, r8d
    movsxd rdx, DWORD PTR [rbp-12]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFindBack
    jmp L1459
L1458:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3413]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+274]
    cmp rax, 1
    sete al
    movzx eax, al
    mov r9, rax
    lea rax, [rbp-20]
    mov QWORD PTR [rsp+40], rax
    lea rax, [rbp-16]
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-40]
    movsxd rdx, DWORD PTR [rbp-12]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFindBack
L1459:
L1457:
    movsxd rax, DWORD PTR [rbp-16]
    test rax, rax
    jne L1460
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 3
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 0
L1460:
L1455:
    movsxd rax, DWORD PTR [rbp-16]
    test rax, rax
    jne L1461
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+197], -1
    mov edx, 10
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1440
L1461:
    movsxd r9, DWORD PTR [rbp-20]
    movsxd r8, DWORD PTR [rbp-16]
    movsxd rdx, DWORD PTR [rbp-12]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxDeliver
L1440:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxStep ENDP
)~~" },
{ "RT_IxReadKey", R"~~(
RT_IxReadKey PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov r8, rax
    lea rax, [rbp-8]
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-4]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxHas
    test al, al
    jz L1463
    movsxd r9, DWORD PTR [rbp-8]
    movsxd r8, DWORD PTR [rbp-4]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxDeliver
    jmp L1464
L1463:
    mov edx, 23
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1464:
L1462:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxReadKey ENDP
)~~" },
{ "RT_IxStartKey", R"~~(
RT_IxStartKey PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-24], eax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov r9, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-40]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxMake
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 1
    je L1467
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 4
    jne L1466
L1467:
    xor eax, eax
    mov DWORD PTR [rbp-20], eax
L1468:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov QWORD PTR [rbp-40], rax
    movsxd rax, DWORD PTR [rbp-24]
    movsxd rcx, DWORD PTR [rbp-20]
    add rax, rcx
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-40]
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 255
L1469:
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 7
    je L1470
    inc DWORD PTR [rbp-20]
    jmp L1468
L1470:
L1466:
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 2
    jg L1471
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov r8, rax
    lea rax, [rbp-16]
    mov QWORD PTR [rsp+40], rax
    lea rax, [rbp-12]
    mov QWORD PTR [rsp+32], rax
    xor r9d, r9d
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFind
    jmp L1472
L1471:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov r8, rax
    lea rax, [rbp-16]
    mov QWORD PTR [rsp+40], rax
    lea rax, [rbp-12]
    mov QWORD PTR [rsp+32], rax
    xor r9d, r9d
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFindBack
L1472:
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    setne al
    movzx eax, al
    mov BYTE PTR [rbp-25], al
    movzx eax, BYTE PTR [rbp-25]
    test al, al
    jz L1473
    movsxd rax, DWORD PTR [rbp+32]
    test rax, rax
    jne L1473
    movsxd r9, DWORD PTR [rbp-16]
    movsxd r8, DWORD PTR [rbp-12]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxEntry
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3421]
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp-40]
    call RT_IxCmp
    test rax, rax
    sete al
    movzx eax, al
    mov BYTE PTR [rbp-25], al
L1473:
    movzx eax, BYTE PTR [rbp-25]
    test al, al
    jz L1474
    movsxd r9, DWORD PTR [rbp-16]
    movsxd r8, DWORD PTR [rbp-12]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxEntry
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3413]
    mov QWORD PTR [rbp-48], rax
    movsxd rax, DWORD PTR [rbp-24]
    add rax, 8
    movsxd rax, eax
    mov r8, rax
    mov rdx, QWORD PTR [rbp-48]
    mov rcx, QWORD PTR [rbp-40]
    call SYS__Move
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+265]
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 1
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1475
L1474:
    mov edx, 23
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1475:
L1465:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxStartKey ENDP
)~~" },
{ "RT_DupKey", R"~~(
RT_DupKey PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov BYTE PTR [rbp-1], 0
    mov BYTE PTR RV_HasDup, 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L1479
    mov DWORD PTR [rbp-8], eax
L1477:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov r8, rax
    lea rax, [rbp-16]
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-12]
    movsxd rdx, DWORD PTR [rbp-8]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxHas
    test al, al
    jz L1480
    movsxd r9, DWORD PTR [rbp-16]
    movsxd r8, DWORD PTR [rbp-12]
    movsxd rdx, DWORD PTR [rbp-8]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxSlot
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    je L1481
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-8]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+8]
    test rax, rax
    jne L1482
    mov BYTE PTR [rbp-1], 1
    jmp L1483
L1482:
    mov BYTE PTR RV_HasDup, 1
L1483:
L1481:
L1480:
L1478:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    je L1479
    inc DWORD PTR [rbp-8]
    jmp L1477
L1479:
L1476:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
RT_DupKey ENDP
)~~" },
{ "RT_IxWrite", R"~~(
RT_IxWrite PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+12]
    test rax, rax
    jne L1485
    lea rax, [rbp-16]
    mov QWORD PTR [rsp+40], rax
    lea rax, [rbp-12]
    mov QWORD PTR [rsp+32], rax
    xor r9d, r9d
    xor r8d, r8d
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxFindBack
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    je L1486
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+84]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-32]
    call RT_At
    mov QWORD PTR [rbp-40], rax
    movsxd r9, DWORD PTR [rbp-16]
    movsxd r8, DWORD PTR [rbp-12]
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxEntry
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+88]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-48]
    mov rcx, QWORD PTR [rbp-40]
    call RT_IxCmp
    test rax, rax
    jg L1487
    mov edx, 21
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1484
L1487:
L1486:
L1485:
    mov rdx, -1
    mov rcx, QWORD PTR [rbp+16]
    call RT_DupKey
    test al, al
    jz L1488
    mov edx, 22
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1484
L1488:
    movzx eax, BYTE PTR RV_HasDup
    test al, al
    jz L1489
    mov edx, 2
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1489:
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxTouch
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+16]
    mov DWORD PTR [rbp-20], eax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+20]
    test rax, rax
    jle L1490
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3445]
    mov r8, rax
    movsxd rdx, DWORD PTR [rbp-20]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DatRead
    test al, al
    jz L1491
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+20]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3445]
    mov rcx, rax
    xor edx, edx
    call RT_GetL
    mov rdx, QWORD PTR [rbp-32]
    mov DWORD PTR [rdx], eax
    jmp L1492
L1491:
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rax+20], 0
L1492:
    jmp L1493
L1490:
    mov rax, QWORD PTR [rbp-8]
    inc DWORD PTR [rax+16]
L1493:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov r8, rax
    mov r9d, 10
    movsxd rdx, DWORD PTR [rbp-20]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DatWrite
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L1496
    mov DWORD PTR [rbp-24], eax
L1494:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov r8, rax
    movsxd r9, DWORD PTR [rbp-20]
    movsxd rdx, DWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxAdd
L1495:
    movsxd rax, DWORD PTR [rbp-24]
    cmp rax, QWORD PTR [rbp-32]
    je L1496
    inc DWORD PTR [rbp-24]
    jmp L1494
L1496:
    mov rax, QWORD PTR [rbp-8]
    inc DWORD PTR [rax+24]
L1484:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxWrite ENDP
)~~" },
{ "RT_IxRewrite", R"~~(
RT_IxRewrite PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3445]
    mov r8, rax
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DatRead
    test al, al
    jnz L1498
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1497
L1498:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+12]
    test rax, rax
    jne L1499
    xor ecx, ecx
    mov r10, rbp
    call RT_IxRewrite$Changed
    test al, al
    jz L1499
    mov edx, 21
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1497
L1499:
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DupKey
    test al, al
    jz L1500
    mov edx, 22
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1497
L1500:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    mov eax, 1
    cmp rax, QWORD PTR [rbp-24]
    jg L1503
    mov DWORD PTR [rbp-12], eax
L1501:
    movsxd rcx, DWORD PTR [rbp-12]
    mov r10, rbp
    call RT_IxRewrite$Changed
    test al, al
    jz L1504
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxTouch
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3445]
    mov r8, rax
    movsxd r9, DWORD PTR [rbp+24]
    movsxd rdx, DWORD PTR [rbp-12]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxDel
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov r8, rax
    movsxd r9, DWORD PTR [rbp+24]
    movsxd rdx, DWORD PTR [rbp-12]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxAdd
    mov rax, QWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp-12]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+8]
    test rax, rax
    je L1505
    movzx eax, BYTE PTR RV_HasDup
    test al, al
    jz L1505
    mov edx, 2
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1505:
L1504:
L1502:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-24]
    je L1503
    inc DWORD PTR [rbp-12]
    jmp L1501
L1503:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov r8, rax
    mov r9d, 10
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DatWrite
L1497:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxRewrite ENDP
)~~" },
{ "RT_IxRewrite$Changed", R"~~(
RT_IxRewrite$Changed PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp-8], r10
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+16]
    mov rax, QWORD PTR [rax+24]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+16]
    movsxd rcx, DWORD PTR [rbp+16]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-24]
    call RT_At
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax-8]
    mov rax, QWORD PTR [rax+3445]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+16]
    movsxd rcx, DWORD PTR [rbp+16]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-40]
    call RT_At
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+16]
    movsxd rcx, DWORD PTR [rbp+16]
    imul rcx, rcx, 12
    lea rax, [rax+rcx+84]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-48]
    mov rcx, QWORD PTR [rbp-32]
    call RT_IxCmp
    test rax, rax
    setne al
    movzx eax, al
    mov BYTE PTR [rbp-9], al
L1506:
    movzx eax, BYTE PTR [rbp-9]
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxRewrite$Changed ENDP
)~~" },
{ "RT_IxDelete", R"~~(
RT_IxDelete PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3445]
    mov r8, rax
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DatRead
    test al, al
    jnz L1508
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1507
L1508:
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxTouch
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+20]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L1511
    mov DWORD PTR [rbp-12], eax
L1509:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3445]
    mov r8, rax
    movsxd r9, DWORD PTR [rbp+24]
    movsxd rdx, DWORD PTR [rbp-12]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxDel
L1510:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-24]
    je L1511
    inc DWORD PTR [rbp-12]
    jmp L1509
L1511:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    cmp rax, 4
    jl L1512
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3445]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+20]
    mov r8, rax
    xor edx, edx
    mov rcx, QWORD PTR [rbp-24]
    call RT_PutL
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax+20]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+24]
    inc rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
L1512:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+3445]
    mov r8, rax
    xor r9d, r9d
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_DatWrite
    mov rax, QWORD PTR [rbp-8]
    dec DWORD PTR [rax+24]
L1507:
    lea rsp, [rbp]
    pop rbp
    ret
RT_IxDelete ENDP
)~~" },
{ "CB_Close", R"~~(
CB_Close PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    test rax, rax
    jne L1514
    mov edx, 42
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1513
L1514:
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 1
    jg L1515
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 2
    je L1516
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 4
    jne L1515
L1516:
    mov rcx, QWORD PTR [rbp+16]
    call RT_FFlush
L1515:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 2
    jne L1517
    mov rcx, QWORD PTR [rbp+16]
    call RT_FreeKeyed
L1517:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 3
    jne L1518
    mov edx, 1
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxStop
L1518:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    cmp rax, -1
    je L1519
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov rcx, rax
    ldmxcsr DWORD PTR SYS__MxOff
    call CloseHandle
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L1519:
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+188], 0
L1513:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Close ENDP
)~~" },
{ "RT_CloseAll", R"~~(
RT_CloseAll PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov rax, QWORD PTR RV_OldExit
    mov QWORD PTR SYS_ExitProc, rax
    mov rax, QWORD PTR RV_OpenFiles
    mov QWORD PTR [rbp-8], rax
L1521:
    mov rax, QWORD PTR [rbp-8]
    test rax, rax
    je L1522
    mov rax, QWORD PTR [rbp-8]
    mov QWORD PTR [rax+32], 0
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+188]
    test rax, rax
    je L1523
    mov rcx, QWORD PTR [rbp-8]
    call CB_Close
L1523:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+257]
    mov QWORD PTR [rbp-8], rax
    jmp L1521
L1522:
L1520:
    lea rsp, [rbp]
    pop rbp
    ret
RT_CloseAll ENDP
)~~" },
{ "CB_Open", R"~~(
CB_Open PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 96
    .allocstack 96
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    test rax, rax
    je L1525
    mov edx, 41
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1524
L1525:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+48]
    mov DWORD PTR [rbp-4], eax
L1526:
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jle L1527
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+40]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    je L1528
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+40]
    mov QWORD PTR [rbp-40], rax
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-40]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1527
L1528:
    dec DWORD PTR [rbp-4]
    jmp L1526
L1527:
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jne L1529
    mov edx, 31
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1524
L1529:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 519
    jle L1530
    mov DWORD PTR [rbp-4], 519
L1530:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+40]
    mov rcx, rax
    movsxd r8, DWORD PTR [rbp-4]
    lea rdx, RV_TmpName
    call SYS__Move
    movsxd rax, DWORD PTR [rbp-4]
    lea rcx, RV_TmpName
    lea rax, [rcx+rax]
    mov BYTE PTR [rax], 0
    movzx eax, BYTE PTR RV_ExitSet
    test al, al
    jnz L1531
    mov BYTE PTR RV_ExitSet, 1
    mov rax, QWORD PTR SYS_ExitProc
    mov QWORD PTR RV_OldExit, rax
    lea rax, RT_CloseAll
    mov QWORD PTR SYS_ExitProc, rax
L1531:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+273]
    test al, al
    jnz L1532
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+273], 1
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+257]
    mov rax, QWORD PTR RV_OpenFiles
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR RV_OpenFiles, rax
L1532:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 3
    jne L1533
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 0
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+197], -1
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+265], 0
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rax+180], -1
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rax+249], 0
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    movsxd rcx, DWORD PTR [rbp-4]
    call RT_Paths
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxOpen
    jmp L1524
L1533:
    mov rax, 0C0000000h
    mov QWORD PTR [rbp-24], rax
    mov DWORD PTR [rbp-12], 3
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 1
    jne L1534
    mov rax, 080000000h
    mov QWORD PTR [rbp-24], rax
L1534:
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 2
    jne L1535
    mov DWORD PTR [rbp-12], 2
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 1
    jg L1536
    mov QWORD PTR [rbp-24], 1073741824
L1536:
L1535:
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 4
    jne L1537
    mov DWORD PTR [rbp-12], 4
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 1
    jg L1538
    mov QWORD PTR [rbp-24], 1073741824
L1538:
L1537:
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 3
    jne L1539
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+16]
    test rax, rax
    je L1539
    mov DWORD PTR [rbp-12], 4
L1539:
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+180]
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    mov QWORD PTR [rsp+48], rax
    mov eax, 128
    mov QWORD PTR [rsp+40], rax
    movsxd rax, DWORD PTR [rbp-12]
    mov QWORD PTR [rsp+32], rax
    xor r9d, r9d
    mov r8d, 1
    mov rdx, QWORD PTR [rbp-24]
    lea rcx, RV_TmpName
    ldmxcsr DWORD PTR SYS__MxOff
    call CreateFileA
    ldmxcsr DWORD PTR SYS__MxOn
    mov rdx, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 0
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+201], 0
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+205], 0
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rax+217], 0
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+197], -1
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+265], 0
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+269], 0
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 2
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    cmp rax, -1
    jne L1540
    ldmxcsr DWORD PTR SYS__MxOff
    call GetLastError
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 2
    je L1542
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 3
    jne L1541
L1542:
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 1
    jne L1543
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+16]
    test rax, rax
    je L1543
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+188], 1
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 1
    mov edx, 5
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1524
L1543:
    mov edx, 35
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1544
L1541:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 5
    je L1546
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, 32
    jne L1545
L1546:
    mov edx, 37
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1547
L1545:
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1547:
L1544:
    jmp L1524
L1540:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+209]
    test rax, rax
    jne L1548
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+209]
    mov QWORD PTR [rbp-32], rax
    mov DWORD PTR SYS__Line, 2379
    mov ecx, 32768
    call SYS__GetMem
    mov rdx, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
L1548:
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+188]
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rdx], eax
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 2
    jl L1549
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+245], 0
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+241], 0
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 2
    je L1550
    mov rcx, QWORD PTR [rbp+16]
    call RT_LoadKeyed
L1550:
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 4
    jne L1551
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+269]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rdx, QWORD PTR [rbp-32]
    mov DWORD PTR [rdx], eax
L1551:
    jmp L1552
L1549:
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 4
    jne L1553
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov rcx, rax
    mov r9d, 2
    xor r8d, r8d
    xor edx, edx
    ldmxcsr DWORD PTR SYS__MxOff
    call SetFilePointerEx
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    mov DWORD PTR [rbp-8], eax
L1553:
L1552:
L1524:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Open ENDP
)~~" },
{ "RT_Deliver", R"~~(
RT_Deliver PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-24]
    mov rcx, QWORD PTR [rbp-16]
    call SYS__Move
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+197]
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 2
    jne L1555
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+52]
    test rax, rax
    je L1555
    movsxd rax, DWORD PTR [rbp+24]
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+52]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+60]
    mov r9, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-24]
    xor edx, edx
    mov rcx, QWORD PTR [rbp-16]
    call CB_PutInt
    mov BYTE PTR [rbp-1], al
L1555:
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1554:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Deliver ENDP
)~~" },
{ "RT_Back", R"~~(
RT_Back PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+274]
    test rax, rax
    jne L1557
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+269]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    sub rax, 2
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
    jmp L1558
L1557:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+274]
    cmp rax, 2
    jne L1559
    mov rax, QWORD PTR [rbp+16]
    dec DWORD PTR [rax+269]
L1559:
L1558:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 2
    jne L1560
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-8]
    cmp rax, rcx
    jl L1561
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+269]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    dec rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
L1561:
L1560:
L1556:
    lea rsp, [rbp]
    pop rbp
    ret
RT_Back ENDP
)~~" },
{ "CB_ReadNext", R"~~(
CB_ReadNext PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    test rax, rax
    jne L1563
    mov edx, 47
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1562
L1563:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 1
    je L1564
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 3
    je L1564
    mov edx, 47
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1562
L1564:
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+196]
    test al, al
    jz L1565
    movzx eax, BYTE PTR [rbp+24]
    test al, al
    jnz L1565
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    cmp rax, 10
    jne L1566
    mov edx, 46
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1567
L1566:
    mov edx, 10
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1567:
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+197], -1
    jmp L1562
L1565:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 3
    jne L1568
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    test rax, rax
    jne L1569
    mov edx, 10
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1570
L1569:
    movzx edx, BYTE PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxStep
L1570:
    jmp L1562
L1568:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 2
    jne L1571
    movzx eax, BYTE PTR [rbp+24]
    test al, al
    jz L1572
    mov rcx, QWORD PTR [rbp+16]
    call RT_Back
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 0
L1573:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    test rax, rax
    jl L1574
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1575
    mov rax, QWORD PTR [rbp+16]
    dec DWORD PTR [rax+269]
    jmp L1576
L1575:
    jmp L1574
L1576:
    jmp L1573
L1574:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    test rax, rax
    jge L1577
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+269], 0
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 2
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+197], -1
    mov edx, 10
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1562
L1577:
L1572:
L1578:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jge L1579
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1579
    mov rax, QWORD PTR [rbp+16]
    inc DWORD PTR [rax+269]
    jmp L1578
L1579:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jl L1580
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 1
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 2
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+197], -1
    mov edx, 10
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1562
L1580:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    mov DWORD PTR [rbp-4], eax
    mov rax, QWORD PTR [rbp+16]
    inc DWORD PTR [rax+269]
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 0
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp+16]
    call RT_Deliver
    jmp L1562
L1571:
    mov rcx, QWORD PTR [rbp+16]
    call RT_FGetC
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jge L1581
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 1
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+197], -1
    mov edx, 10
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1562
L1581:
    mov DWORD PTR [rbp-8], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 1
    jne L1582
L1583:
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jl L1584
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 10
    je L1584
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, 13
    je L1585
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, rcx
    jge L1586
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-4]
    mov BYTE PTR [rdx], al
L1586:
    inc DWORD PTR [rbp-8]
L1585:
    mov rcx, QWORD PTR [rbp+16]
    call RT_FGetC
    mov DWORD PTR [rbp-4], eax
    jmp L1583
L1584:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, rcx
    jge L1587
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp-8]
    call RT_At
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    movsxd rcx, DWORD PTR [rbp-8]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov r8d, 32
    mov rcx, QWORD PTR [rbp-24]
    call SYS__Fill
    jmp L1588
L1587:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov DWORD PTR [rbp-8], eax
L1588:
    jmp L1589
L1582:
L1590:
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jl L1591
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-4]
    mov BYTE PTR [rdx], al
    inc DWORD PTR [rbp-8]
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, rcx
    jne L1592
    jmp L1591
L1592:
    mov rcx, QWORD PTR [rbp+16]
    call RT_FGetC
    mov DWORD PTR [rbp-4], eax
    jmp L1590
L1591:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, rcx
    jge L1593
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp-8]
    call RT_At
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    movsxd rcx, DWORD PTR [rbp-8]
    sub rax, rcx
    movsxd rax, eax
    mov rdx, rax
    mov r8d, 32
    mov rcx, QWORD PTR [rbp-24]
    call SYS__Fill
L1593:
    mov rax, QWORD PTR [rbp+16]
    inc DWORD PTR [rax+197]
L1589:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+68]
    test rax, rax
    je L1594
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+68]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+76]
    mov r9, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-24]
    xor edx, edx
    movsxd rcx, DWORD PTR [rbp-8]
    call CB_PutInt
    mov BYTE PTR [rbp-9], al
L1594:
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1562:
    lea rsp, [rbp]
    pop rbp
    ret
CB_ReadNext ENDP
)~~" },
{ "RT_RelNo", R"~~(
RT_RelNo PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+52]
    test rax, rax
    jne L1596
    mov QWORD PTR [rbp-8], 0
    jmp L1597
L1596:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+52]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+60]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-16]
    call CB_GetInt
    mov QWORD PTR [rbp-8], rax
L1597:
L1595:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
RT_RelNo ENDP
)~~" },
{ "CB_ReadKey", R"~~(
CB_ReadKey PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 1
    je L1599
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 3
    je L1599
    mov edx, 47
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1598
L1599:
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+197], -1
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 2
    jne L1600
    mov rcx, QWORD PTR [rbp+16]
    call RT_RelNo
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, 1
    jl L1602
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jle L1601
L1602:
    mov edx, 23
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1598
L1601:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    dec rax
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1603
    mov edx, 23
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1598
L1603:
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+269]
    mov rax, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 0
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 0
    mov rax, QWORD PTR [rbp-16]
    dec rax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_Deliver
    jmp L1598
L1600:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    test rax, rax
    jne L1604
    mov edx, 23
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1605
L1604:
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxReadKey
L1605:
L1598:
    lea rsp, [rbp]
    pop rbp
    ret
CB_ReadKey ENDP
)~~" },
{ "CB_Start", R"~~(
CB_Start PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 1
    je L1607
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 3
    je L1607
    mov edx, 47
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1606
L1607:
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+196], 0
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 2
    jne L1608
    mov rcx, QWORD PTR [rbp+16]
    call RT_RelNo
    dec rax
    mov QWORD PTR [rbp-8], rax
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 1
    jne L1609
    inc QWORD PTR [rbp-8]
L1609:
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 3
    jne L1610
    dec QWORD PTR [rbp-8]
L1610:
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 2
    jg L1611
    mov rax, QWORD PTR [rbp-8]
    test rax, rax
    jge L1612
    mov QWORD PTR [rbp-8], 0
L1612:
    movsxd rax, DWORD PTR [rbp+32]
    test rax, rax
    jle L1613
L1614:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-8]
    cmp rax, rcx
    jge L1615
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov rcx, QWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1615
    inc QWORD PTR [rbp-8]
    jmp L1614
L1615:
L1613:
    jmp L1616
L1611:
L1617:
    mov rax, QWORD PTR [rbp-8]
    test rax, rax
    jl L1618
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-8]
    cmp rax, rcx
    jge L1619
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov rcx, QWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1618
L1619:
    dec QWORD PTR [rbp-8]
    jmp L1617
L1618:
L1616:
    mov rax, QWORD PTR [rbp-8]
    test rax, rax
    jl L1620
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-8]
    cmp rax, rcx
    jge L1620
    mov eax, 1
    jmp L1621
L1620:
    xor eax, eax
L1621:
    mov BYTE PTR [rbp-9], al
    movzx eax, BYTE PTR [rbp-9]
    test al, al
    jz L1622
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov rcx, QWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    setne al
    movzx eax, al
    mov BYTE PTR [rbp-9], al
L1622:
    movzx eax, BYTE PTR [rbp-9]
    test al, al
    jz L1623
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+269]
    mov rax, QWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax+274], 1
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1624
L1623:
    mov edx, 23
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1624:
    jmp L1606
L1608:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+249]
    test rax, rax
    jne L1625
    mov edx, 23
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1626
L1625:
    movsxd r8, DWORD PTR [rbp+32]
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxStartKey
L1626:
L1606:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Start ENDP
)~~" },
{ "RT_NewSlot", R"~~(
RT_NewSlot PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp+24]
    inc rax
    movsxd rax, eax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_Grow
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, rcx
    jl L1628
    mov rax, QWORD PTR [rbp+16]
    lea rax, [rax+241]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+24]
    inc rax
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
L1628:
    movsxd rax, DWORD PTR [rbp+24]
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    jg L1631
    mov DWORD PTR [rbp-4], eax
L1629:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    test rax, rax
    jne L1632
    mov DWORD PTR SYS__Line, 2487
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rdx, rax
    mov r8d, 32
    mov rcx, QWORD PTR [rbp-16]
    call SYS__Fill
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*8]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    mov BYTE PTR [rax], 0
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    jge L1633
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp+16]
    call RT_PutSlot
L1633:
L1632:
L1630:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-24]
    je L1631
    inc DWORD PTR [rbp-4]
    jmp L1629
L1631:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp-24]
    call SYS__Move
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    movsxd rcx, DWORD PTR [rbp+24]
    lea rax, [rax+rcx]
    mov BYTE PTR [rax], 1
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_PutSlot
L1627:
    lea rsp, [rbp]
    pop rbp
    ret
RT_NewSlot ENDP
)~~" },
{ "CB_Write", R"~~(
CB_Write PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    test rax, rax
    jne L1635
    mov edx, 48
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1634
L1635:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 1
    je L1637
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 3
    jne L1636
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 1
    jle L1638
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+12]
    test rax, rax
    jne L1636
L1638:
L1637:
    mov edx, 48
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1634
L1636:
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    mov BYTE PTR [rbp-18], 13
    mov BYTE PTR [rbp-17], 10
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov rcx, rax
    mov rax, QWORD PTR [rbp+24]
    cmp rax, rcx
    je L1639
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+24]
    call SYS__Move
L1639:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 1
    je L1641
    cmp rax, 0
    je L1642
    cmp rax, 2
    je L1643
    cmp rax, 3
    je L1644
    jmp L1640
L1641:
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR [rbp-4], eax
L1645:
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jle L1646
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR [rbp-32], rax
    movsxd rax, DWORD PTR [rbp-4]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    jne L1646
    dec DWORD PTR [rbp-4]
    jmp L1645
L1646:
    movsxd rax, DWORD PTR [rbp+40]
    test rax, rax
    jge L1647
    movsxd r8, DWORD PTR [rbp-4]
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_FPut
    mov r8d, 2
    lea rdx, [rbp-18]
    mov rcx, QWORD PTR [rbp+16]
    call RT_FPut
    jmp L1648
L1647:
    movzx eax, BYTE PTR [rbp+48]
    test al, al
    jz L1649
    movsxd r8, DWORD PTR [rbp-4]
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_FPut
    mov r10, rbp
    call CB_Write$Advance
    jmp L1650
L1649:
    mov r10, rbp
    call CB_Write$Advance
    movsxd r8, DWORD PTR [rbp-4]
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_FPut
L1650:
L1648:
    jmp L1640
L1642:
    movsxd rax, DWORD PTR [rbp+40]
    test rax, rax
    jge L1651
    movsxd r8, DWORD PTR [rbp+32]
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_FPut
    mov DWORD PTR [rbp-8], 32
L1652:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+8]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, rcx
    jge L1653
    mov r8d, 1
    lea rdx, [rbp-8]
    mov rcx, QWORD PTR [rbp+16]
    call RT_FPut
    inc DWORD PTR [rbp+32]
    jmp L1652
L1653:
    jmp L1654
L1651:
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR [rbp-4], eax
    movzx eax, BYTE PTR [rbp+48]
    test al, al
    jz L1655
    movsxd r8, DWORD PTR [rbp-4]
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_FPut
    mov r10, rbp
    call CB_Write$Advance
    jmp L1656
L1655:
    mov r10, rbp
    call CB_Write$Advance
    movsxd r8, DWORD PTR [rbp-4]
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call RT_FPut
L1656:
L1654:
    jmp L1640
L1643:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+12]
    test rax, rax
    jne L1657
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+269]
    inc rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    jmp L1658
L1657:
    mov rcx, QWORD PTR [rbp+16]
    call RT_RelNo
    mov QWORD PTR [rbp-16], rax
L1658:
    mov rax, QWORD PTR [rbp-16]
    cmp rax, 1
    jge L1659
    mov edx, 24
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1634
L1659:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-16]
    cmp rax, rcx
    jg L1660
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-16]
    dec rax
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    je L1661
    mov edx, 22
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1634
L1661:
L1660:
    mov rax, QWORD PTR [rbp-16]
    dec rax
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_NewSlot
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+12]
    test rax, rax
    jne L1662
    mov rax, QWORD PTR [rbp+16]
    lea rdx, [rax+269]
    mov rax, QWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+52]
    test rax, rax
    je L1663
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+52]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+60]
    mov r9, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    mov r8, QWORD PTR [rbp-32]
    xor edx, edx
    mov rcx, QWORD PTR [rbp-16]
    call CB_PutInt
    mov BYTE PTR [rbp-19], al
L1663:
L1662:
    jmp L1640
L1644:
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxWrite
L1640:
L1634:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Write ENDP
)~~" },
{ "CB_Write$Advance", R"~~(
CB_Write$Advance PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp-8], r10
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+40]
    cmp rax, 1000
    jne L1665
    mov BYTE PTR [rbp-13], 12
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+16]
    mov rcx, rax
    mov r8d, 1
    lea rdx, [rbp-13]
    call RT_FPut
    jmp L1666
L1665:
    mov rax, QWORD PTR [rbp-8]
    movsxd rax, DWORD PTR [rax+40]
    mov QWORD PTR [rbp-24], rax
    mov eax, 1
    cmp rax, QWORD PTR [rbp-24]
    jg L1669
    mov DWORD PTR [rbp-12], eax
L1667:
    mov rax, QWORD PTR [rbp-8]
    mov rax, QWORD PTR [rax+16]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-8]
    lea rax, [rax-18]
    mov rdx, rax
    mov r8d, 2
    mov rcx, QWORD PTR [rbp-32]
    call RT_FPut
L1668:
    movsxd rax, DWORD PTR [rbp-12]
    cmp rax, QWORD PTR [rbp-24]
    je L1669
    inc DWORD PTR [rbp-12]
    jmp L1667
L1669:
L1666:
L1664:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Write$Advance ENDP
)~~" },
{ "RT_Target", R"~~(
RT_Target PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov DWORD PTR [rbp-4], -1
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 3
    je L1671
    mov edx, 49
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1670
L1671:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+12]
    test rax, rax
    jne L1672
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+197]
    test rax, rax
    jge L1673
    mov edx, 43
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1674
L1673:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+197]
    mov DWORD PTR [rbp-4], eax
L1674:
    jmp L1670
L1672:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 2
    jne L1675
    mov rcx, QWORD PTR [rbp+16]
    call RT_RelNo
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, 1
    jl L1676
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+241]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jg L1676
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-24]
    dec rax
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    je L1677
    mov rax, QWORD PTR [rbp-24]
    dec rax
    mov DWORD PTR [rbp-4], eax
    jmp L1670
L1677:
L1676:
    jmp L1678
L1675:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov r8, rax
    lea rax, [rbp-12]
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-8]
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxHas
    test al, al
    jz L1679
    movsxd r9, DWORD PTR [rbp-12]
    movsxd r8, DWORD PTR [rbp-8]
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxSlot
    mov DWORD PTR [rbp-4], eax
    jmp L1670
L1679:
L1678:
    mov edx, 23
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1670:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_Target ENDP
)~~" },
{ "CB_Rewrite", R"~~(
CB_Rewrite PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov rcx, rax
    mov rax, QWORD PTR [rbp+24]
    cmp rax, rcx
    je L1681
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp+24]
    call SYS__Move
L1681:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    test rax, rax
    jne L1682
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+188]
    cmp rax, 3
    je L1683
    mov edx, 49
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1680
L1683:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+197]
    test rax, rax
    jl L1685
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+196]
    test al, al
    jz L1684
L1685:
    mov edx, 43
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1680
L1684:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+217]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+205]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    add rax, rcx
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+197]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    imul rax, rcx
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_FSeek
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+180]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-8]
    mov rdx, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp-24]
    ldmxcsr DWORD PTR SYS__MxOff
    call WriteFile
    ldmxcsr DWORD PTR SYS__MxOn
    movsxd rax, eax
    test rax, rax
    jne L1686
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
L1686:
    mov rdx, QWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_FSeek
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+197]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    imul rax, rcx
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+217]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    sub rax, rcx
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-24]
    jg L1689
    mov DWORD PTR [rbp-8], eax
L1687:
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-8]
    add rax, rcx
    test rax, rax
    jl L1690
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-8]
    add rax, rcx
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+205]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-32]
    cmp rax, rcx
    jge L1690
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+209]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp-8]
    add rax, rcx
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rdx, QWORD PTR [rbp-40]
    mov BYTE PTR [rdx], al
L1690:
L1688:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-24]
    je L1689
    inc DWORD PTR [rbp-8]
    jmp L1687
L1689:
    jmp L1680
L1682:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 1
    jne L1691
    mov edx, 30
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    jmp L1680
L1691:
    mov rcx, QWORD PTR [rbp+16]
    call RT_Target
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jge L1692
    jmp L1680
L1692:
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 3
    jne L1693
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxRewrite
    jmp L1680
L1693:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+225]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+4]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp-24]
    call SYS__Move
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp+16]
    call RT_PutSlot
L1680:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Rewrite ENDP
)~~" },
{ "CB_Delete", R"~~(
CB_Delete PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rcx, QWORD PTR [rbp+16]
    call RT_Target
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    test rax, rax
    jge L1695
    jmp L1694
L1695:
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call RT_SetStat
    mov rax, QWORD PTR [rbp+16]
    mov DWORD PTR [rax+197], -1
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax]
    cmp rax, 3
    jne L1696
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp+16]
    call RT_IxDelete
    jmp L1694
L1696:
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+233]
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx]
    mov BYTE PTR [rax], 0
    movsxd rdx, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp+16]
    call RT_PutSlot
L1694:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Delete ENDP
)~~" },
{ "CB_SortBegin", R"~~(
CB_SortBegin PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsxd rax, DWORD PTR [rbp+16]
    mov DWORD PTR RV_SoLen, eax
    mov DWORD PTR RV_SoN, 0
    mov DWORD PTR RV_SoPos, 0
    mov rax, QWORD PTR [rbp+24]
    mov QWORD PTR RV_SoKeys, rax
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR RV_SoNK, eax
L1697:
    lea rsp, [rbp]
    pop rbp
    ret
CB_SortBegin ENDP
)~~" },
{ "CB_SortAdd", R"~~(
CB_SortAdd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    movsxd rax, DWORD PTR RV_SoN
    movsxd rcx, DWORD PTR RV_SoCap
    cmp rax, rcx
    jne L1699
    movsxd rax, DWORD PTR RV_SoCap
    imul rax, rax, 2
    movsxd rax, eax
    mov DWORD PTR [rbp-20], eax
    movsxd rax, DWORD PTR [rbp-20]
    cmp rax, 256
    jge L1700
    mov DWORD PTR [rbp-20], 256
L1700:
    mov DWORD PTR SYS__Line, 2598
    movsxd rax, DWORD PTR [rbp-20]
    imul rax, rax, 8
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR [rbp-16], rax
    movsxd rax, DWORD PTR RV_SoCap
    test rax, rax
    jle L1701
    movsxd rax, DWORD PTR RV_SoN
    imul rax, rax, 8
    mov r8, rax
    mov rdx, QWORD PTR [rbp-16]
    mov rcx, QWORD PTR RV_SoRecs
    call SYS__Move
    mov DWORD PTR SYS__Line, 2599
    mov rcx, QWORD PTR RV_SoRecs
    call SYS__FreeMem
L1701:
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR RV_SoRecs, rax
    movsxd rax, DWORD PTR [rbp-20]
    mov DWORD PTR RV_SoCap, eax
L1699:
    mov DWORD PTR SYS__Line, 2602
    movsxd rcx, DWORD PTR RV_SoLen
    call SYS__GetMem
    mov QWORD PTR [rbp-8], rax
    movsxd r8, DWORD PTR RV_SoLen
    mov rdx, QWORD PTR [rbp-8]
    mov rcx, QWORD PTR [rbp+16]
    call SYS__Move
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR RV_SoN
    lea rax, [rax+rcx*8]
    mov rdx, rax
    mov rax, QWORD PTR [rbp-8]
    mov QWORD PTR [rdx], rax
    inc DWORD PTR RV_SoN
L1698:
    lea rsp, [rbp]
    pop rbp
    ret
CB_SortAdd ENDP
)~~" },
{ "RT_SoCmp", R"~~(
RT_SoCmp PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 112
    .allocstack 112
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov DWORD PTR [rbp-4], 0
    movsxd rax, DWORD PTR RV_SoNK
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-32], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-32]
    jg L1705
    mov DWORD PTR [rbp-8], eax
L1703:
    mov rax, QWORD PTR RV_SoKeys
    movsxd rcx, DWORD PTR [rbp-8]
    imul rcx, rcx, 16
    lea rax, [rax+rcx]
    movsxd rax, DWORD PTR [rax]
    mov DWORD PTR [rbp-16], eax
    mov rax, QWORD PTR RV_SoKeys
    movsxd rcx, DWORD PTR [rbp-8]
    imul rcx, rcx, 16
    lea rax, [rax+rcx]
    mov rax, QWORD PTR [rax+8]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-24]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    call RT_IsNum
    test al, al
    jz L1706
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_At
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-24]
    movsxd rax, DWORD PTR [rax+4]
    mov QWORD PTR [rbp-48], rax
    mov rax, QWORD PTR [rbp-24]
    mov QWORD PTR [rbp-56], rax
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+24]
    call RT_At
    mov QWORD PTR [rbp-64], rax
    mov rax, QWORD PTR [rbp-24]
    movsxd rax, DWORD PTR [rax+4]
    mov QWORD PTR [rsp+32], rax
    mov rax, QWORD PTR [rbp-24]
    mov QWORD PTR [rsp+40], rax
    mov r9, QWORD PTR [rbp-64]
    mov r8, QWORD PTR [rbp-56]
    mov rdx, QWORD PTR [rbp-48]
    mov rcx, QWORD PTR [rbp-40]
    call CB_Cmp
    mov DWORD PTR [rbp-12], eax
    jmp L1707
L1706:
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+16]
    call RT_At
    mov QWORD PTR [rbp-40], rax
    mov rax, QWORD PTR [rbp-24]
    movsxd rax, DWORD PTR [rax+4]
    mov QWORD PTR [rbp-48], rax
    movsxd rdx, DWORD PTR [rbp-16]
    mov rcx, QWORD PTR [rbp+24]
    call RT_At
    mov QWORD PTR [rbp-56], rax
    mov rax, QWORD PTR [rbp-24]
    movsxd rax, DWORD PTR [rax+4]
    mov r9, rax
    mov r8, QWORD PTR [rbp-56]
    mov rdx, QWORD PTR [rbp-48]
    mov rcx, QWORD PTR [rbp-40]
    call CB_CmpStr
    mov DWORD PTR [rbp-12], eax
L1707:
    mov rax, QWORD PTR RV_SoKeys
    movsxd rcx, DWORD PTR [rbp-8]
    imul rcx, rcx, 16
    lea rax, [rax+rcx]
    movsxd rax, DWORD PTR [rax+4]
    test rax, rax
    je L1708
    movsxd rax, DWORD PTR [rbp-12]
    neg rax
    movsxd rax, eax
    mov DWORD PTR [rbp-12], eax
L1708:
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    je L1709
    movsxd rax, DWORD PTR [rbp-12]
    mov DWORD PTR [rbp-4], eax
    jmp L1702
L1709:
L1704:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, QWORD PTR [rbp-32]
    je L1705
    inc DWORD PTR [rbp-8]
    jmp L1703
L1705:
L1702:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
RT_SoCmp ENDP
)~~" },
{ "RT_SoMerge", R"~~(
RT_SoMerge PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    movsxd rax, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp+16]
    sub rax, rcx
    movsxd rax, eax
    cmp rax, 2
    jge L1711
    jmp L1710
L1711:
    movsxd rax, DWORD PTR [rbp+16]
    movsxd rcx, DWORD PTR [rbp+24]
    add rax, rcx
    movsxd rax, eax
    mov ecx, 2
    cdq
    idiv ecx
    movsxd rax, eax
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    movsxd rdx, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+16]
    call RT_SoMerge
    movsxd rdx, DWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-4]
    call RT_SoMerge
    movsxd rax, DWORD PTR [rbp+16]
    mov DWORD PTR [rbp-8], eax
    movsxd rax, DWORD PTR [rbp-4]
    mov DWORD PTR [rbp-12], eax
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, QWORD PTR [rbp-24]
    jg L1714
    mov DWORD PTR [rbp-16], eax
L1712:
    movsxd rax, DWORD PTR [rbp-12]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    jl L1715
    mov rax, QWORD PTR RV_SoTmp
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*8]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
    inc DWORD PTR [rbp-8]
    jmp L1716
L1715:
    movsxd rax, DWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-4]
    cmp rax, rcx
    jl L1717
    mov rax, QWORD PTR RV_SoTmp
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*8]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
    inc DWORD PTR [rbp-12]
    jmp L1718
L1717:
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov rdx, rax
    mov rcx, QWORD PTR [rbp-32]
    call RT_SoCmp
    test rax, rax
    jg L1719
    mov rax, QWORD PTR RV_SoTmp
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*8]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR [rbp-8]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
    inc DWORD PTR [rbp-8]
    jmp L1720
L1719:
    mov rax, QWORD PTR RV_SoTmp
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*8]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
    inc DWORD PTR [rbp-12]
L1720:
L1718:
L1716:
L1713:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-24]
    je L1714
    inc DWORD PTR [rbp-16]
    jmp L1712
L1714:
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, QWORD PTR [rbp-24]
    jg L1723
    mov DWORD PTR [rbp-16], eax
L1721:
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*8]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR RV_SoTmp
    movsxd rcx, DWORD PTR [rbp-16]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov rdx, QWORD PTR [rbp-32]
    mov QWORD PTR [rdx], rax
L1722:
    movsxd rax, DWORD PTR [rbp-16]
    cmp rax, QWORD PTR [rbp-24]
    je L1723
    inc DWORD PTR [rbp-16]
    jmp L1721
L1723:
L1710:
    lea rsp, [rbp]
    pop rbp
    ret
RT_SoMerge ENDP
)~~" },
{ "CB_SortRun", R"~~(
CB_SortRun PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    movsxd rax, DWORD PTR RV_SoN
    cmp rax, 2
    jge L1725
    jmp L1724
L1725:
    mov DWORD PTR SYS__Line, 2634
    movsxd rax, DWORD PTR RV_SoN
    imul rax, rax, 8
    mov rcx, rax
    call SYS__GetMem
    mov QWORD PTR RV_SoTmp, rax
    movsxd rdx, DWORD PTR RV_SoN
    xor ecx, ecx
    call RT_SoMerge
    mov DWORD PTR SYS__Line, 2636
    mov rcx, QWORD PTR RV_SoTmp
    call SYS__FreeMem
L1724:
    lea rsp, [rbp]
    pop rbp
    ret
CB_SortRun ENDP
)~~" },
{ "CB_SortNext", R"~~(
CB_SortNext PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov BYTE PTR [rbp-1], 0
    movsxd rax, DWORD PTR RV_SoPos
    movsxd rcx, DWORD PTR RV_SoN
    cmp rax, rcx
    jl L1727
    jmp L1726
L1727:
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR RV_SoPos
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    movsxd r8, DWORD PTR RV_SoLen
    mov rdx, QWORD PTR [rbp+16]
    call SYS__Move
    mov DWORD PTR SYS__Line, 2643
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR RV_SoPos
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    call SYS__FreeMem
    inc DWORD PTR RV_SoPos
    mov BYTE PTR [rbp-1], 1
L1726:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
CB_SortNext ENDP
)~~" },
{ "CB_SortUsing", R"~~(
CB_SortUsing PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov edx, 1
    mov rcx, QWORD PTR [rbp+16]
    call CB_Open
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call CB_FCheck
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    cmp rax, 10
    jge L1729
L1730:
    xor edx, edx
    mov rcx, QWORD PTR [rbp+16]
    call CB_ReadNext
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    test rax, rax
    jne L1733
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov rcx, rax
    call CB_SortAdd
L1733:
L1731:
    mov rax, QWORD PTR [rbp+16]
    movsxd rax, DWORD PTR [rax+192]
    test rax, rax
    je L1730
L1732:
    mov rcx, QWORD PTR [rbp+16]
    call CB_Close
L1729:
L1728:
    lea rsp, [rbp]
    pop rbp
    ret
CB_SortUsing ENDP
)~~" },
{ "CB_SortGiving", R"~~(
CB_SortGiving PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov edx, 2
    mov rcx, QWORD PTR [rbp+16]
    call CB_Open
    movsxd rdx, DWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+16]
    call CB_FCheck
    movsxd rax, DWORD PTR RV_SoN
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L1737
    mov DWORD PTR [rbp-4], eax
L1735:
    mov rax, QWORD PTR RV_SoRecs
    movsxd rcx, DWORD PTR [rbp-4]
    lea rax, [rax+rcx*8]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov rdx, rax
    movsxd r8, DWORD PTR RV_SoLen
    mov rcx, QWORD PTR [rbp-24]
    call SYS__Move
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax+24]
    mov rdx, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    mov r9, -1
    movsxd r8, DWORD PTR RV_SoLen
    mov rcx, QWORD PTR [rbp+16]
    call CB_Write
L1736:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L1737
    inc DWORD PTR [rbp-4]
    jmp L1735
L1737:
    mov rcx, QWORD PTR [rbp+16]
    call CB_Close
L1734:
    lea rsp, [rbp]
    pop rbp
    ret
CB_SortGiving ENDP
)~~" },
{ "CB_SortTable", R"~~(
CB_SortTable PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov QWORD PTR [rbp+40], r9
    movsxd r8, DWORD PTR [rbp+48]
    mov rdx, QWORD PTR [rbp+40]
    movsxd rcx, DWORD PTR [rbp+24]
    call CB_SortBegin
    movsxd rax, DWORD PTR [rbp+32]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L1741
    mov DWORD PTR [rbp-4], eax
L1739:
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rax, rcx
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_At
    mov rcx, rax
    call CB_SortAdd
L1740:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L1741
    inc DWORD PTR [rbp-4]
    jmp L1739
L1741:
    call CB_SortRun
    movsxd rax, DWORD PTR [rbp+32]
    dec rax
    movsxd rax, eax
    mov QWORD PTR [rbp-16], rax
    xor eax, eax
    cmp rax, QWORD PTR [rbp-16]
    jg L1744
    mov DWORD PTR [rbp-4], eax
L1742:
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+24]
    imul rax, rcx
    mov rdx, rax
    mov rcx, QWORD PTR [rbp+16]
    call RT_At
    mov rcx, rax
    call CB_SortNext
    mov BYTE PTR [rbp-5], al
L1743:
    movsxd rax, DWORD PTR [rbp-4]
    cmp rax, QWORD PTR [rbp-16]
    je L1744
    inc DWORD PTR [rbp-4]
    jmp L1742
L1744:
L1738:
    lea rsp, [rbp]
    pop rbp
    ret
CB_SortTable ENDP
)~~" },
{ "CB_Sleep", R"~~(
CB_Sleep PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    lea rcx, SYS_Output
    call SYS__Flush
    mov rcx, QWORD PTR [rbp+16]
    ldmxcsr DWORD PTR SYS__MxOff
    call Sleep
    ldmxcsr DWORD PTR SYS__MxOn
L1745:
    lea rsp, [rbp]
    pop rbp
    ret
CB_Sleep ENDP
)~~" },
{ "CB_CallMissing", R"~~(
CB_CallMissing PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 560
    .allocstack 560
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov BYTE PTR [rbp-264], 0
L1747:
    movsxd rax, DWORD PTR [rbp+24]
    test rax, rax
    jle L1748
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-272], rax
    movsxd rax, DWORD PTR [rbp+24]
    dec rax
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-272]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    jne L1748
    dec DWORD PTR [rbp+24]
    jmp L1747
L1748:
    movsxd rax, DWORD PTR [rbp+24]
    cmp rax, 60
    jle L1749
    mov DWORD PTR [rbp+24], 60
L1749:
    movsxd rax, DWORD PTR [rbp+24]
    movzx eax, al
    mov BYTE PTR [rbp-264], al
    movsxd r8, DWORD PTR [rbp+24]
    lea rdx, [rbp-263]
    mov rcx, QWORD PTR [rbp+16]
    call SYS__Move
    mov r8d, 255
    lea rdx, RC_S_38
    lea rcx, [rbp-520]
    call SYS__SAssign
    lea rdx, [rbp-264]
    lea rcx, [rbp-520]
    call SYS__SAppend
    lea rax, [rbp-520]
    mov rcx, rax
    movsxd rdx, DWORD PTR [rbp+32]
    call RT_Fatal
    mov QWORD PTR [rbp-8], 0
L1746:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
CB_CallMissing ENDP
)~~" },
{ "SYS__Init", R"~~(
SYS__Init PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    call SYS__FpInit
    mov DWORD PTR [rbp-4], 65536
    lea rcx, [rbp-4]
    call SetThreadStackGuarantee
    movsxd rax, eax
    test rax, rax
    jne L3
L3:
    lea rdx, SYS__Veh
    mov ecx, 1
    call AddVectoredExceptionHandler
    mov QWORD PTR [rbp-16], rax
    mov r8d, 55217
    mov rdx, -10
    lea rcx, SYS_Input
    call SYS__OpenStd
    mov r8d, 55218
    mov rdx, -11
    lea rcx, SYS_Output
    call SYS__OpenStd
    movzx eax, BYTE PTR SYS_Output+18
    test al, al
    jz L4
    call GetConsoleOutputCP
    movsxd rax, eax
    mov DWORD PTR SYS__OldCP, eax
    mov ecx, 437
    call SetConsoleOutputCP
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L4:
L2:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Init ENDP
)~~" },
{ "SYS_Halt_", R"~~(
SYS_Halt_ PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 304
    .allocstack 304
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    movsxd rax, DWORD PTR [rbp+16]
    mov WORD PTR SYS_ExitCode, ax
L12:
    mov rax, QWORD PTR SYS_ExitProc
    test rax, rax
    je L13
    mov rax, QWORD PTR SYS_ExitProc
    mov QWORD PTR [rbp-16], rax
    mov QWORD PTR SYS_ExitProc, 0
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-24], rax
    call QWORD PTR [rbp-24]
    jmp L12
L13:
    lea rcx, SYS_Output
    call SYS__Flush
    mov rax, QWORD PTR SYS_ErrorAddr
    test rax, rax
    je L14
    mov WORD PTR SYS_InOutRes, 0
    xor r8d, r8d
    lea rdx, RC_S_1
    lea rcx, SYS_Output
    call SYS__WStr
    movsx rdx, WORD PTR SYS_ExitCode
    lea rcx, [rbp-272]
    call SYS__FmtInt
    mov rdx, rax
    xor r8d, r8d
    lea rcx, SYS_Output
    call SYS__WStr
    movsxd rax, DWORD PTR SYS__ErrLine
    test rax, rax
    jle L15
    xor r8d, r8d
    lea rdx, RC_S_2
    lea rcx, SYS_Output
    call SYS__WStr
    movsxd rax, DWORD PTR SYS__ErrLine
    and rax, 1048575
    movsxd rax, eax
    mov rdx, rax
    lea rcx, [rbp-272]
    call SYS__FmtInt
    mov rdx, rax
    xor r8d, r8d
    lea rcx, SYS_Output
    call SYS__WStr
L15:
    movsxd rax, DWORD PTR SYS__ErrLine
    mov eax, eax
    shr rax, 20
    movsxd rax, eax
    test rax, rax
    jle L16
    xor r8d, r8d
    lea rdx, RC_S_3
    lea rcx, SYS_Output
    call SYS__WStr
    mov rax, QWORD PTR SYS__Files
    mov QWORD PTR [rbp-24], rax
    movsxd rax, DWORD PTR SYS__ErrLine
    mov eax, eax
    shr rax, 20
    movsxd rax, eax
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax*8]
    mov rax, QWORD PTR [rax]
    mov rdx, rax
    xor r8d, r8d
    lea rcx, SYS_Output
    call SYS__WStr
L16:
    xor r8d, r8d
    lea rdx, RC_S_4
    lea rcx, SYS_Output
    call SYS__WStr
    lea rcx, SYS_Output
    call SYS__WLn
    lea rcx, SYS_Output
    call SYS__Flush
L14:
    movsxd rax, DWORD PTR SYS__OldCP
    test rax, rax
    je L17
    movsxd rcx, DWORD PTR SYS__OldCP
    call SetConsoleOutputCP
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
L17:
    movsx rcx, WORD PTR SYS_ExitCode
    call ExitProcess
L11:
    lea rsp, [rbp]
    pop rbp
    ret
SYS_Halt_ ENDP
)~~" },
{ "SYS__FpInit", R"~~(
SYS__FpInit PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    fninit
    mov DWORD PTR [rbp-4], 1B00h
    ldmxcsr DWORD PTR [rbp-4]
L1750:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__FpInit ENDP
)~~" },
{ "SYS__Veh", R"~~(
SYS__Veh PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov rax, QWORD PTR [rax]
    movsxd rax, DWORD PTR [rax]
    mov DWORD PTR [rbp-8], eax
    mov DWORD PTR [rbp-12], 0
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, -1073741819
    jne L1752
    mov DWORD PTR [rbp-12], 216
    jmp L1753
L1752:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, -1073741676
    jne L1754
    mov DWORD PTR [rbp-12], 200
    jmp L1755
L1754:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, -1073741675
    jne L1756
    mov DWORD PTR [rbp-12], 215
    jmp L1757
L1756:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, -1073741571
    jne L1758
    mov DWORD PTR [rbp-12], 202
    jmp L1759
L1758:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, -1073741679
    jne L1760
    mov DWORD PTR [rbp-12], 205
    jmp L1761
L1760:
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, -1073741680
    je L1763
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, -1073741132
    je L1763
    movsxd rax, DWORD PTR [rbp-8]
    cmp rax, -1073741131
    jne L1762
L1763:
    mov DWORD PTR [rbp-12], 207
L1762:
L1761:
L1759:
L1757:
L1755:
L1753:
    movsxd rax, DWORD PTR [rbp-12]
    test rax, rax
    je L1764
    xor edx, edx
    movsxd rcx, DWORD PTR [rbp-12]
    call SYS__RunErr
L1764:
    mov DWORD PTR [rbp-4], 0
L1751:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Veh ENDP
)~~" },
{ "SYS__OpenStd", R"~~(
SYS__OpenStd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-24], rax
    movsxd rcx, DWORD PTR [rbp+24]
    call GetStdHandle
    mov rdx, QWORD PTR [rbp-24]
    mov QWORD PTR [rdx], rax
    mov rax, QWORD PTR [rbp-16]
    lea rdx, [rax+8]
    movzx eax, WORD PTR [rbp+32]
    mov WORD PTR [rdx], ax
    mov rax, QWORD PTR [rbp-16]
    lea rax, [rax+18]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    mov rax, QWORD PTR [rax]
    mov rcx, rax
    lea rdx, [rbp-4]
    call GetConsoleMode
    movsxd rax, eax
    test rax, rax
    setne al
    movzx eax, al
    mov rdx, QWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
L1765:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__OpenStd ENDP
)~~" },
{ "SYS_Randomize", R"~~(
SYS_Randomize PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    call GetTickCount
    movsxd rax, eax
    mov DWORD PTR SYS_RandSeed, eax
L1766:
    lea rsp, [rbp]
    pop rbp
    ret
SYS_Randomize ENDP
)~~" },
{ "SYS__Flush", R"~~(
SYS__Flush PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    movzx eax, WORD PTR [rax+8]
    cmp rax, 55218
    jne L1768
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    test rax, rax
    jle L1768
    mov rax, QWORD PTR [rbp-16]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    lea rax, [rax+276]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    mov r8, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-4]
    mov rdx, QWORD PTR [rbp-32]
    mov rcx, QWORD PTR [rbp-24]
    call WriteFile
    movsxd rax, eax
    test rax, rax
    jne L1769
    mov WORD PTR SYS_InOutRes, 101
L1769:
    mov rax, QWORD PTR [rbp-16]
    mov DWORD PTR [rax+10], 0
L1768:
L1767:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Flush ENDP
)~~" },
{ "SYS__WStr", R"~~(
SYS__WStr PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 304
    .allocstack 304
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    mov rcx, rax
    movsxd rax, DWORD PTR [rbp+32]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp+32], eax
L1771:
    movsxd rax, DWORD PTR [rbp+32]
    test rax, rax
    jle L1772
    mov r8d, 255
    lea rdx, RC_S_39
    lea rcx, [rbp-256]
    call SYS__SAssign
    movsxd rax, DWORD PTR [rbp+32]
    cmp rax, 16
    jge L1773
    movsxd rax, DWORD PTR [rbp+32]
    movzx eax, al
    mov BYTE PTR [rbp-256], al
L1773:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-264], rax
    movzx eax, BYTE PTR [rbp-256]
    mov r8, rax
    lea rdx, [rbp-255]
    mov rcx, QWORD PTR [rbp-264]
    call SYS__PutBuf
    movsxd rax, DWORD PTR [rbp+32]
    sub rax, 16
    movsxd rax, eax
    mov DWORD PTR [rbp+32], eax
    jmp L1771
L1772:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-264], rax
    mov rax, QWORD PTR [rbp+24]
    lea rax, [rax+1]
    mov QWORD PTR [rbp-272], rax
    mov rax, QWORD PTR [rbp+24]
    movzx eax, BYTE PTR [rax]
    mov r8, rax
    mov rdx, QWORD PTR [rbp-272]
    mov rcx, QWORD PTR [rbp-264]
    call SYS__PutBuf
L1770:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__WStr ENDP
)~~" },
{ "SYS__FmtInt", R"~~(
SYS__FmtInt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 112
    .allocstack 112
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+24]
    test rax, rax
    setl al
    movzx eax, al
    mov BYTE PTR [rbp-35], al
    mov WORD PTR [rbp-34], 25
    movzx eax, BYTE PTR [rbp-35]
    test al, al
    jnz L1775
    mov rax, QWORD PTR [rbp+24]
    neg rax
    mov QWORD PTR [rbp+24], rax
L1775:
L1776:
    dec WORD PTR [rbp-34]
    movsx rax, WORD PTR [rbp-34]
    lea rax, [rbp+rax-65]
    mov QWORD PTR [rbp-72], rax
    mov rax, QWORD PTR [rbp+24]
    mov ecx, 10
    cqo
    idiv rcx
    mov rax, rdx
    mov rcx, rax
    mov eax, 48
    sub rax, rcx
    movzx eax, al
    mov rdx, QWORD PTR [rbp-72]
    mov BYTE PTR [rdx], al
    mov rax, QWORD PTR [rbp+24]
    mov ecx, 10
    cqo
    idiv rcx
    mov QWORD PTR [rbp+24], rax
L1777:
    mov rax, QWORD PTR [rbp+24]
    test rax, rax
    jne L1776
L1778:
    movzx eax, BYTE PTR [rbp-35]
    test al, al
    jz L1779
    dec WORD PTR [rbp-34]
    movsx rax, WORD PTR [rbp-34]
    lea rax, [rbp+rax-65]
    mov BYTE PTR [rax], 45
L1779:
    mov eax, 25
    movsx rcx, WORD PTR [rbp-34]
    sub rax, rcx
    movsx rax, ax
    movzx eax, al
    mov BYTE PTR [rbp-32], al
    movsx rax, WORD PTR [rbp-34]
    lea rax, [rbp+rax-65]
    mov QWORD PTR [rbp-72], rax
    mov eax, 25
    movsx rcx, WORD PTR [rbp-34]
    sub rax, rcx
    movsx rax, ax
    mov r8, rax
    lea rdx, [rbp-31]
    mov rcx, QWORD PTR [rbp-72]
    call SYS__Move
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    mov r8d, 255
    lea rdx, [rbp-32]
    call SYS__SAssign
L1774:
    mov rax, QWORD PTR [rbp+16]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__FmtInt ENDP
)~~" },
{ "SYS__WLn", R"~~(
SYS__WLn PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov BYTE PTR [rbp-2], 13
    mov BYTE PTR [rbp-1], 10
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    mov r8d, 2
    lea rdx, [rbp-2]
    call SYS__PutBuf
L1780:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__WLn ENDP
)~~" },
{ "SYS__PutBuf", R"~~(
SYS__PutBuf PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    movsx rax, WORD PTR SYS_InOutRes
    test rax, rax
    je L1782
    jmp L1781
L1782:
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    movzx eax, WORD PTR [rax+8]
    cmp rax, 55218
    je L1783
    mov rax, QWORD PTR [rbp-16]
    movzx eax, WORD PTR [rax+8]
    cmp rax, 55217
    jne L1784
    mov WORD PTR SYS_InOutRes, 105
    jmp L1785
L1784:
    mov WORD PTR SYS_InOutRes, 103
L1785:
    jmp L1781
L1783:
L1786:
    movsxd rax, DWORD PTR [rbp+32]
    test rax, rax
    jle L1787
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    cmp rax, 4096
    jne L1788
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call SYS__Flush
L1788:
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    mov rcx, rax
    mov eax, 4096
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp-4], eax
    movsxd rax, DWORD PTR [rbp-4]
    movsxd rcx, DWORD PTR [rbp+32]
    cmp rax, rcx
    jle L1789
    movsxd rax, DWORD PTR [rbp+32]
    mov DWORD PTR [rbp-4], eax
L1789:
    mov rax, QWORD PTR [rbp-16]
    lea rax, [rax+276]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp-4]
    mov rcx, QWORD PTR [rbp+24]
    call SYS__Move
    mov rax, QWORD PTR [rbp-16]
    lea rax, [rax+10]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    movsxd rax, eax
    mov rdx, QWORD PTR [rbp-24]
    mov DWORD PTR [rdx], eax
    movsxd rax, DWORD PTR [rbp+32]
    movsxd rcx, DWORD PTR [rbp-4]
    sub rax, rcx
    movsxd rax, eax
    mov DWORD PTR [rbp+32], eax
    mov rax, QWORD PTR [rbp+24]
    movsxd rcx, DWORD PTR [rbp-4]
    add rax, rcx
    mov QWORD PTR [rbp+24], rax
    jmp L1786
L1787:
L1781:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__PutBuf ENDP
)~~" },
{ "SYS__WEnd", R"~~(
SYS__WEnd PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rax+18]
    test al, al
    jz L1791
    mov rax, QWORD PTR [rbp+16]
    lea rcx, SYS_Output
    cmp rax, rcx
    je L1792
    lea rcx, SYS_Output
    call SYS__Flush
L1792:
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call SYS__Flush
L1791:
L1790:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__WEnd ENDP
)~~" },
{ "SYS__SAssign", R"~~(
SYS__SAssign PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rsi, QWORD PTR [rbp+24]
    mov rdi, QWORD PTR [rbp+16]
    movzx ecx, BYTE PTR [rsi]
    cmp ecx, DWORD PTR [rbp+32]
    jbe LA1_1
    mov ecx, DWORD PTR [rbp+32]
LA1_1:
    mov [rdi], cl
    inc rsi
    inc rdi
    cld
    rep movsb
L1793:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__SAssign ENDP
)~~" },
{ "SYS__SAppend", R"~~(
SYS__SAppend PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rsi, QWORD PTR [rbp+24]
    mov rdi, QWORD PTR [rbp+16]
    movzx ecx, BYTE PTR [rsi]
    movzx eax, BYTE PTR [rdi]
    mov edx, 255
    sub edx, eax
    cmp ecx, edx
    jbe LA2_1
    mov ecx, edx
LA2_1:
    add [rdi], cl
    inc rsi
    lea rdi, [rdi+rax+1]
    cld
    rep movsb
L1794:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__SAppend ENDP
)~~" },
{ "SYS__RunErr", R"~~(
SYS__RunErr PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov eax, 1
    mov QWORD PTR SYS_ErrorAddr, rax
    movsxd rax, DWORD PTR [rbp+24]
    mov DWORD PTR SYS__ErrLine, eax
    movsxd rax, DWORD PTR [rbp+16]
    cmp rax, 202
    jne L1796
    mov QWORD PTR SYS_ExitProc, 0
L1796:
    movsxd rcx, DWORD PTR [rbp+16]
    call SYS_Halt_
L1795:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__RunErr ENDP
)~~" },
{ "SYS_RunError", R"~~(
SYS_RunError PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    movsxd rdx, DWORD PTR SYS__Line
    movsxd rcx, DWORD PTR [rbp+16]
    call SYS__RunErr
L1797:
    lea rsp, [rbp]
    pop rbp
    ret
SYS_RunError ENDP
)~~" },
{ "SYS__FromDec", R"~~(
SYS__FromDec PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    fild QWORD PTR [rbp+16]
    fld1
    mov DWORD PTR [rbp-12], 10
    fild DWORD PTR [rbp-12]
    mov ecx, DWORD PTR [rbp+24]
    test ecx, ecx
    jns LA10_1
    neg ecx
LA10_1:
    test ecx, 1
    jz LA10_2
    fmul st(1), st(0)
LA10_2:
    fmul st(0), st(0)
    shr ecx, 1
    jnz LA10_1
    fstp st(0)
    cmp DWORD PTR [rbp+24], 0
    jl LA10_3
    fmulp st(1), st(0)
    jmp LA10_4
LA10_3:
    fdivp st(1), st(0)
LA10_4:
    fstp QWORD PTR [rbp-8]
L1798:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__FromDec ENDP
)~~" },
{ "SYS__Log10", R"~~(
SYS__Log10 PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    fldlg2
    fld QWORD PTR [rbp+16]
    fyl2x
    fstp QWORD PTR [rbp-8]
L1799:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Log10 ENDP
)~~" },
{ "SYS__Scale", R"~~(
SYS__Scale PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    mov QWORD PTR [rbp+24], rdx
    fld QWORD PTR [rbp+16]
    fld1
    mov DWORD PTR [rbp-12], 10
    fild DWORD PTR [rbp-12]
    mov ecx, DWORD PTR [rbp+24]
    test ecx, ecx
    jns LA9_1
    neg ecx
LA9_1:
    test ecx, 1
    jz LA9_2
    fmul st(1), st(0)
LA9_2:
    fmul st(0), st(0)
    shr ecx, 1
    jnz LA9_1
    fstp st(0)
    cmp DWORD PTR [rbp+24], 0
    jl LA9_3
    fmulp st(1), st(0)
    jmp LA9_4
LA9_3:
    fdivp st(1), st(0)
LA9_4:
    mov DWORD PTR [rbp-12], 3F000000h
    fadd DWORD PTR [rbp-12]
    fisttp QWORD PTR [rbp-8]
L1800:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Scale ENDP
)~~" },
{ "SYS__Fill", R"~~(
SYS__Fill PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rdi, QWORD PTR [rbp+16]
    mov rcx, QWORD PTR [rbp+24]
    mov al, BYTE PTR [rbp+32]
    test rcx, rcx
    jle LA7_1
    cld
    rep stosb
LA7_1:
L1801:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Fill ENDP
)~~" },
{ "SYS__Move", R"~~(
SYS__Move PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rsi, QWORD PTR [rbp+16]
    mov rdi, QWORD PTR [rbp+24]
    mov rcx, QWORD PTR [rbp+32]
    test rcx, rcx
    jle LA6_2
    cmp rdi, rsi
    jbe LA6_1
    lea rax, [rsi+rcx]
    cmp rdi, rax
    jae LA6_1
    lea rsi, [rsi+rcx-1]
    lea rdi, [rdi+rcx-1]
    std
    rep movsb
    cld
    jmp LA6_2
LA6_1:
    cld
    rep movsb
LA6_2:
L1802:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Move ENDP
)~~" },
{ "SYS_Ln", R"~~(
SYS_Ln PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    movsd xmm0, QWORD PTR [rbp+16]
    xorpd xmm1, xmm1
    ucomisd xmm0, xmm1
    ja L1804
    mov ecx, 207
    call SYS_RunError
L1804:
    movsd xmm0, QWORD PTR [rbp+16]
    call SYS__Ln
    movsd QWORD PTR [rbp-8], xmm0
L1803:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS_Ln ENDP
)~~" },
{ "SYS_Exp", R"~~(
SYS_Exp PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    movsd xmm0, QWORD PTR [rbp+16]
    movsd xmm1, QWORD PTR RC_R_7
    ucomisd xmm0, xmm1
    jbe L1806
    mov ecx, 205
    call SYS_RunError
L1806:
    movsd xmm0, QWORD PTR [rbp+16]
    call SYS__Exp
    movsd QWORD PTR [rbp-8], xmm0
L1805:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS_Exp ENDP
)~~" },
{ "SYS__SAppendC", R"~~(
SYS__SAppendC PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rdi, QWORD PTR [rbp+16]
    movzx eax, BYTE PTR [rdi]
    cmp eax, 255
    je LA3_1
    inc eax
    mov [rdi], al
    mov cl, BYTE PTR [rbp+24]
    mov [rdi+rax], cl
LA3_1:
L1807:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__SAppendC ENDP
)~~" },
{ "SYS__Fill4", R"~~(
SYS__Fill4 PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 80
    .allocstack 80
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov BYTE PTR [rbp-1], 0
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    movzx eax, WORD PTR [rax+8]
    cmp rax, 55217
    je L1809
    movsx rax, WORD PTR SYS_InOutRes
    test rax, rax
    jne L1810
    mov rax, QWORD PTR [rbp-16]
    movzx eax, WORD PTR [rax+8]
    cmp rax, 55218
    jne L1811
    mov WORD PTR SYS_InOutRes, 104
    jmp L1812
L1811:
    mov WORD PTR SYS_InOutRes, 103
L1812:
L1810:
    jmp L1808
L1809:
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+14]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jl L1813
    mov rax, QWORD PTR [rbp-16]
    movzx eax, BYTE PTR [rax+19]
    test al, al
    jnz L1813
    mov rax, QWORD PTR [rbp+16]
    lea rcx, SYS_Input
    cmp rax, rcx
    jne L1814
    lea rcx, SYS_Output
    call SYS__Flush
L1814:
    mov DWORD PTR [rbp-8], 0
    mov rax, QWORD PTR [rbp-16]
    mov rax, QWORD PTR [rax]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    lea rax, [rax+276]
    mov rdx, rax
    xor eax, eax
    mov QWORD PTR [rsp+32], rax
    lea r9, [rbp-8]
    mov r8d, 4096
    mov rcx, QWORD PTR [rbp-24]
    call ReadFile
    movsxd rax, eax
    test rax, rax
    jne L1815
    mov DWORD PTR [rbp-8], 0
L1815:
    mov rax, QWORD PTR [rbp-16]
    mov DWORD PTR [rax+10], 0
    mov rax, QWORD PTR [rbp-16]
    lea rdx, [rax+14]
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rdx], eax
    movsxd rax, DWORD PTR [rbp-8]
    test rax, rax
    jne L1816
    mov rax, QWORD PTR [rbp-16]
    lea rax, [rax+19]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    movzx eax, BYTE PTR [rax+18]
    xor eax, 1
    mov rdx, QWORD PTR [rbp-24]
    mov BYTE PTR [rdx], al
L1816:
L1813:
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+14]
    mov rcx, rax
    mov rax, QWORD PTR [rbp-24]
    cmp rax, rcx
    jge L1817
    mov rax, QWORD PTR [rbp-16]
    lea rax, [rax+276]
    mov QWORD PTR [rbp-32], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    mov rcx, QWORD PTR [rbp-32]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    cmp rax, 26
    je L1817
    mov eax, 1
    jmp L1818
L1817:
    xor eax, eax
L1818:
    mov BYTE PTR [rbp-1], al
L1808:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Fill4 ENDP
)~~" },
{ "SYS__RChar", R"~~(
SYS__RChar PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call SYS__Fill4
    test al, al
    jz L1820
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    lea rax, [rax+276]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-1], al
    mov rax, QWORD PTR [rbp-16]
    inc DWORD PTR [rax+10]
    jmp L1821
L1820:
    mov BYTE PTR [rbp-1], 26
L1821:
L1819:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__RChar ENDP
)~~" },
{ "SYS__Peek", R"~~(
SYS__Peek PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 64
    .allocstack 64
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    call SYS__Fill4
    test al, al
    jz L1823
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    lea rax, [rax+276]
    mov QWORD PTR [rbp-24], rax
    mov rax, QWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rax+10]
    mov rcx, QWORD PTR [rbp-24]
    lea rax, [rcx+rax]
    movzx eax, BYTE PTR [rax]
    mov BYTE PTR [rbp-1], al
    jmp L1824
L1823:
    mov BYTE PTR [rbp-1], 26
L1824:
L1822:
    movzx eax, BYTE PTR [rbp-1]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Peek ENDP
)~~" },
{ "SYS_ParamCount", R"~~(
SYS_ParamCount PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 560
    .allocstack 560
    .endprolog
    lea rax, [rbp-264]
    mov QWORD PTR [rbp-272], rax
    lea r8, [rbp-8]
    mov rdx, -5
    lea rcx, [rbp-528]
    call SYS__Param
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-272]
    call SYS__SAssign
    movsxd rax, DWORD PTR [rbp-8]
    mov DWORD PTR [rbp-4], eax
L1825:
    movsxd rax, DWORD PTR [rbp-4]
    lea rsp, [rbp]
    pop rbp
    ret
SYS_ParamCount ENDP
)~~" },
{ "SYS_ParamStr", R"~~(
SYS_ParamStr PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 304
    .allocstack 304
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-16], rax
    lea r8, [rbp-4]
    movsxd rdx, DWORD PTR [rbp+24]
    lea rcx, [rbp-272]
    call SYS__Param
    mov rdx, rax
    mov r8d, 255
    mov rcx, QWORD PTR [rbp-16]
    call SYS__SAssign
L1826:
    mov rax, QWORD PTR [rbp+16]
    lea rsp, [rbp]
    pop rbp
    ret
SYS_ParamStr ENDP
)~~" },
{ "SYS__FreeMem", R"~~(
SYS__FreeMem PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov rax, QWORD PTR [rbp+16]
    test rax, rax
    jne L1828
    mov ecx, 204
    call SYS_RunError
L1828:
    call GetProcessHeap
    mov rcx, rax
    mov r8, QWORD PTR [rbp+16]
    xor edx, edx
    call HeapFree
    movsxd rax, eax
    test rax, rax
    jne L1829
    mov ecx, 204
    call SYS_RunError
L1829:
L1827:
    lea rsp, [rbp]
    pop rbp
    ret
SYS__FreeMem ENDP
)~~" },
{ "SYS__GetMem", R"~~(
SYS__GetMem PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    call GetProcessHeap
    mov rcx, rax
    mov r8, QWORD PTR [rbp+16]
    xor edx, edx
    call HeapAlloc
    mov QWORD PTR [rbp-16], rax
    mov rax, QWORD PTR [rbp-16]
    test rax, rax
    jne L1831
    mov ecx, 203
    call SYS_RunError
L1831:
    mov rax, QWORD PTR [rbp-16]
    mov QWORD PTR [rbp-8], rax
L1830:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__GetMem ENDP
)~~" },
{ "SYS_Move", R"~~(
SYS_Move PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    mov rax, QWORD PTR [rbp+16]
    mov QWORD PTR [rbp-8], rax
    mov rax, QWORD PTR [rbp+24]
    mov rdx, rax
    movsxd r8, DWORD PTR [rbp+32]
    mov rcx, QWORD PTR [rbp-8]
    call SYS__Move
L1832:
    lea rsp, [rbp]
    pop rbp
    ret
SYS_Move ENDP
)~~" },
{ "SYS_Sqrt", R"~~(
SYS_Sqrt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    movsd xmm0, QWORD PTR [rbp+16]
    xorpd xmm1, xmm1
    ucomisd xmm0, xmm1
    jae L1834
    mov ecx, 207
    call SYS_RunError
L1834:
    movsd xmm0, QWORD PTR [rbp+16]
    call SYS__Sqrt
    movsd QWORD PTR [rbp-8], xmm0
L1833:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS_Sqrt ENDP
)~~" },
{ "SYS_Sin", R"~~(
SYS_Sin PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    fld QWORD PTR [rbp+16]
    fsin
    fstp QWORD PTR [rbp-8]
L1835:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS_Sin ENDP
)~~" },
{ "SYS_Cos", R"~~(
SYS_Cos PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    fld QWORD PTR [rbp+16]
    fcos
    fstp QWORD PTR [rbp-8]
L1836:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS_Cos ENDP
)~~" },
{ "SYS_ArcTan", R"~~(
SYS_ArcTan PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    fld QWORD PTR [rbp+16]
    fld1
    fpatan
    fstp QWORD PTR [rbp-8]
L1837:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS_ArcTan ENDP
)~~" },
{ "SYS_Int", R"~~(
SYS_Int PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    movsd xmm0, QWORD PTR [rbp+16]
    movsd QWORD PTR [rbp-16], xmm0
    btr QWORD PTR [rbp-16], 63
    movsd xmm0, QWORD PTR [rbp-16]
    movsd xmm1, QWORD PTR RC_R_8
    ucomisd xmm0, xmm1
    jae L1839
    movsd xmm0, QWORD PTR [rbp+16]
    cvttsd2si rax, xmm0
    cvtsi2sd xmm0, rax
    movsd QWORD PTR [rbp-8], xmm0
    jmp L1840
L1839:
    movsd xmm0, QWORD PTR [rbp+16]
    movsd QWORD PTR [rbp-8], xmm0
L1840:
L1838:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS_Int ENDP
)~~" },
{ "SYS__RandR", R"~~(
SYS__RandR PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    call SYS__NextRand
    cvtsi2sd xmm0, rax
    movsd xmm1, QWORD PTR RC_R_9
    divsd xmm0, xmm1
    movsd QWORD PTR [rbp-8], xmm0
L1841:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__RandR ENDP
)~~" },
{ "SYS__Ln", R"~~(
SYS__Ln PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    fldln2
    fld QWORD PTR [rbp+16]
    fyl2x
    fstp QWORD PTR [rbp-8]
L1842:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Ln ENDP
)~~" },
{ "SYS__Exp", R"~~(
SYS__Exp PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    fld QWORD PTR [rbp+16]
    fldl2e
    fmulp st(1), st(0)
    fld st(0)
    frndint
    fsub st(1), st(0)
    fxch st(1)
    f2xm1
    fld1
    faddp st(1), st(0)
    fscale
    fstp st(1)
    fstp QWORD PTR [rbp-8]
L1843:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Exp ENDP
)~~" },
{ "SYS__Param", R"~~(
SYS__Param PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 576
    .allocstack 576
    .endprolog
    mov QWORD PTR [rbp+16], rcx
    mov QWORD PTR [rbp+24], rdx
    mov QWORD PTR [rbp+32], r8
    call GetCommandLineA
    mov QWORD PTR [rbp-8], rax
    mov DWORD PTR [rbp-12], 0
    mov DWORD PTR [rbp-16], -1
    mov rax, QWORD PTR [rbp+16]
    mov BYTE PTR [rax], 0
L1845:
L1848:
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    je L1850
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 9
    jne L1849
L1850:
    inc DWORD PTR [rbp-12]
    jmp L1848
L1849:
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    jne L1851
    mov rax, QWORD PTR [rbp+32]
    mov rdx, rax
    movsxd rax, DWORD PTR [rbp-16]
    mov DWORD PTR [rdx], eax
    jmp L1844
L1851:
    mov BYTE PTR [rbp-272], 0
    mov BYTE PTR [rbp-273], 0
L1852:
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    test rax, rax
    je L1853
    movzx eax, BYTE PTR [rbp-273]
    test al, al
    jnz L1854
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 32
    je L1853
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 9
    je L1853
L1854:
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    cmp rax, 34
    jne L1855
    movzx eax, BYTE PTR [rbp-273]
    xor eax, 1
    mov BYTE PTR [rbp-273], al
    jmp L1856
L1855:
    mov r8d, 255
    lea rdx, [rbp-272]
    lea rcx, [rbp-536]
    call SYS__SAssign
    mov rax, QWORD PTR [rbp-8]
    movsxd rcx, DWORD PTR [rbp-12]
    lea rax, [rax+rcx]
    movzx eax, BYTE PTR [rax]
    mov rdx, rax
    lea rcx, [rbp-536]
    call SYS__SAppendC
    lea rax, [rbp-536]
    mov rdx, rax
    mov r8d, 255
    lea rcx, [rbp-272]
    call SYS__SAssign
L1856:
    inc DWORD PTR [rbp-12]
    jmp L1852
L1853:
    inc DWORD PTR [rbp-16]
    movsxd rax, DWORD PTR [rbp-16]
    movsxd rcx, DWORD PTR [rbp+24]
    cmp rax, rcx
    jne L1857
    mov rax, QWORD PTR [rbp+16]
    mov rcx, rax
    mov r8d, 255
    lea rdx, [rbp-272]
    call SYS__SAssign
    jmp L1844
L1857:
L1846:
    jmp L1845
L1847:
L1844:
    mov rax, QWORD PTR [rbp+16]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Param ENDP
)~~" },
{ "SYS__Sqrt", R"~~(
SYS__Sqrt PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsd QWORD PTR [rbp+16], xmm0
    sqrtsd xmm0, QWORD PTR [rbp+16]
    movsd QWORD PTR [rbp-8], xmm0
L1858:
    movsd xmm0, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__Sqrt ENDP
)~~" },
{ "SYS__NextRand", R"~~(
SYS__NextRand PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 48
    .allocstack 48
    .endprolog
    movsxd rax, DWORD PTR SYS_RandSeed
    imul rax, rax, 134775813
    movsxd rax, eax
    inc rax
    movsxd rax, eax
    mov DWORD PTR SYS_RandSeed, eax
    movsxd rax, DWORD PTR SYS_RandSeed
    mov rcx, 0FFFFFFFFh
    and rax, rcx
    mov QWORD PTR [rbp-8], rax
L1859:
    mov rax, QWORD PTR [rbp-8]
    lea rsp, [rbp]
    pop rbp
    ret
SYS__NextRand ENDP
)~~" },
{ nullptr, nullptr } };
const RtEntry kRtData[] = {
{ "AddVectoredExceptionHandler", R"~~(EXTERN AddVectoredExceptionHandler:PROC
)~~" },
{ "Beep", R"~~(EXTERN Beep:PROC
)~~" },
{ "CloseHandle", R"~~(EXTERN CloseHandle:PROC
)~~" },
{ "CreateFileA", R"~~(EXTERN CreateFileA:PROC
)~~" },
{ "DeleteFileA", R"~~(EXTERN DeleteFileA:PROC
)~~" },
{ "ExitProcess", R"~~(EXTERN ExitProcess:PROC
)~~" },
{ "FillConsoleOutputAttribute", R"~~(EXTERN FillConsoleOutputAttribute:PROC
)~~" },
{ "FillConsoleOutputCharacterA", R"~~(EXTERN FillConsoleOutputCharacterA:PROC
)~~" },
{ "GetCommandLineA", R"~~(EXTERN GetCommandLineA:PROC
)~~" },
{ "GetConsoleMode", R"~~(EXTERN GetConsoleMode:PROC
)~~" },
{ "GetConsoleOutputCP", R"~~(EXTERN GetConsoleOutputCP:PROC
)~~" },
{ "GetConsoleScreenBufferInfo", R"~~(EXTERN GetConsoleScreenBufferInfo:PROC
)~~" },
{ "GetLastError", R"~~(EXTERN GetLastError:PROC
)~~" },
{ "GetLocalTime", R"~~(EXTERN GetLocalTime:PROC
)~~" },
{ "GetProcessHeap", R"~~(EXTERN GetProcessHeap:PROC
)~~" },
{ "GetStdHandle", R"~~(EXTERN GetStdHandle:PROC
)~~" },
{ "GetTickCount", R"~~(EXTERN GetTickCount:PROC
)~~" },
{ "HeapAlloc", R"~~(EXTERN HeapAlloc:PROC
)~~" },
{ "HeapFree", R"~~(EXTERN HeapFree:PROC
)~~" },
{ "MoveFileA", R"~~(EXTERN MoveFileA:PROC
)~~" },
{ "ReadConsoleInputA", R"~~(EXTERN ReadConsoleInputA:PROC
)~~" },
{ "ReadFile", R"~~(EXTERN ReadFile:PROC
)~~" },
{ "SetConsoleCursorPosition", R"~~(EXTERN SetConsoleCursorPosition:PROC
)~~" },
{ "SetConsoleOutputCP", R"~~(EXTERN SetConsoleOutputCP:PROC
)~~" },
{ "SetConsoleTextAttribute", R"~~(EXTERN SetConsoleTextAttribute:PROC
)~~" },
{ "SetEndOfFile", R"~~(EXTERN SetEndOfFile:PROC
)~~" },
{ "SetFilePointerEx", R"~~(EXTERN SetFilePointerEx:PROC
)~~" },
{ "SetThreadStackGuarantee", R"~~(EXTERN SetThreadStackGuarantee:PROC
)~~" },
{ "Sleep", R"~~(EXTERN Sleep:PROC
)~~" },
{ "WriteConsoleOutputCharacterA", R"~~(EXTERN WriteConsoleOutputCharacterA:PROC
)~~" },
{ "WriteFile", R"~~(EXTERN WriteFile:PROC
)~~" },
{ "RC_R_1", R"~~(RC_R_1 QWORD 03FF0000000000000h    ; 1
)~~" },
{ "RC_R_5", R"~~(RC_R_5 QWORD 03FF921FB54442D18h    ; 1.5707963267948966
)~~" },
{ "RC_R_3", R"~~(RC_R_3 QWORD 04000000000000000h    ; 2
)~~" },
{ "RC_R_2", R"~~(RC_R_2 QWORD 0400921FB54442D18h    ; 3.1415926535897931
)~~" },
{ "RC_R_6", R"~~(RC_R_6 QWORD 04024000000000000h    ; 10
)~~" },
{ "RC_R_7", R"~~(RC_R_7 QWORD 040862E3D70A3D70Ah    ; 709.77999999999997
)~~" },
{ "RC_R_9", R"~~(RC_R_9 QWORD 041F0000000000000h    ; 4294967296
)~~" },
{ "RC_R_8", R"~~(RC_R_8 QWORD 0432FF973CAFA8000h    ; 4500000000000000
)~~" },
{ "RC_R_4", R"~~(RC_R_4 QWORD 0BFF0000000000000h    ; -1
)~~" },
{ "RC_S_19", R"~~(RC_S_19 BYTE 1,' '
)~~" },
{ "RC_S_39", R"~~(RC_S_39 BYTE 16,'                '
)~~" },
{ "RC_S_2", R"~~(RC_S_2 BYTE 9,' at line '
)~~" },
{ "RC_S_13", R"~~(RC_S_13 BYTE 11,' characters'
)~~" },
{ "RC_S_8", R"~~(RC_S_8 BYTE 23,' is out of range (1 to '
)~~" },
{ "RC_S_3", R"~~(RC_S_3 BYTE 4,' of '
)~~" },
{ "RC_S_9", R"~~(RC_S_9 BYTE 1,')'
)~~" },
{ "RC_S_12", R"~~(RC_S_12 BYTE 24,') is outside a field of '
)~~" },
{ "RC_S_18", R"~~(RC_S_18 BYTE 1,'+'
)~~" },
{ "RC_S_37", R"~~(RC_S_37 BYTE 2,', '
)~~" },
{ "RC_S_16", R"~~(RC_S_16 BYTE 1,'-'
)~~" },
{ "RC_S_4", R"~~(RC_S_4 BYTE 1,'.'
)~~" },
{ "RC_S_17", R"~~(RC_S_17 BYTE 1,'0'
)~~" },
{ "RC_S_11", R"~~(RC_S_11 BYTE 1,':'
)~~" },
{ "RC_S_6", R"~~(RC_S_6 BYTE 2,': '
)~~" },
{ "RC_S_38", R"~~(RC_S_38 BYTE 32,'CALL: there is no program named '
)~~" },
{ "RC_S_5", R"~~(RC_S_5 BYTE 20,'COBOL run-time error'
)~~" },
{ "RC_S_14", R"~~(RC_S_14 BYTE 25,'PERFORM nested too deeply'
)~~" },
{ "RC_S_30", R"~~(RC_S_30 BYTE 30,'READ after the end of the file'
)~~" },
{ "RC_S_29", R"~~(RC_S_29 BYTE 43,'REWRITE or DELETE without a successful READ'
)~~" },
{ "RC_S_1", R"~~(RC_S_1 BYTE 14,'Runtime error '
)~~" },
{ "RC_S_23", R"~~(RC_S_23 BYTE 13,'access denied'
)~~" },
{ "RC_S_35", R"~~(RC_S_35 BYTE 10,'disk error'
)~~" },
{ "RC_S_26", R"~~(RC_S_26 BYTE 13,'duplicate key'
)~~" },
{ "RC_S_21", R"~~(RC_S_21 BYTE 11,'end of file'
)~~" },
{ "RC_S_20", R"~~(RC_S_20 BYTE 10,'file error'
)~~" },
{ "RC_S_22", R"~~(RC_S_22 BYTE 14,'file not found'
)~~" },
{ "RC_S_36", R"~~(RC_S_36 BYTE 12,'file status '
)~~" },
{ "RC_S_28", R"~~(RC_S_28 BYTE 21,'keys are out of order'
)~~" },
{ "RC_S_27", R"~~(RC_S_27 BYTE 16,'record not found'
)~~" },
{ "RC_S_10", R"~~(RC_S_10 BYTE 24,'reference modification ('
)~~" },
{ "RC_S_7", R"~~(RC_S_7 BYTE 10,'subscript '
)~~" },
{ "RC_S_33", R"~~(RC_S_33 BYTE 69,'the file does not have the record size or keys this program '
    BYTE 'describes'
)~~" },
{ "RC_S_24", R"~~(RC_S_24 BYTE 24,'the file is already open'
)~~" },
{ "RC_S_25", R"~~(RC_S_25 BYTE 20,'the file is not open'
)~~" },
{ "RC_S_34", R"~~(RC_S_34 BYTE 28,'the file is not open for I-O'
)~~" },
{ "RC_S_31", R"~~(RC_S_31 BYTE 30,'the file is not open for input'
)~~" },
{ "RC_S_32", R"~~(RC_S_32 BYTE 31,'the file is not open for output'
)~~" },
{ "RC_S_15", R"~~(RC_S_15 BYTE 32,'too many values for one FUNCTION'
)~~" },
{ "SYS__MxOff", R"~~(SYS__MxOff DWORD 01F80h
)~~" },
{ "SYS__MxOn", R"~~(SYS__MxOn DWORD 01B00h
)~~" },
{ "RV_Before$1", R"~~(RV_Before$1 BYTE 0,0,31,0,59,0,90,0,120,0,151,0,181,0,212,0
    BYTE 243,0,17,1,48,1,78,1
)~~" },
{ "SYS_Input", R"~~(SYS_Input BYTE 4372 DUP(?)
)~~" },
{ "SYS_Output", R"~~(SYS_Output BYTE 4372 DUP(?)
)~~" },
{ "SYS_ExitCode", R"~~(SYS_ExitCode WORD ?
)~~" },
{ "SYS_InOutRes", R"~~(SYS_InOutRes WORD ?
)~~" },
{ "SYS_RandSeed", R"~~(SYS_RandSeed DWORD ?
)~~" },
{ "SYS__Line", R"~~(SYS__Line DWORD ?
)~~" },
{ "SYS__OldCP", R"~~(SYS__OldCP DWORD ?
)~~" },
{ "SYS_ExitProc", R"~~(SYS_ExitProc QWORD ?
)~~" },
{ "SYS_ErrorAddr", R"~~(SYS_ErrorAddr QWORD ?
)~~" },
{ "SYS__ErrLine", R"~~(SYS__ErrLine DWORD ?
)~~" },
{ "SYS__Files", R"~~(SYS__Files QWORD ?
)~~" },
{ "RV_DS", R"~~(RV_DS BYTE 153300 DUP(?)
)~~" },
{ "RV_SP", R"~~(RV_SP DWORD ?
)~~" },
{ "RV_ReturnCode", R"~~(RV_ReturnCode DWORD ?
)~~" },
{ "RV_Tally", R"~~(RV_Tally DWORD ?
)~~" },
{ "RV_CurSym", R"~~(RV_CurSym BYTE ?
)~~" },
{ "RV_DecPt", R"~~(RV_DecPt BYTE ?
)~~" },
{ "RV_FnLen", R"~~(RV_FnLen DWORD ?
)~~" },
{ "RV_FnBuf", R"~~(RV_FnBuf BYTE 64 DUP(?)
)~~" },
{ "RV_FnNext", R"~~(RV_FnNext DWORD ?
)~~" },
{ "RV_FnCap", R"~~(RV_FnCap BYTE 32 DUP(?)
)~~" },
{ "RV_P10", R"~~(RV_P10 BYTE 152 DUP(?)
)~~" },
{ "RV_PerfStack", R"~~(RV_PerfStack BYTE 131072 DUP(?)
)~~" },
{ "RV_PerfPtr", R"~~(RV_PerfPtr QWORD ?
)~~" },
{ "RV_InitDone", R"~~(RV_InitDone BYTE ?
)~~" },
{ "RV_Capt", R"~~(RV_Capt QWORD ?
)~~" },
{ "RV_CaptN", R"~~(RV_CaptN DWORD ?
)~~" },
{ "RV_SrcNames", R"~~(RV_SrcNames QWORD ?
)~~" },
{ "RV_DivZero", R"~~(RV_DivZero BYTE ?
)~~" },
{ "RV_LineBuf", R"~~(RV_LineBuf BYTE 8192 DUP(?)
)~~" },
{ "RV_LineLen", R"~~(RV_LineLen DWORD ?
)~~" },
{ "RV_StD", R"~~(RV_StD QWORD ?
)~~" },
{ "RV_StLen", R"~~(RV_StLen DWORD ?
)~~" },
{ "RV_StPos", R"~~(RV_StPos DWORD ?
)~~" },
{ "RV_StOver", R"~~(RV_StOver BYTE ?
)~~" },
{ "RV_UnS", R"~~(RV_UnS QWORD ?
)~~" },
{ "RV_UnLen", R"~~(RV_UnLen DWORD ?
)~~" },
{ "RV_UnPos", R"~~(RV_UnPos DWORD ?
)~~" },
{ "RV_UnCnt", R"~~(RV_UnCnt DWORD ?
)~~" },
{ "RV_UnNDel", R"~~(RV_UnNDel DWORD ?
)~~" },
{ "RV_UnTally", R"~~(RV_UnTally DWORD ?
)~~" },
{ "RV_UnHit", R"~~(RV_UnHit DWORD ?
)~~" },
{ "RV_UnDel", R"~~(RV_UnDel BYTE 128 DUP(?)
)~~" },
{ "RV_UnDelL", R"~~(RV_UnDelL BYTE 64 DUP(?)
)~~" },
{ "RV_UnAll", R"~~(RV_UnAll BYTE 16 DUP(?)
)~~" },
{ "RV_SpaceDesc", R"~~(RV_SpaceDesc BYTE 20 DUP(?)
)~~" },
{ "RV_InP", R"~~(RV_InP QWORD ?
)~~" },
{ "RV_InLen", R"~~(RV_InLen DWORD ?
)~~" },
{ "RV_InLo", R"~~(RV_InLo DWORD ?
)~~" },
{ "RV_InHi", R"~~(RV_InHi DWORD ?
)~~" },
{ "RV_InMark", R"~~(RV_InMark QWORD ?
)~~" },
{ "RV_InOrg", R"~~(RV_InOrg QWORD ?
)~~" },
{ "RV_InCap", R"~~(RV_InCap DWORD ?
)~~" },
{ "RV_CatP", R"~~(RV_CatP QWORD ?
)~~" },
{ "RV_CatN", R"~~(RV_CatN DWORD ?
)~~" },
{ "RV_Fld", R"~~(RV_Fld BYTE 9472 DUP(?)
)~~" },
{ "RV_NFld", R"~~(RV_NFld DWORD ?
)~~" },
{ "RV_ScIn", R"~~(RV_ScIn QWORD ?
)~~" },
{ "RV_ScOut", R"~~(RV_ScOut QWORD ?
)~~" },
{ "RV_ScCon", R"~~(RV_ScCon BYTE ?
)~~" },
{ "RV_ScInit", R"~~(RV_ScInit BYTE ?
)~~" },
{ "RV_ScAcc", R"~~(RV_ScAcc BYTE ?
)~~" },
{ "RV_ScIns", R"~~(RV_ScIns BYTE ?
)~~" },
{ "RV_ScDef", R"~~(RV_ScDef DWORD ?
)~~" },
{ "RV_ScRow", R"~~(RV_ScRow DWORD ?
)~~" },
{ "RV_ScCol", R"~~(RV_ScCol DWORD ?
)~~" },
{ "RV_ScEnd", R"~~(RV_ScEnd DWORD ?
)~~" },
{ "RV_ScLast", R"~~(RV_ScLast DWORD ?
)~~" },
{ "RV_CrtStat", R"~~(RV_CrtStat DWORD ?
)~~" },
{ "RV_ScInfo", R"~~(RV_ScInfo BYTE 22 DUP(?)
)~~" },
{ "RV_ScOld", R"~~(RV_ScOld QWORD ?
)~~" },
{ "RV_ScNumBuf", R"~~(RV_ScNumBuf BYTE 256 DUP(?)
)~~" },
{ "RV_TmpName", R"~~(RV_TmpName BYTE 520 DUP(?)
)~~" },
{ "RV_PathD", R"~~(RV_PathD BYTE 528 DUP(?)
)~~" },
{ "RV_PathI", R"~~(RV_PathI BYTE 528 DUP(?)
)~~" },
{ "RV_PathO", R"~~(RV_PathO BYTE 528 DUP(?)
)~~" },
{ "RV_HasDup", R"~~(RV_HasDup BYTE ?
)~~" },
{ "RV_OpenFiles", R"~~(RV_OpenFiles QWORD ?
)~~" },
{ "RV_OldExit", R"~~(RV_OldExit QWORD ?
)~~" },
{ "RV_ExitSet", R"~~(RV_ExitSet BYTE ?
)~~" },
{ "RV_SoRecs", R"~~(RV_SoRecs QWORD ?
)~~" },
{ "RV_SoTmp", R"~~(RV_SoTmp QWORD ?
)~~" },
{ "RV_SoN", R"~~(RV_SoN DWORD ?
)~~" },
{ "RV_SoCap", R"~~(RV_SoCap DWORD ?
)~~" },
{ "RV_SoLen", R"~~(RV_SoLen DWORD ?
)~~" },
{ "RV_SoPos", R"~~(RV_SoPos DWORD ?
)~~" },
{ "RV_SoNK", R"~~(RV_SoNK DWORD ?
)~~" },
{ "RV_SoKeys", R"~~(RV_SoKeys QWORD ?
)~~" },
{ nullptr, nullptr } };
