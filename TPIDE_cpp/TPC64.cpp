// ============================================================================
//  TPC64 - a Turbo Pascal compiler that writes 64-bit Microsoft Assembly (MASM)
//
//  Build (x64 Native Tools Command Prompt for VS):
//      cl /nologo /EHsc /std:c++17 /O2 /W4 TPC64.cpp
//  Use:
//      TPC64 HELLO.PAS        HELLO.PAS -> HELLO.EXE
//      TPC64 -S HELLO.PAS     the same, and keep HELLO.ASM
//      TPC64 -A HELLO.PAS     write HELLO.ASM only
//      TPC64 -Ulib HELLO.PAS  also look for units in the directory lib
//  Units (USES) are found as NAME.PAS beside the file that uses them, and are
//  compiled together with the program into one .ASM file.
//  The .ASM file is deleted once the .EXE is made, unless -S is given.
//  ml64.exe and link.exe must be on the PATH, as they are in that prompt.
//
//  How it works: source -> tokens -> typed syntax tree -> MASM.
//  The runtime library is Pascal too (see the end of this file). It is
//  compiled along with your program, and only the routines used are emitted.
// ============================================================================
#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using std::string;
using std::vector;
typedef int64_t i64;
typedef uint64_t u64;

extern const char* const kSystemSrc[];
extern const char* const kCrtSrc[];
extern const char* const kDosSrc[];

// ---------------------------------------------------------------- utilities --
static string lower(string s) { for (char& c : s) c = (char)tolower((unsigned char)c); return s; }
static string upper(string s) { for (char& c : s) c = (char)toupper((unsigned char)c); return s; }
static string num(i64 v) { return std::to_string(v); }

struct SrcFile { string name; bool unit = false; vector<string> lines; bool sys = false; };

struct CompileError { int code; string msg; const SrcFile* f; int line, col; };

// ------------------------------------------------------------------- tokens --
enum class T { Eof, Ident, Key, Int, Real, Str, Op, Asm };
enum : unsigned { swR = 1, swI = 2, swQ = 4, swV = 8 };

struct Tok {
    T k = T::Eof;
    string s, raw;             // s: lower-case name / operator / string bytes
    i64 i = 0;
    double r = 0;
    int line = 1, col = 1;
    unsigned sw = swI | swV;
    const SrcFile* f = nullptr;
};

static const char* errText(int c) {
    switch (c) {
    case 2: return "Identifier expected";        case 3: return "Unknown identifier";
    case 4: return "Duplicate identifier";       case 5: return "Syntax error";
    case 6: return "Error in real constant";     case 7: return "Error in integer constant";
    case 8: return "String constant exceeds line"; case 10: return "Unexpected end of file";
    case 12: return "Type identifier expected";  case 15: return "File not found";
    case 20: return "Variable identifier expected"; case 21: return "Error in type";
    case 22: return "Structure too large";       case 23: return "Set base type out of range";
    case 25: return "Invalid string length";     case 26: return "Type mismatch";
    case 27: return "Invalid subrange base type";
    case 28: return "Lower bound greater than upper bound";
    case 29: return "Ordinal type expected";     case 30: return "Integer constant expected";
    case 31: return "Constant expected";         case 34: return "Invalid function result type";
    case 36: return "BEGIN expected";            case 37: return "END expected";
    case 38: return "Integer expression expected"; case 39: return "Ordinal expression expected";
    case 40: return "Boolean expression expected";
    case 41: return "Operand types do not match operator";
    case 42: return "Error in expression";       case 43: return "Illegal assignment";
    case 44: return "Field identifier expected"; case 50: return "DO expected";
    case 54: return "OF expected";               case 55: return "INTERFACE expected";     case 56: return "IMPLEMENTATION expected";
    case 57: return "THEN expected";
    case 58: return "TO or DOWNTO expected";     case 59: return "Undefined forward";
    case 62: return "Division by zero";          case 64: return "Cannot Read or Write variables of this type";
    case 65: return "Pointer variable expected"; case 66: return "String variable expected";
    case 68: return "Circular unit reference"; case 69: return "Unit name mismatch";
    case 76: return "Constant out of range";     case 77: return "File variable expected";
    case 79: return "Integer or real expression expected";
    case 80: return "Label not within current block"; case 81: return "Label already defined";
    case 82: return "Undefined label in preceding statement part";
    case 85: return "\";\" expected";  case 86: return "\":\" expected";
    case 87: return "\",\" expected";  case 88: return "\"(\" expected";
    case 89: return "\")\" expected";  case 90: return "\"=\" expected";
    case 91: return "\":=\" expected"; case 92: return "\"[\" or \"(.\" expected";
    case 93: return "\"]\" or \".)\" expected"; case 94: return "\".\" expected";
    case 95: return "\"..\" expected"; case 97: return "Invalid FOR control variable";
    case 98: return "Integer variable expected"; case 99: return "Files are not allowed here";
    case 103: return "Integer or real variable expected"; case 113: return "Error in statement";
    case 122: return "Invalid variable reference";
    case 131: return "Header does not match previous definition";
    case 143: return "Invalid procedure or function reference";
    case 147: return "Object type expected";     case 148: return "Local object types are not allowed";
    case 149: return "VIRTUAL expected";         case 150: return "Method identifier expected";
    case 151: return "Virtual constructors are not allowed"; case 152: return "Constructor identifier expected";
    case 153: return "Destructor identifier expected"; case 154: return "Fail only allowed within constructors";
    case 999: return "Not supported by TPC64 yet";
    }
    return "Error";
}
[[noreturn]] static void failAt(const Tok& t, int code, const string& extra = "") {
    string m = errText(code);
    if (!extra.empty()) m += " (" + extra + ")";
    throw CompileError{ code, m, t.f, t.line, t.col };
}

static const std::set<string> kKeys = {
    "and","array","begin","case","const","div","do","downto","else","end","file","for",
    "function","goto","if","implementation","in","inline","interface","label","mod","nil","not",
    "object","of","or","packed","procedure","program","record","repeat","set","shl","shr","string",
    "inherited","then","to","type","unit","until","uses","var","while","with","xor","constructor","destructor" };

// -------------------------------------------------------------------- lexer --
class Lexer {
    vector<Tok>& out;
    std::set<string>& defs;
    unsigned& sw;
    int depth;
    vector<bool> cond;                       // {$IFDEF} nesting: true = active
    SrcFile* f = nullptr;
    string src; size_t p = 0; int line = 1; size_t bol = 0;

    bool active() const { for (bool b : cond) if (!b) return false; return true; }
    Tok mk(T k) const { Tok t; t.k = k; t.line = line; t.col = (int)(p - bol) + 1; t.sw = sw; t.f = f; return t; }
    char at(size_t i) const { return i < src.size() ? src[i] : '\0'; }
    void adv() { if (at(p) == '\n') { line++; bol = p + 1; } p++; }

    static unsigned switchBit(char c) { return c == 'R' ? swR : c == 'I' ? swI : c == 'Q' ? swQ : c == 'V' ? swV : 0u; }
    void directive(const string& d, const Tok& where) {
        std::istringstream is(d);
        string w; is >> w; w = upper(w);
        string rest; std::getline(is, rest);
        size_t a = rest.find_first_not_of(" \t"), b = rest.find_last_not_of(" \t\r\n");
        rest = a == string::npos ? "" : rest.substr(a, b - a + 1);
        if (w == "IFDEF") { cond.push_back(defs.count(upper(rest)) > 0); return; }
        if (w == "IFNDEF") { cond.push_back(defs.count(upper(rest)) == 0); return; }
        if (w == "IFOPT") {                        // {$IFOPT R+}
            char c = rest.empty() ? ' ' : (char)toupper((unsigned char)rest[0]); bool plus = rest.size() > 1 && rest[1] == '+';
            unsigned bit = switchBit(c);
            bool on = bit ? (sw & bit) != 0 : strchr("NEGXV", c) != nullptr;
            cond.push_back(on == plus); return;
        }
        if (w == "ELSE") { if (!cond.empty()) cond.back() = !cond.back(); return; }
        if (w == "ENDIF") { if (!cond.empty()) cond.pop_back(); return; }
        if (!active()) return;
        if (w == "DEFINE") { defs.insert(upper(rest)); return; }
        if (w == "UNDEF") { defs.erase(upper(rest)); return; }
        if (w == "I" && !rest.empty()) {
            if (depth > 8) failAt(where, 15, rest);
            string nm = rest;
            if (nm.find('.') == string::npos) nm += ".pas";
            size_t sl = f->name.find_last_of("/\\");       // look beside the source file first
            SrcFile* nf = sl == string::npos ? nullptr : load(f->name.substr(0, sl + 1) + nm);
            if (!nf) nf = load(nm);
            if (!nf) failAt(where, 15, rest);
            Lexer sub(out, defs, sw, depth + 1);
            sub.run(nf);
            return;
        }
        for (size_t i = 0; i + 1 < d.size() && (d[i + 1] == '+' || d[i + 1] == '-'); i += 3) {     // {$R+,I-}
            unsigned bit = switchBit((char)toupper((unsigned char)d[i]));
            if (d[i + 1] == '+') sw |= bit; else sw &= ~bit;
            if (i + 2 < d.size() && d[i + 2] != ',') break;
        }
    }
    bool comment() {
        char c = at(p);
        if (c == '/' && at(p + 1) == '/') { while (p < src.size() && at(p) != '\n') adv(); return true; }
        bool brace = c == '{';
        if (!brace && !(c == '(' && at(p + 1) == '*')) return false;
        Tok w = mk(T::Eof);
        adv(); if (!brace) adv();
        string body;
        while (p < src.size()) {
            if (brace ? at(p) == '}' : (at(p) == '*' && at(p + 1) == ')')) break;
            body += at(p); adv();
        }
        if (p >= src.size()) failAt(w, 10);
        adv(); if (!brace) adv();
        if (!body.empty() && body[0] == '$') directive(body.substr(1), w);
        return true;
    }
public:
    Lexer(vector<Tok>& o, std::set<string>& d, unsigned& s, int dep = 0) : out(o), defs(d), sw(s), depth(dep) {}

    static SrcFile* fromText(const string& name, const string& text) {
        SrcFile* sf = new SrcFile; sf->name = name;
        std::istringstream is(text); string l;
        while (std::getline(is, l)) { if (!l.empty() && l.back() == '\r') l.pop_back(); sf->lines.push_back(l); }
        return sf;
    }
    static SrcFile* load(const string& name) {
        std::ifstream in(name, std::ios::binary);
        if (!in) return nullptr;
        std::stringstream ss; ss << in.rdbuf();
        string t = ss.str();
        if (t.size() >= 3 && t.compare(0, 3, "\xEF\xBB\xBF") == 0) t.erase(0, 3);
        size_t z = t.find('\x1A');               // old DOS editors end files with ^Z
        if (z != string::npos) t.resize(z);
        return fromText(name, t);
    }
    void run(SrcFile* file) {
        f = file; p = 0; line = 1; bol = 0;
        for (const string& l : f->lines) { src += l; src += '\n'; }
        for (;;) {
            while (p < src.size() && isspace((unsigned char)at(p))) adv();
            if (p >= src.size()) break;
            if (comment()) continue;
            if (!active()) { adv(); continue; }
            char c = at(p);
            if (isalpha((unsigned char)c) || c == '_') ident();
            else if (isdigit((unsigned char)c) || c == '$') number();
            else if (c == '\'' || c == '#' || (c == '^' && caretChar())) str();
            else op();
        }
        if (depth == 0) out.push_back(mk(T::Eof));
    }
private:
    bool valueSection = false;               // in CONST or a statement part, where ^G is a character
    // ^M style control characters, allowed where a constant can start
    bool caretChar() const {
        if (!isalpha((unsigned char)at(p + 1)) || isalnum((unsigned char)at(p + 2)) || at(p + 2) == '_') return false;
        if (out.empty()) return false;
        const Tok& q = out.back();
        if (q.k == T::Op) return q.s == "(" || q.s == "," || q.s == "+" || q.s == ":=" || q.s == "[" || q.s == "<>" || (q.s == "=" && valueSection);
        return q.k == T::Key && q.s == "of" && valueSection;
    }
    void ident() {
        Tok t = mk(T::Ident);
        while (isalnum((unsigned char)at(p)) || at(p) == '_') t.raw += src[p++];
        t.s = lower(t.raw);
        if (t.s == "asm") {                       // take everything up to END as raw text
            t.k = T::Asm; t.s.clear();
            string word;
            for (;;) {
                if (p >= src.size()) failAt(t, 10);
                char c = at(p);
                if (c == '{') {
                    while (p < src.size() && at(p) != '}') { if (at(p) == '\n') t.s += '\n'; adv(); }
                    adv(); t.s += ' '; continue;
                }
                if (isalpha((unsigned char)c) || c == '_' || c == '@') {
                    word.clear();
                    while (isalnum((unsigned char)at(p)) || at(p) == '_' || at(p) == '@') word += src[p++];
                    if (lower(word) == "end") break;
                    t.s += word; continue;
                }
                t.s += c; adv();
            }
        }
        else if (kKeys.count(t.s)) {
            t.k = T::Key;
            if (t.s == "const" || t.s == "begin") valueSection = true;
            else if (t.s == "type" || t.s == "var" || t.s == "procedure" || t.s == "function" || t.s == "constructor" || t.s == "destructor") valueSection = false;
        }
        out.push_back(t);
    }
    void number() {
        Tok t = mk(T::Int);
        if (at(p) == '$') {
            p++; u64 v = 0; int n = 0;
            while (isxdigit((unsigned char)at(p))) {
                char c = (char)tolower((unsigned char)src[p++]);
                v = v * 16 + (u64)(isdigit((unsigned char)c) ? c - '0' : c - 'a' + 10); n++;
            }
            if (n == 0 || n > 16) failAt(t, 7);
            t.i = (i64)v;
            if (n <= 8) t.i = (i64)(int32_t)(uint32_t)v;      // $FFFFFFFF is -1, as in TP
            out.push_back(t); return;
        }
        size_t b = p;
        while (isdigit((unsigned char)at(p))) p++;
        bool real = false;
        if (at(p) == '.' && isdigit((unsigned char)at(p + 1))) {
            real = true; p++;
            while (isdigit((unsigned char)at(p))) p++;
        }
        if (at(p) == 'e' || at(p) == 'E') {
            size_t q = p + 1;
            if (at(q) == '+' || at(q) == '-') q++;
            if (isdigit((unsigned char)at(q))) { real = true; p = q; while (isdigit((unsigned char)at(p))) p++; }
        }
        string d = src.substr(b, p - b);
        if (real) { t.k = T::Real; t.r = strtod(d.c_str(), nullptr); }
        else {
            u64 v = 0;
            for (char c : d) {
                u64 dg = (u64)(c - '0');
                if (v > (9223372036854775807ULL - dg) / 10) failAt(t, 7);
                v = v * 10 + dg;
            }
            t.i = (i64)v;
        }
        out.push_back(t);
    }
    void str() {
        Tok t = mk(T::Str);
        for (;;) {
            char c = at(p);
            if (c == '\'') {
                p++;
                for (;;) {
                    if (at(p) == '\n' || p >= src.size()) failAt(t, 8);
                    if (at(p) == '\'') { if (at(p + 1) == '\'') { t.s += '\''; p += 2; continue; } p++; break; }
                    t.s += src[p++];
                }
            }
            else if (c == '#') {
                p++; int v = 0, n = 0;
                if (at(p) == '$') { p++; while (isxdigit((unsigned char)at(p))) { char h = (char)tolower((unsigned char)src[p++]); v = v * 16 + (isdigit((unsigned char)h) ? h - '0' : h - 'a' + 10); n++; if (v > 255) break; } }
                else while (isdigit((unsigned char)at(p))) { v = v * 10 + (src[p++] - '0'); n++; if (v > 255) break; }
                if (n == 0 || v > 255) failAt(t, 7);
                t.s += (char)v;
            }
            else if (c == '^' && isalpha((unsigned char)at(p + 1))) { t.s += (char)(toupper((unsigned char)at(p + 1)) - 64); p += 2; }
            else break;
        }
        if (t.s.size() > 255) failAt(t, 25);
        out.push_back(t);
    }
    void op() {
        Tok t = mk(T::Op);
        static const char* two[] = { ":=", "<=", ">=", "<>", "..", "(.", ".)" };
        for (const char* s : two)
            if (at(p) == s[0] && at(p + 1) == s[1]) {
                t.s = s; p += 2;
                if (t.s == "(.") t.s = "[";
                if (t.s == ".)") t.s = "]";
                out.push_back(t); return;
            }
        char c = at(p);
        if (c == '\0' || !strchr("+-*/=<>()[].,:;^@", c)) failAt(t, 5);
        t.s = string(1, c); p++;
        out.push_back(t);
    }
};

// -------------------------------------------------------------------- types --
enum class K { Void, Int, Char, Bool, Enum, Real, Str, Array, Rec, Set, Ptr, Text, Proc };
struct Type; struct Sym; struct Routine;
struct Field { string name; Type* type; int off; const void* priv = nullptr; };   // priv: owning unit, if private
struct Method { string name; Sym* sym; Type* owner; int slot; bool ctor, dtor; const void* priv; };
struct Type {
    K k = K::Void;
    i64 size = 0, lo = 0, hi = 0;
    Type* host = nullptr;             // subrange: the full type
    Type* elem = nullptr;             // array element, pointer target, set base
    Type* index = nullptr;
    vector<Field> fields;
    vector<Sym*> params; Type* ret = nullptr;      // procedural types
    bool isObj = false; Type* parent = nullptr;     // objects
    vector<Method*> methods; vector<Method*> vmt; int vmtOff = -1; string vmtLabel;
    string fwd;                                     // unresolved ^Name
    string name;
};
static Type* mkT(K k, i64 size, i64 lo = 0, i64 hi = 0, const char* nm = "") {
    Type* t = new Type; t->k = k; t->size = size; t->lo = lo; t->hi = hi; t->name = nm; return t;
}
static Type* tShort = mkT(K::Int, 1, -128, 127, "ShortInt");
static Type* tByte = mkT(K::Int, 1, 0, 255, "Byte");
static Type* tInteger = mkT(K::Int, 2, -32768, 32767, "Integer");
static Type* tWord = mkT(K::Int, 2, 0, 65535, "Word");
static Type* tLong = mkT(K::Int, 4, -2147483647LL - 1, 2147483647LL, "LongInt");
static Type* tInt64 = mkT(K::Int, 8, INT64_MIN, INT64_MAX, "Int64");
static Type* tChar = mkT(K::Char, 1, 0, 255, "Char");
static Type* tBool = mkT(K::Bool, 1, 0, 1, "Boolean");
static Type* tDouble = mkT(K::Real, 8, 0, 0, "Double");
static Type* tReal = mkT(K::Real, 8, 0, 0, "Real");
static Type* tExt = mkT(K::Real, 8, 0, 0, "Extended");
static Type* tSingle = mkT(K::Real, 4, 0, 0, "Single");
static Type* tString = mkT(K::Str, 256, 0, 255, "String");
static Type* tPointer = mkT(K::Ptr, 8, 0, 0, "Pointer");
static Type* tVoid = mkT(K::Void, 0, 0, 0, "untyped");
static Type* tText = mkT(K::Text, 4372, 0, 0, "Text");

static Type* root(Type* t) { while (t->host) t = t->host; return t; }
static bool isInt(const Type* t) { return t->k == K::Int; }
static bool isReal(const Type* t) { return t->k == K::Real; }
static bool isOrd(const Type* t) { return t->k == K::Int || t->k == K::Char || t->k == K::Bool || t->k == K::Enum; }
static bool isMem(const Type* t) {       // handled by address, not in a register
    return t->k == K::Str || t->k == K::Array || t->k == K::Rec || t->k == K::Set || t->k == K::Text;
}
static bool isCharArr(Type* t) { return t->k == K::Array && root(t->elem)->k == K::Char && t->elem->size == 1; }
static bool hasFile(const Type* t) {
    if (t->k == K::Text) return true;
    if (t->k == K::Array) return hasFile(t->elem);
    if (t->k == K::Rec) for (const Field& f : t->fields) if (hasFile(f.type)) return true;
    return false;
}
static bool descends(const Type* t, const Type* from) {
    for (; t; t = t->parent) if (t == from) return true;
    return false;
}
static Method* findMethod(Type* t, const string& n) {
    for (; t; t = t->parent) for (Method* m : t->methods) if (m->name == n) return m;
    return nullptr;
}
static Type* strT(int n) {
    if (n == 255) return tString;
    static std::map<int, Type*> m;
    Type*& t = m[n];
    if (!t) { t = mkT(K::Str, n + 1, 0, n); t->name = "String[" + num(n) + "]"; }
    return t;
}
static Type* ordSub(i64 lo, i64 hi, Type* host) {
    Type* t = new Type(*host); t->lo = lo; t->hi = hi; t->host = host; t->name = num(lo) + ".." + num(hi);
    if (host->k == K::Int)
        t->size = lo >= -128 && hi <= 127 ? 1 : lo >= 0 && hi <= 255 ? 1 : lo >= -32768 && hi <= 32767 ? 2
                : lo >= 0 && hi <= 65535 ? 2 : lo >= tLong->lo && hi <= tLong->hi ? 4 : 8;
    return t;
}
// Arithmetic is done in the smallest of Integer, Word, LongInt that holds both operands.
static Type* arith(const Type* a, const Type* b) {
    i64 lo = a->lo < b->lo ? a->lo : b->lo, hi = a->hi > b->hi ? a->hi : b->hi;
    if (lo >= -32768 && hi <= 32767) return tInteger;
    if (lo >= 0 && hi <= 65535) return tWord;
    if (lo >= tLong->lo && hi <= tLong->hi) return tLong;
    return tInt64;
}
static bool sameSig(const Type* a, const Type* b);
static bool sameT(const Type* a, const Type* b) {
    if (a == b) return true;
    if (a->k != b->k || a->size != b->size) return false;
    switch (a->k) {
    case K::Int: case K::Char: case K::Bool: return a->lo == b->lo && a->hi == b->hi;
    case K::Enum: return root(const_cast<Type*>(a)) == root(const_cast<Type*>(b)) && a->lo == b->lo && a->hi == b->hi;
    case K::Real: case K::Str: case K::Text: return true;
    case K::Ptr: return a->elem && b->elem && a->elem == b->elem;
    case K::Set: return a->elem && b->elem && root(a->elem) == root(b->elem);
    case K::Proc: return sameSig(a, b);
    default: return false;
    }
}

// ------------------------------------------------------------------ symbols --
struct Node;
enum class S { Const, Type, Var, Rout, Builtin, Label };
struct Sym {
    S k = S::Var;
    string name;
    Type* type = nullptr;
    Node* cval = nullptr;             // constants
    // variables
    bool global = false, byRef = false, readOnly = false, used = false;
    int level = 0, off = 0;
    string label;
    vector<uint8_t> init; std::map<int, string> rel; bool hasInit = false; vector<Routine*> initCalls;
    Routine* rout = nullptr;
    // labels
    bool defined = false, usedLabel = false; Routine* owner = nullptr;
};
struct Routine {
    string name, label, lib;
    vector<Sym*> params; Type* ret = nullptr; Sym* result = nullptr;
    Routine* parent = nullptr;
    int level = 0, locals = 0, fileNo = 0;
    Type* obj = nullptr; Method* method = nullptr; int hidden = 0;   // methods: Self (and VMT) come first
    bool sys = false, fwd = false, hasBody = false, external = false, queued = false, isMain = false;
    Node* body = nullptr;
    vector<Sym*> vars;
    Tok at;
};
static bool sameSig(const Type* a, const Type* b) {
    if (a->params.size() != b->params.size() || !a->ret != !b->ret) return false;
    if (a->ret && !sameT(a->ret, b->ret)) return false;
    for (size_t i = 0; i < a->params.size(); i++)
        if (!sameT(a->params[i]->type, b->params[i]->type) || a->params[i]->byRef != b->params[i]->byRef) return false;
    return true;
}

// -------------------------------------------------------------- syntax tree --
enum class N {
    // expressions
    Int, Real, Str, SetC, Nil, Var, Deref, Index, Field, Recast, Conv, I2R, Range, Bin, Neg, Not,
    Call, CallPtr, Addr, ProcAddr, Concat, C2S, A2S, In, VmtAddr, NewObj, SetCons, Abs, Sqr, Odd, Len, Trunc64,
    Hi, Lo, Swap, TempA,
    // statements
    Empty, Block, Assign, If, While, Repeat, For, Case, Do, Goto, Label, Exit, Break, Continue,
    Asm, Inc, SetBit
};
struct Arm { vector<std::pair<i64, i64>> v; Node* body = nullptr; };
struct Node {
    N k; Type* t = nullptr;
    vector<Node*> c;
    string op;                 // operators, string constants, asm text
    i64 i = 0, lo = 0, hi = 0;
    double r = 0;
    Sym* sym = nullptr;
    bool chk = false, flag = false;
    vector<Arm> arms;
    int line = 0; const SrcFile* f = nullptr; unsigned sw = 0;
};
static bool isConst(const Node* n) { return n->k == N::Int || n->k == N::Real || n->k == N::Str || n->k == N::SetC || n->k == N::Nil; }
static bool isLV(const Node* n) {
    switch (n->k) {
    case N::Var: case N::Deref: return true;
    case N::Index: case N::Field: case N::Recast: return isLV(n->c[0]);
    default: return false;
    }
}
static bool readOnly(const Node* n) {
    if (n->k == N::Var) return n->sym->readOnly;
    if (n->k == N::Index || n->k == N::Field || n->k == N::Recast) return readOnly(n->c[0]);
    return false;
}
static i64 wrapTo(i64 v, const Type* t) {
    switch (t->size) {
    case 1: return t->lo < 0 ? (i64)(int8_t)v : (i64)(uint8_t)v;
    case 2: return t->lo < 0 ? (i64)(int16_t)v : (i64)(uint16_t)v;
    case 4: return (i64)(int32_t)v;
    default: return v;
    }
}

// ------------------------------------------------------------------- parser --
struct Scope { std::map<string, Sym*> m; Node* withBase = nullptr; Type* rec = nullptr; };

class Parser {
public:
    vector<Tok> toks; size_t p = 0;
    vector<Scope*> scopes;
    vector<Sym*> globals;
    vector<Routine*> routines;
    Routine* cur = nullptr;
    Scope* sysScope = nullptr;
    string prefix = "V_", rprefix = "P_";
    bool sys = false;
    string progName = "PROGRAM";
    std::set<string> defs{ "VER70", "TPC64", "CPU64", "WIN64" };

    // ---- units
    struct Unit { string name; Scope* exported = nullptr; Scope* full = nullptr; };
    std::map<string, Unit*> units;
    vector<Routine*> unitInits;                 // in the order they must run
    vector<string> unitDirs;
    unsigned startSw = swI | swV;               // -$R+ and friends change this
    vector<Type*> objTypes;
    int linesCompiled = 0;
    vector<string> fileNames{ "" };             // units, numbered for run-time error messages
    int curFile = 0;

private:
    std::map<string, Scope*> visible;           // unit names usable as Unit.Name
    const Unit* curUnit = nullptr;
    bool inInterface = false;
    vector<Type*> pendingPtr;
    int loopDepth = 0;

    // ---- token helpers
    const Tok& tk() const { return toks[p]; }
    const Tok& pk(size_t n = 1) const { return toks[p + n < toks.size() ? p + n : toks.size() - 1]; }
    [[noreturn]] void err(int c, const string& x = "") const { failAt(tk(), c, x); }
    [[noreturn]] void errAt(const Tok& t, int c, const string& x = "") const { failAt(t, c, x); }
    bool isOp(const char* s) const { return tk().k == T::Op && tk().s == s; }
    bool isKey(const char* s) const { return tk().k == T::Key && tk().s == s; }
    bool isId(const char* s) const { return tk().k == T::Ident && tk().s == s; }
    bool accOp(const char* s) { if (isOp(s)) { p++; return true; } return false; }
    bool accKey(const char* s) { if (isKey(s)) { p++; return true; } return false; }
    void needOp(const char* s) {
        if (accOp(s)) return;
        static const std::map<string, int> e = { {";",85},{":",86},{",",87},{"(",88},{")",89},{"=",90},{":=",91},{"[",92},{"]",93},{".",94},{"..",95} };
        if (tk().k == T::Eof) err(10);
        err(e.at(s));
    }
    void needKey(const char* s, int code) { if (!accKey(s)) err(tk().k == T::Eof ? 10 : code); }
    Tok ident() { if (tk().k != T::Ident) err(2); return toks[p++]; }

    // ---- scopes
    Node* nn(N k, Type* t = nullptr, vector<Node*> c = {}) const {
        Node* n = new Node; n->k = k; n->t = t; n->c = std::move(c);
        n->line = tk().line; n->f = tk().f; n->sw = tk().sw; return n;
    }
    Sym* findIn(Scope* s, const string& n) const { auto it = s->m.find(n); return it == s->m.end() ? nullptr : it->second; }
    Sym* find(const string& n) const {
        size_t dot = n.find('.');
        if (dot != string::npos) {                 // Unit.Name, see qualify()
            auto it = visible.find(n.substr(0, dot));
            return it == visible.end() ? nullptr : findIn(it->second, n.substr(dot + 1));
        }
        for (size_t i = scopes.size(); i-- > 0;)
            if (!scopes[i]->rec) if (Sym* s = findIn(scopes[i], n)) return s;
        return nullptr;
    }
    // Unit.Name becomes one token, so every later lookup goes straight to that unit
    void qualify() {
        if (tk().k != T::Ident || !(pk().k == T::Op && pk().s == ".") || pk(2).k != T::Ident) return;
        auto it = visible.find(tk().s);
        if (it == visible.end() || findWith(tk().s) || find(tk().s)) return;
        if (!findIn(it->second, pk(2).s)) { p += 2; err(3, tk().raw); }
        toks[p + 2].s = tk().s + "." + pk(2).s;
        p += 2;
    }
    const Field* findField(const Type* t, const string& n) const {
        for (const Field& f : t->fields) if (f.name == n && (!f.priv || f.priv == curUnit)) return &f;
        return nullptr;
    }
    Method* visMethod(Type* t, const string& n) const {
        Method* m = findMethod(t, n);
        return m && m->priv && m->priv != curUnit ? nullptr : m;
    }
    // a field or method made visible by WITH, or by being inside a method
    struct Member { Node* base = nullptr; const Field* f = nullptr; Method* m = nullptr; };
    Member member(const string& n) const {
        for (size_t i = scopes.size(); i-- > 0;) {
            if (!scopes[i]->rec) { if (findIn(scopes[i], n)) return {}; continue; }
            if (const Field* f = findField(scopes[i]->rec, n)) return { scopes[i]->withBase, f, nullptr };
            if (Method* m = visMethod(scopes[i]->rec, n)) return { scopes[i]->withBase, nullptr, m };
        }
        return {};
    }
    bool findWith(const string& n) const { return member(n).base != nullptr; }
    Sym* declare(const Tok& t, S k, Type* ty) {
        Scope* s = scopes.back();
        if (s->m.count(t.s)) errAt(t, 4, t.raw);
        Sym* y = new Sym; y->k = k; y->name = t.raw; y->type = ty;
        s->m[t.s] = y; return y;
    }
    Node* fieldOf(Node* b, const Field& f) const { Node* n = nn(N::Field, f.type, { b }); n->i = f.off; return n; }
    Node* varN(Sym* s) const { Node* n = nn(N::Var, s->type); n->sym = s; return n; }
public:
    Node* iconst(i64 v, Type* t = nullptr) const {
        Node* n = nn(N::Int, t); n->i = v;
        if (!t) n->t = v >= 0 && v <= 127 ? small() : arith(rng(v), rng(v));
        return n;
    }
private:
    static Type* small() { static Type* t = mkT(K::Int, 1, 0, 127, "ShortInt"); return t; }
    static const Type* rng(i64 v) { static Type r[2]; static int k = 0; Type* t = &r[k ^= 1]; t->k = K::Int; t->lo = t->hi = v; return t; }
    Node* rconst(double v) const { Node* n = nn(N::Real, tDouble); n->r = v; return n; }
    Node* sconst(const string& s) const { Node* n = nn(N::Str, strT((int)s.size())); n->op = s; return n; }

    // allocate a local in the current stack frame
    int alloc(Type* t, Routine* r) const {
        i64 a = t->size >= 8 ? 8 : t->size >= 4 ? 4 : t->size >= 2 ? 2 : 1;
        if (t->size > 64000000) err(22);
        i64 n = r->locals + t->size;
        n = (n + a - 1) / a * a;
        if (n > 1000000000) err(22);
        r->locals = (int)n;
        return -(int)n;
    }
    Sym* newVar(const Tok& t, Type* ty) {
        Sym* s = declare(t, S::Var, ty);
        if (cur->level == 0) {
            s->global = true; s->label = prefix + t.raw; s->used = !sys; globals.push_back(s);
        }
        else { s->level = cur->level; s->off = alloc(ty, cur); cur->vars.push_back(s); }
        return s;
    }

public:
    // ---- set up the predefined names
    void predefine() {
        sysScope = new Scope; scopes.push_back(sysScope);
        auto ty = [&](const char* n, Type* t) { Sym* s = new Sym; s->k = S::Type; s->name = n; s->type = t; sysScope->m[lower(n)] = s; };
        for (Type* t : { tShort, tByte, tInteger, tWord, tLong, tInt64, tChar, tBool, tDouble, tReal, tExt, tSingle, tPointer, tText })
            ty(t->name.c_str(), t);
        for (i64 v = 0; v < 2; v++) {
            Sym* s = new Sym; s->k = S::Const; s->name = v ? "True" : "False"; s->type = tBool;
            Node* n = new Node; n->k = N::Int; n->t = tBool; n->i = v; s->cval = n; sysScope->m[v ? "true" : "false"] = s;
        }
        for (const char* n : { "write","writeln","read","readln","str","val","inc","dec","ord","chr","succ","pred","abs","sqr",
            "odd","sizeof","high","low","new","dispose","getmem","freemem","fillchar","include","exclude","length","concat","trunc",
            "round","exit","halt","break","continue","hi","lo","swap","addr","assigned","eof","eoln","seekeof","seekeoln","random","insert","_trunc64","typeof","fail" }) {
            Sym* s = new Sym; s->k = S::Builtin; s->name = n; sysScope->m[n] = s;
        }
    }

    Routine* mainR = nullptr;
    void startMain() { mainR = new Routine; mainR->name = "main program"; mainR->label = "Start"; mainR->isMain = true; cur = mainR; }

    void parseLibrary(const char* const* text, const string& name) {
        string all; for (; *text; text++) all += *text;
        SrcFile* f = Lexer::fromText(name, all); f->sys = true;
        toks.clear(); p = 0;
        unsigned sw = swI | swV; std::set<string> d;
        Lexer(toks, d, sw).run(f);
        sys = true; prefix = "SYS_"; rprefix = "SYS_";
        declarations();
        if (tk().k != T::Eof) err(5);
        sys = false; prefix = "V_"; rprefix = "P_";
    }

    void parseProgram(SrcFile* f) {
        toks.clear(); p = 0;
        unsigned sw = startSw;
        std::set<string> d = defs;
        Lexer(toks, d, sw).run(f);
        linesCompiled += (int)f->lines.size();
        if (isKey("unit")) err(113, "this is a unit; compile the program that uses it");
        if (accKey("program")) {
            progName = ident().raw;
            if (accOp("(")) { do ident(); while (accOp(",")); needOp(")"); }
            needOp(";");
        }
        visible["system"] = sysScope;
        if (accKey("uses")) usesClause(scopes.size());
        scopes.push_back(new Scope);
        visible[lower(progName)] = scopes.back();
        declarations();
        mainR->at = tk();
        if (tk().k == T::Asm || !isKey("begin")) err(tk().k == T::Eof ? 10 : 36);
        mainR->body = compound();
        checkLabels(scopes.back());
        needOp(".");
        for (Routine* r : routines) if (r->fwd && !r->hasBody) errAt(r->at, 59, r->name);
    }

    void usesClause(size_t where) {               // unit scopes go in at scopes[where...]
        do {
            Tok u = ident();
            if (u.s == "system") continue;
            Unit* n = loadUnit(u);
            if (!n->exported) errAt(u, 68, u.raw);
            visible[u.s] = n->exported;
            scopes.insert(scopes.begin() + (long)where++, n->exported);
        } while (accOp(","));
        needOp(";");
    }
    static SrcFile* openUnit(const string& dir, const string& raw) {
        for (const string& b : { raw, raw.substr(0, 8) })           // TP looked for 8-character file names
            for (const string& n : { b + ".pas", lower(b) + ".pas", upper(b) + ".PAS" })
                if (SrcFile* f = Lexer::load(dir + n)) return f;
        return nullptr;
    }
    Unit* loadUnit(const Tok& u) {
        auto it = units.find(u.s);
        if (it != units.end()) return it->second;
        bool lib = u.s == "crt" || u.s == "dos";
        SrcFile* f = nullptr;
        if (!lib) {
            size_t sl = u.f ? u.f->name.find_last_of("/\\") : string::npos;
            f = openUnit(sl == string::npos ? "" : u.f->name.substr(0, sl + 1), u.raw);
            for (const string& d : unitDirs) if (!f) f = openUnit(d, u.raw);
            if (!f) errAt(u, 15, upper(u.raw) + ".PAS");
            f->unit = true;
        }
        Unit* n = units[u.s] = new Unit; n->name = u.raw;
        // set the current compilation aside
        vector<Tok> kToks; kToks.swap(toks); size_t kp = p;
        vector<Scope*> kScopes; kScopes.swap(scopes);
        std::map<string, Scope*> kVis; kVis.swap(visible);
        vector<Type*> kPtr; kPtr.swap(pendingPtr);
        Routine* kCur = cur; string kPre = prefix, kR = rprefix; int kLoop = loopDepth; bool kIn = inInterface; int kFile = curFile; const Unit* kUnit = curUnit;
        scopes = { sysScope, new Scope }; visible["system"] = sysScope; loopDepth = 0; inInterface = false;
        curUnit = n; n->full = scopes.back();
        cur = new Routine; cur->name = "initialization of unit " + u.raw; cur->label = "U_" + u.raw + "$$Init";
        if (!lib) { curFile = (int)fileNames.size(); string b = f->name; fileNames.push_back(upper(b.substr(b.find_last_of("/\\") + 1))); }
        cur->fileNo = curFile;
        if (lib) { parseLibrary(u.s == "crt" ? kCrtSrc : kDosSrc, upper(u.raw)); n->exported = n->full; }
        else parseUnit(f, n);
        toks.swap(kToks); p = kp; scopes.swap(kScopes); visible.swap(kVis); pendingPtr.swap(kPtr);
        cur = kCur; prefix = kPre; rprefix = kR; loopDepth = kLoop; inInterface = kIn; curFile = kFile; curUnit = kUnit;
        return n;
    }
    void parseUnit(SrcFile* f, Unit* n) {
        linesCompiled += (int)f->lines.size();
        unsigned sw = startSw; std::set<string> d = defs;
        p = 0; Lexer(toks, d, sw).run(f);
        Routine* init = cur;
        prefix = rprefix = "U_" + n->name + "$";
        needKey("unit", 5);
        Tok nm = ident(); if (nm.s != lower(n->name)) errAt(nm, 69, nm.raw);
        needOp(";");
        visible[nm.s] = n->full;
        needKey("interface", 55);
        if (accKey("uses")) usesClause(scopes.size() - 1);
        inInterface = true; declarations(); inInterface = false;
        if (!isKey("implementation")) err(tk().k == T::Eof ? 10 : 56);
        n->exported = new Scope(*n->full);
        p++;
        if (accKey("uses")) usesClause(scopes.size() - 1);
        declarations();
        init->at = tk();
        if (isKey("begin")) { init->body = compound(); init->hasBody = true; unitInits.push_back(init); }
        else needKey("end", 36);
        checkLabels(n->full);
        needOp(".");
    }

private:
    void checkLabels(Scope* s) {
        for (auto& kv : s->m) if (kv.second->k == S::Label && kv.second->usedLabel && !kv.second->defined) err(82, kv.second->name);
    }

    // ------------------------------------------------------- declarations --
    void declarations() {
        for (;;) {
            if (accKey("label")) {
                do {
                    Tok t = tk();
                    if (t.k == T::Int) { t.s = t.raw = num(t.i); p++; } else t = ident();
                    declare(t, S::Label, nullptr)->owner = cur;
                } while (accOp(","));
                needOp(";");
            }
            else if (accKey("const")) { do constDecl(); while (tk().k == T::Ident); }
            else if (accKey("type")) {
                do {
                    Tok t = ident(); needOp("=");
                    if (isKey("object")) { objectType(t); needOp(";"); continue; }
                    Type* ty = parseType();
                    if (ty->name.empty()) ty->name = t.raw;
                    declare(t, S::Type, ty); needOp(";");
                } while (tk().k == T::Ident);
                resolvePtrs();
            }
            else if (accKey("var")) {
                do {
                    vector<Tok> ns{ ident() };
                    while (accOp(",")) ns.push_back(ident());
                    needOp(":");
                    Type* ty = parseType(); resolvePtrs();
                    for (Tok& t : ns) newVar(t, ty);
                    needOp(";");
                } while (tk().k == T::Ident);
            }
            else if (isKey("procedure") || isKey("function") || isKey("constructor") || isKey("destructor")) routineDecl();
            else break;
        }
    }
    void resolvePtrs() {
        for (Type* t : pendingPtr) {
            Sym* s = find(t->fwd);
            if (!s || s->k != S::Type) err(3, t->fwd);
            t->elem = s->type;
        }
        pendingPtr.clear();
    }
    void constDecl() {
        Tok t = ident();
        if (accOp(":")) {
            Type* ty = parseType(); needOp("=");
            Sym* s = new Sym; s->k = S::Var; s->name = t.raw; s->type = ty; s->global = true; s->hasInit = true;
            static int serial = 0;
            s->label = cur->level == 0 ? prefix + t.raw : prefix + t.raw + "$" + num(++serial);
            s->used = !sys;
            s->init.assign((size_t)ty->size, 0);
            initValue(s, ty, 0);
            if (scopes.back()->m.count(t.s)) errAt(t, 4, t.raw);
            scopes.back()->m[t.s] = s; globals.push_back(s);
        }
        else {
            needOp("=");
            Node* v = constExpr();
            declare(t, S::Const, v->t)->cval = v;
        }
        needOp(";");
    }
    void poke(Sym* s, i64 off, i64 v, i64 size) { for (i64 k = 0; k < size; k++) s->init[(size_t)(off + k)] = (uint8_t)((u64)v >> (8 * k)); }
    void initValue(Sym* s, Type* ty, i64 off) {
        if (ty->k == K::Array) {
            if (isCharArr(ty) && !isOp("(")) {
                Tok q = tk(); Node* cv = strVal(constExpr()); if (!cv) errAt(q, 26);
                string v = cv->op;
                if ((i64)v.size() != ty->size) err(26);
                for (size_t k = 0; k < v.size(); k++) s->init[(size_t)off + k] = (uint8_t)v[k];
                return;
            }
            needOp("(");
            i64 n = ty->index->hi - ty->index->lo + 1;
            for (i64 k = 0; k < n; k++) { if (k) needOp(","); initValue(s, ty->elem, off + k * ty->elem->size); }
            needOp(")"); return;
        }
        if (ty->k == K::Rec) {
            needOp("(");
            if (ty->vmtOff >= 0) s->rel[(int)off + ty->vmtOff] = ty->vmtLabel;
            do {
                Tok f = ident(); needOp(":");
                bool ok = false;
                for (const Field& x : ty->fields) if (x.name == f.s) { initValue(s, x.type, off + x.off); ok = true; break; }
                if (!ok) errAt(f, 44);
            } while (accOp(";") && !isOp(")"));
            needOp(")"); return;
        }
        if (ty->k == K::Text) err(99);
        Tok at = tk();
        Node* v = expr(ty);
        if (ty->k == K::Proc && v->k == N::ProcAddr) { s->rel[(int)off] = v->sym->rout->label; s->initCalls.push_back(v->sym->rout); return; }
        if (ty->k == K::Ptr && v->k == N::Addr && v->c[0]->k == N::Var && v->c[0]->sym->global) { v->c[0]->sym->used = true; s->rel[(int)off] = v->c[0]->sym->label; return; }
        if (!isConst(v)) errAt(at, 31);
        v = coerce(v, ty, at);
        if (v->k == N::Real) {
            if (ty->size == 4) { float fl = (float)v->r; uint32_t b; memcpy(&b, &fl, 4); poke(s, off, b, 4); }
            else { i64 b; memcpy(&b, &v->r, 8); poke(s, off, b, 8); }
        }
        else if (v->k == N::Str) { poke(s, off, (i64)v->op.size(), 1); for (size_t k = 0; k < v->op.size(); k++) s->init[(size_t)off + 1 + k] = (uint8_t)v->op[k]; }
        else if (v->k == N::SetC) for (size_t k = 0; k < 32; k++) s->init[(size_t)off + k] = (uint8_t)v->op[k];
        else poke(s, off, v->i, ty->size);
    }
    Node* constExpr(Type* want = nullptr) { Tok a = tk(); Node* n = expr(want); if (!isConst(n)) errAt(a, 31); return n; }
    Node* constOrd() { Tok a = tk(); Node* n = ordLit(constExpr()); if (n->k != N::Int) errAt(a, 29); return n; }
    Node* ordLit(Node* n) const {                 // 'x' counts as a Char
        if (n->k == N::Str && n->op.size() == 1) return iconst((uint8_t)n->op[0], tChar);
        return n;
    }

    // -------------------------------------------------------------- types --
    Type* parseType() {
        qualify();
        Tok a = tk();
        accKey("packed");
        if (accOp("^")) {
            Tok t = tk();
            if (isKey("string")) { p++; Type* q = mkT(K::Ptr, 8); q->elem = tString; return q; }
            t = ident();
            Type* q = mkT(K::Ptr, 8);
            q->fwd = t.s; pendingPtr.push_back(q); return q;
        }
        if (accKey("string")) {
            if (!accOp("[")) return tString;
            Node* n = constExpr(); needOp("]");
            if (n->k != N::Int || n->i < 1 || n->i > 255) errAt(a, 25);
            return strT((int)n->i);
        }
        if (accKey("array")) {
            needOp("[");
            vector<Type*> ix;
            do { Tok q = tk(); Type* t = parseType(); if (!isOrd(t)) errAt(q, 29); ix.push_back(t); } while (accOp(","));
            needOp("]"); needKey("of", 54);
            Type* e = parseType();
            for (size_t i = ix.size(); i-- > 0;) {
                Type* t = mkT(K::Array, 0); t->index = ix[i]; t->elem = e;
                double n = (double)ix[i]->hi - (double)ix[i]->lo + 1;
                if (n * (double)e->size > 2147483647.0) errAt(a, 22);
                t->size = (ix[i]->hi - ix[i]->lo + 1) * e->size;
                e = t;
            }
            return e;
        }
        if (accKey("record")) {
            Type* r = mkT(K::Rec, 0);
            r->size = fieldList(r, 0);
            needKey("end", 37);
            return r;
        }
        if (accKey("set")) {
            needKey("of", 54);
            Tok q = tk(); Type* b = parseType();
            if (!isOrd(b)) errAt(q, 29);
            if (b->lo < 0 || b->hi > 255) errAt(q, 23);
            Type* t = mkT(K::Set, 32); t->elem = b; return t;
        }
        if (isKey("file")) err(999, "typed and untyped files; use Text");
        if (isKey("object")) err(21, "an object type must be given a name in a TYPE section");
        if (isKey("procedure") || isKey("function")) {
            bool fn = tk().s == "function"; p++;
            Type* t = mkT(K::Proc, 8);
            scopes.push_back(new Scope);
            t->params = paramList(nullptr);
            scopes.pop_back();
            if (fn) { needOp(":"); t->ret = retType(); }
            return t;
        }
        if (accOp("(")) {
            Type* t = mkT(K::Enum, 1);
            i64 n = 0;
            do {
                Tok x = ident();
                Sym* s = declare(x, S::Const, t); s->cval = iconst(n++, t);
            } while (accOp(","));
            needOp(")");
            t->hi = n - 1; if (n > 256) t->size = 2;
            return t;
        }
        if (tk().k == T::Ident) {
            Sym* s = find(tk().s);
            if (!s) err(3, tk().raw);
            if (s->k == S::Type) { p++; return s->type; }
        }
        // subrange
        Node* lo = ordLit(simple());
        if (!isConst(lo)) errAt(a, 12);
        needOp("..");
        Node* hi = ordLit(simple());
        if (lo->k != N::Int || hi->k != N::Int) errAt(a, 27);
        Type* h = root(lo->t);
        if (isInt(lo->t) && isInt(hi->t)) h = arith(lo->t, hi->t);
        else if (root(hi->t) != h) errAt(a, 26);
        if (lo->i > hi->i) errAt(a, 28);
        return ordSub(lo->i, hi->i, h);
    }
    i64 fieldList(Type* r, i64 off) {
        while (tk().k == T::Ident) {
            vector<Tok> ns{ ident() };
            while (accOp(",")) ns.push_back(ident());
            needOp(":");
            Type* t = parseType();
            for (Tok& n : ns) { addField(r, n, t, off); off += t->size; }
            if (!accOp(";")) return off;
        }
        if (accKey("case")) {
            if (pk().k == T::Op && pk().s == ":") {
                Tok n = ident(); p++;
                Type* t = parseType(); addField(r, n, t, off); off += t->size;
            }
            else parseType();
            needKey("of", 54);
            i64 mx = off;
            while (!isKey("end") && !isOp(")")) {
                do constOrd(); while (accOp(","));
                needOp(":"); needOp("(");
                i64 e = fieldList(r, off); if (e > mx) mx = e;
                needOp(")");
                if (!accOp(";")) break;
            }
            return mx;
        }
        return off;
    }
    void addField(Type* r, const Tok& n, Type* t, i64 off) {
        for (const Field& f : r->fields) if (f.name == n.s) errAt(n, 4, n.raw);
        if (off + t->size > 2147483647) errAt(n, 22);
        r->fields.push_back({ n.s, t, (int)off });
    }

    // ------------------------------------------------------------ objects --
    void objectType(const Tok& name) {
        Tok at = tk(); p++;
        if (cur->level != 0) errAt(at, 148);
        Type* t = mkT(K::Rec, 0); t->isObj = true; t->name = name.raw;
        if (accOp("(")) {
            Tok q = tk(); Type* b = typeName(); if (!b->isObj) errAt(q, 147);
            needOp(")");
            t->parent = b; t->fields = b->fields; t->size = b->size; t->vmt = b->vmt; t->vmtOff = b->vmtOff;
        }
        declare(name, S::Type, t);                  // methods may mention the type itself
        t->vmtLabel = "VMT_" + (prefix == "V_" ? string() : prefix.substr(2)) + name.raw;
        objTypes.push_back(t);
        const void* priv = nullptr; bool needVmt = false; static const int mainUnit = 0;
        while (!isKey("end")) {
            if (tk().k == T::Eof) err(10);
            if ((isId("private") || isId("public")) && !(pk().k == T::Op && (pk().s == ":" || pk().s == ","))) {
                priv = tk().s == "private" ? (curUnit ? (const void*)curUnit : nullptr) : nullptr; p++; continue;
            }
            if (isKey("procedure") || isKey("function") || isKey("constructor") || isKey("destructor")) { if (methodHead(t, priv)) needVmt = true; continue; }
            if (tk().k != T::Ident) err(37);
            vector<Tok> ns{ ident() };
            while (accOp(",")) ns.push_back(ident());
            needOp(":"); Type* ft = parseType();
            if (ft == t) errAt(ns[0], 21);
            for (Tok& n : ns) {
                if (visMethod(t, n.s)) errAt(n, 4, n.raw);
                i64 off = t->size; addField(t, n, ft, off); t->fields.back().priv = priv; t->size = off + ft->size;
            }
            if (!accOp(";") && !isKey("end")) needOp(";");
        }
        (void)mainUnit;
        p++;
        if (needVmt && t->vmtOff < 0) { t->vmtOff = (int)t->size; t->size += 8; }
    }
    bool methodHead(Type* t, const void* priv) {    // returns true if the object needs a VMT
        string kind = tk().s; p++;
        Tok n = ident();
        for (Method* x : t->methods) if (x->name == n.s) errAt(n, 4, n.raw);
        if (findField(t, n.s)) errAt(n, 4, n.raw);
        Method* inh = findMethod(t->parent, n.s);
        Method* m = new Method{ n.s, new Sym, t, -1, kind == "constructor", kind == "destructor", priv };
        Routine* r = new Routine; r->fileNo = curFile;
        m->sym->k = S::Rout; m->sym->name = n.raw; m->sym->rout = r;
        r->name = t->name + "." + n.raw; r->label = rprefix + t->name + "$" + n.raw;
        r->parent = cur; r->level = 1; r->sys = sys; r->at = n; r->fwd = true; r->obj = t; r->method = m;
        scopes.push_back(new Scope);
        vector<Sym*> ps = paramList(r);
        scopes.pop_back();
        if (kind == "function") { needOp(":"); r->ret = retType(); }
        needOp(";");
        if (m->ctor) r->ret = tBool;
        Sym* self = new Sym; self->name = "Self"; self->type = t; self->byRef = true; self->level = 1;
        r->params.push_back(self);
        if (m->ctor) { Sym* v = new Sym; v->name = "(vmt)"; v->type = tPointer; v->level = 1; r->params.push_back(v); }
        r->hidden = (int)r->params.size();
        r->params.insert(r->params.end(), ps.begin(), ps.end());
        bool virt = false;
        if (isId("virtual")) {
            if (m->ctor) err(151);
            p++; virt = true;
            if (!isOp(";")) constExpr();              // dynamic method index: treated as virtual
            needOp(";");
        }
        if (inh && inh->slot >= 0 && !m->ctor) {
            if (!virt) errAt(n, 149, n.raw);
            if (!sameHead(r, inh->sym->rout)) errAt(n, 131, n.raw);
            m->slot = inh->slot; t->vmt[(size_t)m->slot] = m;
        }
        else if (virt) { m->slot = (int)t->vmt.size(); t->vmt.push_back(m); }
        t->methods.push_back(m); routines.push_back(r);
        return virt || m->ctor || m->dtor;
    }
    static Type headOf(const Routine* r) {
        Type h; h.ret = r->ret; h.params.assign(r->params.begin() + r->hidden, r->params.end()); return h;
    }
    static bool sameHead(const Routine* a, const Routine* b) { Type x = headOf(a), y = headOf(b); return sameSig(&x, &y); }

    Routine* methodRout() const {                   // the method we are inside, if any
        for (Routine* r = cur; r; r = r->parent) if (r->obj) return r;
        return nullptr;
    }
    enum CtorVmt { KeepVmt, SetVmt };
    Node* methodCall(Node* self, Method* m, const Tok& id, bool direct, CtorVmt cv) {
        Routine* r = m->sym->rout;
        Node* n = nn(N::Call, r->ret, { self }); n->sym = m->sym; n->line = id.line; n->sw = id.sw;
        if (m->ctor) {
            Node* v = nn(cv == SetVmt ? N::VmtAddr : N::Nil, tPointer);
            if (cv == SetVmt) v->op = self->t->vmtLabel;
            n->c.push_back(v);
        }
        vector<Node*> a = args(vector<Sym*>(r->params.begin() + r->hidden, r->params.end()));
        n->c.insert(n->c.end(), a.begin(), a.end());
        if (m->slot >= 0 && !direct) { n->flag = true; n->i = 16 + 8 * m->slot; n->lo = self->t->vmtOff; n->chk = (id.sw & swR) != 0; }
        return n;
    }
    Node* inheritedCall() {                         // INHERITED Name(...)
        Tok a = tk(); p++;
        Routine* r = methodRout(); if (!r) errAt(a, 113);
        Tok id = ident(); Method* m = r->obj->parent ? visMethod(r->obj->parent, id.s) : nullptr;
        if (!m) errAt(id, 150, id.raw);
        return methodCall(varN(r->params[0]), m, id, true, KeepVmt);
    }
    Node* vmtField(Node* b) const {
        static Type* pi = nullptr; if (!pi) { pi = mkT(K::Ptr, 8); pi->elem = tInt64; }
        Node* n = nn(N::Field, pi, { b }); n->i = b->t->vmtOff; return n;
    }
    Node* localPtr(Type* elem) const {              // hidden pointer variable in this frame
        Sym* s = new Sym; s->k = S::Var; s->name = "(temp)"; s->type = mkT(K::Ptr, 8); s->type->elem = elem;
        s->level = cur->level; s->off = alloc(s->type, cur); return varN(s);
    }
    Node* newObj(Type* pt, bool more) {             // New(PType [, Init(...)]) after the first argument
        Node* n = nn(N::NewObj, pt); n->i = pt->elem->size;
        Node* v = localPtr(pt->elem); n->sym = v->sym;
        if (more) {
            Tok id = ident(); Method* m = pt->elem->isObj ? visMethod(pt->elem, id.s) : nullptr;
            if (!m || !m->ctor) errAt(id, 152);
            n->c.push_back(methodCall(nn(N::Deref, pt->elem, { v }), m, id, true, SetVmt));
        }
        return n;
    }

    // ----------------------------------------------- procedures, functions --
    Type* typeName() {
        qualify();
        Tok a = tk();
        if (accKey("string")) return tString;
        ident(); Sym* s = find(a.s);
        if (!s) errAt(a, 3, a.raw);
        if (s->k != S::Type) errAt(a, 12);
        return s->type;
    }
    Type* retType() {
        Tok a = tk(); Type* t = typeName();
        if (!isOrd(t) && !isReal(t) && t->k != K::Ptr && t->k != K::Str) errAt(a, 34);
        return t;
    }
    vector<Sym*> paramList(Routine* r) {
        vector<Sym*> v;
        if (!accOp("(")) return v;
        do {
            bool var = accKey("var"), con = !var && accKey("const");
            vector<Tok> ns{ ident() };
            while (accOp(",")) ns.push_back(ident());
            Type* t = tVoid;
            Tok a = tk();
            if (accOp(":")) { if (isKey("array")) err(999, "open array parameters"); t = typeName(); }
            else if (!var && !con) needOp(":");
            if (!var && hasFile(t)) errAt(a, 99);
            for (Tok& n : ns) {
                Sym* s = declare(n, S::Var, t);
                s->byRef = var || (con && (isMem(t) || t->k == K::Void)); s->readOnly = con;
                if (r) s->level = r->level;
                v.push_back(s);
            }
        } while (accOp(";"));
        needOp(")");
        return v;
    }
    void routineDecl() {
        string kind = tk().s; bool fn = kind == "function"; p++;
        Tok name = ident();
        Sym* s = findIn(scopes.back(), name.s);
        Routine* r; Type* obj = nullptr;
        bool second = s && s->k == S::Rout && s->rout->fwd && !s->rout->hasBody;
        if (isOp(".")) {                               // a method body: PROCEDURE TType.Name
            if (!s || s->k != S::Type || !s->type->isObj) errAt(name, 147, name.raw);
            p++; obj = s->type; name = ident(); Method* m = nullptr;
            for (Method* x : obj->methods) if (x->name == name.s) m = x;
            if (!m) errAt(name, 150, name.raw);
            r = m->sym->rout; second = true;
            if (r->hasBody) errAt(name, 4, name.raw);
            if (m->ctor != (kind == "constructor") || m->dtor != (kind == "destructor") || (!m->ctor && fn != (r->ret != nullptr))) errAt(name, 131, name.raw);
            Scope* os = new Scope; os->rec = obj; os->withBase = varN(r->params[0]); scopes.push_back(os);
        }
        else if (kind == "constructor" || kind == "destructor") errAt(name, 147);
        else if (second) r = s->rout;
        else {
            s = declare(name, S::Rout, nullptr);
            r = s->rout = new Routine; r->fileNo = curFile;
            r->name = name.raw; r->parent = cur; r->level = cur->level + 1; r->sys = sys; r->at = name;
            r->label = cur->level == 0 ? rprefix + name.raw : cur->label + "$" + name.raw;
            routines.push_back(r);
        }
        Scope* sc = new Scope; scopes.push_back(sc);
        if (second && !isOp("(") && !isOp(":")) {      // heading given by FORWARD
            for (size_t i = (size_t)r->hidden; i < r->params.size(); i++) sc->m[lower(r->params[i]->name)] = r->params[i];
        }
        else {
            Type tmp; tmp.params = paramList(r);
            if (fn) { needOp(":"); tmp.ret = retType(); }
            if (second) {
                Type old = headOf(r); if (obj && r->method->ctor) old.ret = nullptr;
                if (!sameSig(&old, &tmp)) errAt(name, 131, name.raw);
            }
            r->params.resize((size_t)r->hidden);
            r->params.insert(r->params.end(), tmp.params.begin(), tmp.params.end());
            if (!obj || !r->method->ctor) r->ret = tmp.ret;
        }
        if (obj) sc->m["self"] = r->params[0];
        needOp(";");
        if (r->level >= 2) r->locals = 8;              // room for the static link
        bool stop = false;
        for (;;) {
            if (isId("forward")) { p++; needOp(";"); r->fwd = true; stop = true; break; }
            if (isId("external")) {
                p++; r->lib = constExpr()->op;
                if (isId("name")) { p++; r->label = constExpr()->op; } else r->label = r->name;
                needOp(";"); r->external = true; stop = true; break;
            }
            if (isId("far") || isId("near") || isId("assembler")) { p++; needOp(";"); continue; }
            if (isId("interrupt") || isKey("inline")) err(999, "interrupt and inline routines");
            break;
        }
        if (!stop && inInterface) { r->fwd = true; stop = true; }
        if (!stop) {
            Routine* saved = cur; cur = r; int ld = loopDepth; loopDepth = 0;
            r->hasBody = true;
            int slot = r->ret && r->ret->k == K::Str ? 1 : 0;
            for (Sym* q : r->params) {
                q->off = 16 + 8 * slot++;
                if (!q->byRef && isMem(q->type)) q->off = alloc(q->type, r);
                r->vars.push_back(q);
            }
            if (r->ret) {
                Sym* q = new Sym; q->k = S::Var; q->name = r->name; q->type = r->ret; q->level = r->level;
                if (r->ret->k == K::Str) { q->byRef = true; q->off = 16; }
                else q->off = alloc(r->ret, r);
                r->result = q;
            }
            declarations();
            if (tk().k == T::Asm) r->body = asmStmt();
            else { if (!isKey("begin")) err(tk().k == T::Eof ? 10 : 36); r->body = compound(); }
            if (obj && r->method->ctor) {              // store the VMT pointer, assume success
                Node* self = varN(r->params[0]), * vm = varN(r->params[1]);
                Node* c = nn(N::Bin, tBool, { vm, nn(N::Nil, tPointer) }); c->op = "<>";
                r->body = nn(N::Block, nullptr, {
                    nn(N::If, nullptr, { c, nn(N::Assign, nullptr, { vmtField(self), vm }) }),
                    nn(N::Assign, nullptr, { varN(r->result), iconst(1, tBool) }), r->body });
            }
            checkLabels(sc);
            needOp(";");
            cur = saved; loopDepth = ld;
        }
        scopes.pop_back();
        if (obj) scopes.pop_back();
    }

    // -------------------------------------------------- type compatibility --
    Node* strVal(Node* n) const {                 // anything string-like -> string
        if (n->t->k == K::Str) return n;
        if (n->k == N::Int && n->t->k == K::Char) return sconst(string(1, (char)n->i));
        if (root(n->t)->k == K::Char) return nn(N::C2S, strT(1), { n });
        if (isCharArr(n->t)) { Node* a = nn(N::A2S, strT((int)(n->t->size > 255 ? 255 : n->t->size)), { n }); return a; }
        return nullptr;
    }
    static bool baseOK(Type* a, Type* b) { return root(a) == root(b) || (isInt(a) && isInt(b)); }
    static bool strLike(Type* t) { return t->k == K::Str || root(t)->k == K::Char || isCharArr(t); }
    Node* toReal(Node* n) const {
        if (isReal(n->t)) return n;
        if (n->k == N::Int) return rconst((double)n->i);
        return nn(N::I2R, tDouble, { n });
    }
    Node* coerce(Node* n, Type* t, const Tok& at) const {
        switch (t->k) {
        case K::Int: case K::Char: case K::Bool: case K::Enum: {
            if (t->k == K::Char) n = ordLit(n);
            if (!isOrd(n->t) || (isInt(t) ? !isInt(n->t) : root(n->t) != root(t))) errAt(at, 26);
            if (n->k == N::Int) { if (n->i < t->lo || n->i > t->hi) errAt(at, 76); return iconst(n->i, t); }
            if ((at.sw & swR) && (n->t->lo < t->lo || n->t->hi > t->hi)) {
                Node* r = nn(N::Range, t, { n }); r->lo = t->lo; r->hi = t->hi; r->line = at.line; return r;
            }
            return n;
        }
        case K::Real: if (!isInt(n->t) && !isReal(n->t)) errAt(at, 26); return toReal(n);
        case K::Str: { Node* s = strVal(n); if (!s) errAt(at, 26); return s; }
        case K::Ptr:
            if (n->k == N::Nil) return n;
            if (n->t->k != K::Ptr) errAt(at, 26);
            if (!t->elem || !n->t->elem || t == n->t || t->elem == n->t->elem || descends(n->t->elem, t->elem)) return n;
            errAt(at, 26);
        case K::Set:
            if (n->t->k != K::Set) errAt(at, 26);
            if (n->t->elem && !baseOK(n->t->elem, t->elem)) errAt(at, 26);
            return n;
        case K::Proc:
            if (n->k == N::Nil) return n;
            if (n->t->k != K::Proc || !sameSig(t, n->t)) errAt(at, 26);
            return n;
        case K::Array:
            if (isCharArr(t) && n->k == N::Str && (i64)n->op.size() == t->size) return n;
            if (t != n->t) errAt(at, 26);
            return n;
        case K::Rec: if (t != n->t && !(t->isObj && descends(n->t, t))) errAt(at, 26); return n;
        case K::Text: errAt(at, 99);
        default: errAt(at, 26);
        }
    }

    // ------------------------------------------------------- calls to SYS_ --
public:
    Node* sysCall(const string& name, vector<Node*> a) const {
        auto it = sysScope->m.find(lower(name));
        if (it == sysScope->m.end()) { std::cerr << "missing runtime routine " << name << "\n"; exit(3); }
        Node* n = nn(N::Call, it->second->rout->ret, std::move(a)); n->sym = it->second; return n;
    }
private:
    Node* addrOf(Node* n) const { return nn(N::Addr, tPointer, { n }); }
    Node* doCall(Node* call) const { return nn(N::Do, nullptr, { call }); }
    Node* assignTo(Node* l, Node* r, const Tok& at) const {     // l := r
        if (!isLV(l)) errAt(at, 20);
        if (readOnly(l)) errAt(at, 122);
        r = coerce(r, l->t, at);
        if (l->t->k == K::Str) {
            if (r->k == N::Str && r->op.empty()) {
                Node* z = nn(N::Recast, tByte, { l });
                return nn(N::Assign, nullptr, { z, iconst(0, tByte) });
            }
            return doCall(sysCall("_SAssign", { addrOf(l), addrOf(r), iconst(l->t->hi, tLong) }));
        }
        if (isCharArr(l->t) && r->k == N::Str) {
            Node* a = addrOf(r); a->i = 1;                      // skip the length byte
            return doCall(sysCall("_Move", { a, addrOf(l), iconst(l->t->size, tInt64) }));
        }
        return nn(N::Assign, nullptr, { l, r });
    }

    // -------------------------------------------------------- expressions --
    Node* expr(Type* want = nullptr) {
        qualify();
        // a bare routine name where a procedural value is wanted
        if (want && want->k == K::Proc && tk().k == T::Ident) {
            Sym* s = find(tk().s);
            if (s && s->k == S::Rout && !findWith(tk().s) && !(pk().k == T::Op && pk().s == "(")) { Node* n = procAddr(s); p++; return n; }
            if (!findWith(tk().s) && (!s || s->k != S::Var)) return expr();
            Tok a = tk(); Node* d = designator(true); if (!d->t) errAt(a, 42, "a procedure has no value"); return d;
        }
        Node* l = simple();
        while (tk().k == T::Op && (tk().s == "=" || tk().s == "<>" || tk().s == "<" || tk().s == ">" || tk().s == "<=" || tk().s == ">=")) {
            Tok o = toks[p++]; Node* r = simple(); l = compare(o, l, r);
        }
        if (isKey("in")) {
            Tok o = toks[p++]; Node* r = simple(); l = ordLit(l);
            if (!isOrd(l->t) || r->t->k != K::Set) errAt(o, 41);
            if (r->t->elem && root(l->t) != root(r->t->elem) && !(isInt(l->t) && isInt(r->t->elem))) errAt(o, 41);
            if (l->k == N::Int && r->k == N::SetC)
                return iconst(l->i >= 0 && l->i < 256 && ((uint8_t)r->op[(size_t)(l->i >> 3)] >> (l->i & 7) & 1), tBool);
            return nn(N::In, tBool, { l, r });
        }
        return l;
    }
    Node* procAddr(Sym* s) const {
        if (s->rout->level != 1) err(143);
        Type* t = mkT(K::Proc, 8); t->params = s->rout->params; t->ret = s->rout->ret;
        Node* n = nn(N::ProcAddr, t); n->sym = s; return n;
    }
    Node* compare(const Tok& o, Node* l, Node* r) const {
        string op = o.s;
        Node* n = nn(N::Bin, tBool, { l, r }); n->op = op;
        auto fold = [&](auto a, auto b) {
            bool v = op == "=" ? a == b : op == "<>" ? a != b : op == "<" ? a < b : op == ">" ? a > b : op == "<=" ? a <= b : a >= b;
            return iconst(v, tBool);
        };
        if ((isInt(l->t) || isReal(l->t)) && (isInt(r->t) || isReal(r->t))) {
            if (isReal(l->t) || isReal(r->t)) { n->c = { l = toReal(l), r = toReal(r) }; if (isConst(l) && isConst(r)) return fold(l->r, r->r); }
            else if (isConst(l) && isConst(r)) return fold(l->i, r->i);
            return n;
        }
        if (strLike(l->t) && strLike(r->t)) {
            Node* a = ordLit(l), * b = ordLit(r);
            if (root(a->t)->k == K::Char && root(b->t)->k == K::Char) { n->c = { a, b }; if (isConst(a) && isConst(b)) return fold(a->i, b->i); return n; }
            a = strVal(l); b = strVal(r);
            if (isConst(a) && isConst(b)) return fold(a->op, b->op);
            if (b->k == N::Str && b->op.empty() && (op == "=" || op == "<>") && isLV(a)) { n->c = { nn(N::Len, tByte, { a }), iconst(0, tByte) }; return n; }
            n->c = { sysCall("_SCmp", { addrOf(a), addrOf(b) }), iconst(0, tLong) };
            return n;
        }
        if (isOrd(l->t) && isOrd(r->t) && root(l->t) == root(r->t)) { if (isConst(l) && isConst(r)) return fold(l->i, r->i); return n; }
        if (l->t->k == K::Set && r->t->k == K::Set) {
            if (l->t->elem && r->t->elem && !baseOK(l->t->elem, r->t->elem)) errAt(o, 41);
            if (op == "<" || op == ">") errAt(o, 41);
            if (op == ">=") std::swap(l, r);
            Node* c = sysCall(op == "=" || op == "<>" ? "_SetEq" : "_SetLE", { addrOf(l), addrOf(r) });
            return op == "<>" ? notN(c) : c;
        }
        bool lp = l->t->k == K::Ptr || l->t->k == K::Proc, rp = r->t->k == K::Ptr || r->t->k == K::Proc;
        if (lp && rp && (op == "=" || op == "<>")) {
            if (l->t->elem && r->t->elem && !descends(l->t->elem, r->t->elem) && !descends(r->t->elem, l->t->elem)) errAt(o, 41);
            return n;
        }
        errAt(o, 41);
    }
    Node* notN(Node* n) const { if (n->k == N::Int) return iconst(!n->i, tBool); return nn(N::Not, tBool, { n }); }

    Node* arithN(const Tok& o, Node* l, Node* r) const {
        string op = o.s;
        if (l->t->k == K::Bool && r->t->k == K::Bool && (op == "and" || op == "or" || op == "xor")) {
            if (isConst(l) && isConst(r)) return iconst(op == "and" ? (l->i & r->i) : op == "or" ? (l->i | r->i) : (l->i ^ r->i), tBool);
            Node* n = nn(N::Bin, tBool, { l, r }); n->op = op; return n;
        }
        if (op == "+" && strLike(l->t) && strLike(r->t)) {
            Node* a = strVal(l), * b = strVal(r);
            if (a->k == N::Str && b->k == N::Str) { if (a->op.size() + b->op.size() > 255) errAt(o, 25); return sconst(a->op + b->op); }
            Node* n = nn(N::Concat, tString);
            for (Node* x : { a, b }) if (x->k == N::Concat) n->c.insert(n->c.end(), x->c.begin(), x->c.end()); else n->c.push_back(x);
            return n;
        }
        if (l->t->k == K::Set && r->t->k == K::Set && (op == "+" || op == "-" || op == "*")) {
            if (l->t->elem && r->t->elem && !baseOK(l->t->elem, r->t->elem)) errAt(o, 41);
            Type* t = l->t->elem ? l->t : r->t;
            if (isConst(l) && isConst(r)) {
                Node* n = nn(N::SetC, t); n->op = l->op;
                for (size_t k = 0; k < 32; k++) n->op[k] = (char)(op == "+" ? (l->op[k] | r->op[k]) : op == "*" ? (l->op[k] & r->op[k]) : (l->op[k] & ~r->op[k]));
                return n;
            }
            Node* n = nn(N::Bin, t, { l, r }); n->op = op; return n;
        }
        bool num2 = (isInt(l->t) || isReal(l->t)) && (isInt(r->t) || isReal(r->t));
        if (!num2) errAt(o, 41);
        bool intOnly = op == "div" || op == "mod" || op == "and" || op == "or" || op == "xor" || op == "shl" || op == "shr";
        if (op == "/" || isReal(l->t) || isReal(r->t)) {
            if (intOnly) errAt(o, 41);
            l = toReal(l); r = toReal(r);
            if (op == "/" && r->k == N::Real && r->r == 0) errAt(o, 62);
            if (isConst(l) && isConst(r)) return rconst(op == "+" ? l->r + r->r : op == "-" ? l->r - r->r : op == "*" ? l->r * r->r : l->r / r->r);
            Node* n = nn(N::Bin, tDouble, { l, r }); n->op = op; n->line = o.line; return n;
        }
        if ((op == "div" || op == "mod") && r->k == N::Int && r->i == 0) errAt(o, 62);
        if (isConst(l) && isConst(r)) {
            u64 a = (u64)l->i, b = (u64)r->i; i64 v;
            if (op == "+") v = (i64)(a + b); else if (op == "-") v = (i64)(a - b); else if (op == "*") v = (i64)(a * b);
            else if (op == "div") v = r->i == -1 ? (i64)(0 - a) : l->i / r->i;
            else if (op == "mod") v = r->i == -1 ? 0 : l->i % r->i;
            else if (op == "and") v = (i64)(a & b); else if (op == "or") v = (i64)(a | b); else if (op == "xor") v = (i64)(a ^ b);
            else if (op == "shl") v = b > 63 ? 0 : (i64)(a << b); else v = b > 63 ? 0 : (i64)(a >> b);
            return iconst(v);
        }
        Node* n = nn(N::Bin, arith(l->t, r->t), { l, r }); n->op = op; n->line = o.line; n->sw = o.sw; return n;
    }
    Node* simple() {
        Tok s = tk(); bool neg = false, sign = false;
        if (isOp("+") || isOp("-")) { neg = tk().s == "-"; sign = true; p++; }
        Node* l = term();
        if (sign) {
            if (!isInt(l->t) && !isReal(l->t)) errAt(s, 79);
            if (neg) l = negate(l);
        }
        while (isOp("+") || isOp("-") || isKey("or") || isKey("xor")) { Tok o = toks[p++]; l = arithN(o, l, term()); }
        return l;
    }
    Node* negate(Node* l) const {
        if (l->k == N::Int) return iconst(-l->i);
        if (l->k == N::Real) return rconst(-l->r);
        return nn(N::Neg, isReal(l->t) ? tDouble : l->t->lo >= 0 && l->t->hi > 32767 && l->t->hi <= 65535 ? tLong : arith(l->t, l->t), { l });
    }
    Node* term() {
        Node* l = factor();
        while (isOp("*") || isOp("/") || isKey("div") || isKey("mod") || isKey("and") || isKey("shl") || isKey("shr")) {
            Tok o = toks[p++]; l = arithN(o, l, factor());
        }
        return l;
    }
    Node* factor() {
        qualify();
        Tok a = tk();
        if (isKey("inherited")) { Node* n = inheritedCall(); if (!n->t) errAt(a, 42); return postfix(n, false); }
        if (a.k == T::Int) { p++; return iconst(a.i); }
        if (a.k == T::Real) { p++; return rconst(a.r); }
        if (a.k == T::Str) { p++; if (a.s.size() == 1) return iconst((uint8_t)a.s[0], tChar); return sconst(a.s); }
        if (accOp("(")) { Node* n = expr(); needOp(")"); return n; }
        if (isOp("-") || isOp("+")) { p++; Node* n = factor(); if (!isInt(n->t) && !isReal(n->t)) errAt(a, 79); return a.s == "-" ? negate(n) : n; }
        if (accKey("not")) {
            Node* n = factor();
            if (n->t->k == K::Bool) return notN(n);
            if (!isInt(n->t)) errAt(a, 41);
            if (n->k == N::Int) return iconst(~n->i);
            return nn(N::Not, root(n->t), { n });
        }
        if (accKey("nil")) return nn(N::Nil, tPointer);
        if (accOp("@")) {
            qualify();
            if (tk().k == T::Ident && pk().k == T::Op && pk().s == "." && pk(2).k == T::Ident && !findWith(tk().s)) {
                Sym* ot = find(tk().s);                 // @TType.Method
                Method* m = ot && ot->k == S::Type && ot->type->isObj ? visMethod(ot->type, pk(2).s) : nullptr;
                if (m) { p += 3; Node* n = nn(N::ProcAddr, tPointer); n->sym = m->sym; return n; }
            }
            Sym* s = tk().k == T::Ident ? find(tk().s) : nullptr;
            if (s && s->k == S::Rout && !findWith(tk().s)) { Node* n = procAddr(s); p++; n->t = tPointer; return n; }
            bool twice = accOp("@");                       // @@ProcVar: address of the variable itself
            Node* d = designator(true);
            if (!d->t || !isLV(d)) errAt(a, 122);
            if (d->t->k == K::Proc && !twice) return nn(N::Conv, tPointer, { d });
            return addrOf(d);
        }
        if (accOp("[")) return setCons(a);
        if (a.k == T::Ident || isKey("string")) { Node* n = designator(false); if (!n->t) errAt(a, 42, "a procedure has no value"); return n; }
        if (a.k == T::Eof) err(10);
        err(42);
    }
    Node* setCons(const Tok& a) {
        Node* n = nn(N::SetCons, nullptr); Type* b = nullptr; bool allC = true;
        string bits(32, '\0');
        if (!isOp("]")) do {
            Tok q = tk();
            Node* x = ordLit(expr()), * y = nullptr;
            if (accOp("..")) y = ordLit(expr());
            for (Node* z : { x, y }) if (z) {
                if (!isOrd(z->t)) errAt(q, 39);
                if (b && root(z->t) != b && !(isInt(z->t) && isInt(b))) errAt(q, 26);
                if (!b) b = isInt(z->t) ? tByte : root(z->t);
                if (z->k == N::Int && (z->i < 0 || z->i > 255)) errAt(q, 76);
                if (z->k != N::Int) allC = false;
            }
            if (allC) for (i64 v = x->i; v <= (y ? y->i : x->i); v++) bits[(size_t)(v >> 3)] = (char)((uint8_t)bits[(size_t)(v >> 3)] | (1 << (v & 7)));
            n->c.push_back(x); n->c.push_back(y);
        } while (accOp(","));
        needOp("]");
        (void)a;
        Type* t = mkT(K::Set, 32); t->elem = b; n->t = t;
        if (allC) { Node* c = nn(N::SetC, t); c->op = bits; return c; }
        return n;
    }

    // ---- variables, calls and the things that can follow them
    Node* designator(bool noCall) {
        qualify();
        Tok a = tk();
        if (isKey("string")) {
            p++; needOp("("); Node* e = expr(); needOp(")");
            return postfix(castTo(tString, e, a), noCall);
        }
        Tok id = ident();
        Member w = member(id.s);
        if (w.f) return postfix(fieldOf(w.base, *w.f), noCall);
        if (w.m) { Node* n = methodCall(w.base, w.m, id, false, selfBase(w.base) ? KeepVmt : SetVmt); return n->t ? postfix(n, noCall) : n; }
        Sym* s = find(id.s);
        if (!s) errAt(id, 3, id.raw);
        switch (s->k) {
        case S::Const: {
            Node* n = new Node(*s->cval); n->line = a.line; n->f = a.f;
            if (isOp("[") && n->k == N::Str) return postfix(n, noCall);
            return n;
        }
        case S::Type: {
            if (s->type->isObj && isOp(".")) {          // TBase.Method: a direct call on Self
                Routine* r = methodRout(); p++; Tok q = ident(); Method* m = visMethod(s->type, q.s);
                if (!m) errAt(q, 150, q.raw);
                if (!r || !descends(r->obj, s->type)) errAt(id, 122);
                Node* n = methodCall(varN(r->params[0]), m, q, true, KeepVmt); return n->t ? postfix(n, noCall) : n;
            }
            needOp("("); Node* e = expr(s->type->k == K::Proc ? s->type : nullptr); needOp(")");
            return postfix(castTo(s->type, e, a), noCall);
        }
        case S::Var: return postfix(varN(s), noCall);
        case S::Rout: {
            if (!s->rout->ret) errAt(id, 42, id.raw + " is a procedure");
            return postfix(callR(s, id), noCall);
        }
        case S::Builtin: return postfix(builtinFn(id), noCall);
        default: errAt(id, 42);
        }
    }
    static bool selfBase(const Node* b) { return b->k == N::Var && b->sym->name == "Self" && b->sym->byRef; }
    Node* castTo(Type* t, Node* e, const Tok& at) const {
        e = ordLit(e);
        if (isLV(e) && (e->t->k == K::Void || e->t->size == t->size) && !(isOrd(t) && isOrd(e->t))) return nn(N::Recast, t, { e });
        if (t->k == K::Str && e->t->k == K::Str) return e;
        bool a = isOrd(t) || t->k == K::Ptr, b = isOrd(e->t) || e->t->k == K::Ptr;
        if (!a || !b) errAt(at, 26);
        if (e->k == N::Int) { if (isOrd(t)) return iconst(wrapTo(e->i, t), t); }
        return nn(N::Conv, t, { e });
    }
    Node* callR(Sym* s, const Tok& id) {
        Node* n = nn(N::Call, s->rout->ret, {}); n->sym = s; n->line = id.line;
        n->c = args(s->rout->params); return n;
    }
    vector<Node*> args(const vector<Sym*>& ps) {
        vector<Node*> v;
        if (ps.empty()) { if (isOp("(") && pk().k == T::Op && pk().s == ")") p += 2; return v; }
        needOp("(");
        for (size_t i = 0; i < ps.size(); i++) {
            if (i) needOp(",");
            Tok a = tk(); Sym* q = ps[i];
            if (q->byRef && !q->readOnly) {
                Node* e = tk().k == T::Ident ? designator(true) : nullptr;
                if (!e || !isLV(e) || readOnly(e)) errAt(a, 20);
                bool ok = q->type->k == K::Void || sameT(q->type, e->t) ||
                    (q->type->k == K::Str && e->t->k == K::Str && !(a.sw & swV)) ||
                    (q->type->isObj && descends(e->t, q->type));
                if (!ok) errAt(a, 26);
                v.push_back(e);
            }
            else if (q->type->k == K::Void) {              // untyped CONST parameter
                Node* e = expr(); if (!isLV(e) && !isMem(e->t)) errAt(a, 20); v.push_back(e);
            }
            else v.push_back(coerce(expr(q->type), q->type, a));
        }
        needOp(")");
        return v;
    }
    Node* postfix(Node* n, bool noCall) {
        for (;;) {
            Tok a = tk();
            if (n->t && n->t->k == K::Proc && (isOp("(") || (!noCall && !isOp(":=") && !isOp("^")))) {
                if (!isOp("(") && !n->t->ret) return n;
                Node* c = nn(N::CallPtr, n->t->ret, { n });
                vector<Node*> v = args(n->t->params); c->c.insert(c->c.end(), v.begin(), v.end());
                c->sym = new Sym; c->sym->type = n->t;
                n = c; if (!n->t) return n; continue;
            }
            if (accOp("[")) {
                do {
                    Tok q = tk(); Node* ix = ordLit(expr());
                    i64 lo, hi, sz; Type* et; Type* it;
                    if (n->t->k == K::Array) { lo = n->t->index->lo; hi = n->t->index->hi; et = n->t->elem; it = n->t->index; }
                    else if (n->t->k == K::Str) { lo = 0; hi = n->t->hi; et = tChar; it = tInteger; }
                    else errAt(a, 26);
                    if (!isOrd(ix->t) || (isInt(it) ? !isInt(ix->t) : root(it) != root(ix->t))) errAt(q, 26);
                    sz = et->size;
                    if (ix->k == N::Int && (ix->i < lo || ix->i > hi)) errAt(q, 76);
                    Node* x = nn(N::Index, et, { n, ix }); x->lo = lo; x->hi = hi; x->i = sz; x->line = q.line;
                    x->chk = (q.sw & swR) && ix->k != N::Int && (ix->t->lo < lo || ix->t->hi > hi);
                    n = x;
                } while (accOp(","));
                needOp("]"); continue;
            }
            if (isOp(".") ) {
                if (n->t->k != K::Rec) { if (pk().k == T::Ident) err(122); return n; }
                p++;
                Tok f = ident();
                if (const Field* x = findField(n->t, f.s)) { n = fieldOf(n, *x); continue; }
                Method* m = visMethod(n->t, f.s);
                if (!m) errAt(f, 44, f.raw);
                if (!isLV(n)) errAt(f, 122);
                n = methodCall(n, m, f, false, selfBase(n) ? KeepVmt : SetVmt);
                if (!n->t) return n;
                continue;
            }
            if (isOp("^")) {
                if (n->t->k != K::Ptr) err(65);
                if (!n->t->elem && !n->t->fwd.empty()) resolvePtrs();
                if (!n->t->elem) err(65, "untyped Pointer; use a typecast");
                p++; n = nn(N::Deref, n->t->elem, { n }); continue;
            }
            return n;
        }
    }

public:
    static bool exactType(const Node* n) {       // the run-time type is surely the declared type
        if (n->k == N::Var) return !n->sym->byRef;
        return n->k == N::Field || n->k == N::Index;
    }
private:
    // --------------------------------------------------- built-in functions --
    Node* numArg(const Tok& at) { Node* n = expr(); if (!isInt(n->t) && !isReal(n->t)) errAt(at, 79); return n; }
    Node* intArg() { Tok a = tk(); Node* n = expr(); if (!isInt(n->t)) errAt(a, 38); return n; }
    Node* varArg(bool rw = true) {
        Tok a = tk(); Node* n = tk().k == T::Ident ? designator(true) : nullptr;
        if (!n || !isLV(n) || (rw && readOnly(n))) errAt(a, 20);
        return n;
    }
    Node* fileArg() { Tok a = tk(); Node* n = varArg(); if (n->t->k != K::Text) errAt(a, 77); return n; }
    Node* stdFile(const char* n) const { return varN(sysScope->m.at(n)); }

    static string bare(const string& s) { size_t d = s.find('.'); return d == string::npos ? s : s.substr(d + 1); }
    Node* builtinFn(const Tok& id) {
        const string f = bare(id.s); Node* n = nullptr;
        if (f == "eof" || f == "eoln" || f == "seekeof" || f == "seekeoln") {
            Node* file = nullptr;
            if (accOp("(")) { file = fileArg(); needOp(")"); } else file = stdFile("input");
            return sysCall(f + "_", { file });
        }
        if (f == "random") {
            if (!accOp("(")) return sysCall("_RandR", {});
            n = intArg(); needOp(")"); return sysCall("_RandI", { n });
        }
        needOp("(");
        Tok a = tk();
        if (f == "new") {
            Type* t = typeName(); if (t->k != K::Ptr || !t->elem) errAt(a, 65);
            n = newObj(t, accOp(",")); needOp(")"); return n;
        }
        if (f == "typeof") {
            qualify(); Sym* s = tk().k == T::Ident && !findWith(tk().s) ? find(tk().s) : nullptr;
            Type* t; n = nullptr;
            if (s && s->k == S::Type) { t = s->type; p++; } else { n = varArg(false); t = n->t; }
            if (!t->isObj || t->vmtOff < 0) errAt(a, 147);
            needOp(")");
            if (n) return nn(N::Recast, tPointer, { vmtField(n) });
            n = nn(N::VmtAddr, tPointer); n->op = t->vmtLabel; return n;
        }
        if (f == "sizeof" || f == "high" || f == "low") {
            Type* t = nullptr; qualify();
            if (isKey("string")) { p++; t = tString; }
            else if (tk().k == T::Ident) { Sym* s = find(tk().s); if (s && s->k == S::Type && !(pk().k == T::Op && pk().s == "(")) { t = s->type; p++; } }
            if (!t) {
                Node* v = varArg(false); t = v->t;
                if (f == "sizeof" && t->isObj && t->vmtOff >= 0 && !exactType(v)) { needOp(")"); return nn(N::Deref, tInt64, { vmtField(v) }); }
            }
            needOp(")");
            if (f == "sizeof") return iconst(t->size);
            if (t->k == K::Array) t = t->index;
            if (t->k == K::Str) return iconst(f == "high" ? t->hi : 0);
            if (!isOrd(t)) errAt(a, 29);
            return iconst(f == "high" ? t->hi : t->lo, isInt(t) ? nullptr : root(t));
        }
        if (f == "abs" || f == "sqr") {
            n = numArg(a); needOp(")");
            if (isReal(n->t)) { if (n->k == N::Real) return rconst(f == "abs" ? std::fabs(n->r) : n->r * n->r); return nn(f == "abs" ? N::Abs : N::Sqr, tDouble, { n }); }
            if (n->k == N::Int) return iconst(f == "abs" ? (n->i < 0 ? -n->i : n->i) : n->i * n->i);
            return nn(f == "abs" ? N::Abs : N::Sqr, arith(n->t, n->t), { n });
        }
        if (f == "trunc" || f == "round" || f == "_trunc64") {
            n = numArg(a); needOp(")");
            if (n->k == N::Real && std::fabs(n->r) < 2147483647.0) return iconst(f == "round" ? (i64)std::round(n->r) : (i64)n->r);
            n = toReal(n);
            return f == "_trunc64" ? nn(N::Trunc64, tInt64, { n }) : sysCall(f == "trunc" ? "_Trunc" : "_Round", { n });
        }
        if (f == "ord") {
            n = ordLit(expr()); needOp(")");
            if (n->t->k == K::Ptr) return nn(N::Conv, tInt64, { n });
            if (!isOrd(n->t)) errAt(a, 39);
            if (n->k == N::Int) return iconst(n->i);
            if (isInt(n->t)) return n;
            return nn(N::Conv, ordSub(n->t->lo, n->t->hi, tInteger), { n });
        }
        if (f == "chr") {
            n = intArg(); needOp(")");
            if (n->k == N::Int) { if (n->i < 0 || n->i > 255) errAt(a, 76); return iconst(n->i, tChar); }
            return nn(N::Conv, tChar, { n });
        }
        if (f == "succ" || f == "pred") {
            n = ordLit(expr()); needOp(")");
            if (!isOrd(n->t)) errAt(a, 39);
            i64 d = f == "succ" ? 1 : -1;
            if (n->k == N::Int) return iconst(n->i + d, isInt(n->t) ? nullptr : n->t);
            Node* b = nn(N::Bin, isInt(n->t) ? arith(n->t, n->t) : root(n->t), { n, iconst(1) }); b->op = d > 0 ? "+" : "-"; return b;
        }
        if (f == "odd") { n = intArg(); needOp(")"); if (n->k == N::Int) return iconst(n->i & 1, tBool); return nn(N::Odd, tBool, { n }); }
        if (f == "hi" || f == "lo" || f == "swap") {
            n = intArg(); needOp(")");
            return nn(f == "hi" ? N::Hi : f == "lo" ? N::Lo : N::Swap, f == "swap" ? (n->t->lo >= 0 ? tWord : tInteger) : tByte, { n });
        }
        if (f == "length") {
            n = strVal(expr()); needOp(")"); if (!n) errAt(a, 26);
            if (n->k == N::Str) return iconst((i64)n->op.size());
            return nn(N::Len, tByte, { n });
        }
        if (f == "concat") {
            n = expr(); if (!strLike(n->t)) errAt(a, 26);
            while (isOp(",")) { Tok o = toks[p++]; o.s = "+"; n = arithN(o, n, expr()); }
            needOp(")"); return n;
        }
        if (f == "addr") { n = addrOf(varArg(false)); needOp(")"); return n; }
        if (f == "assigned") {
            n = designator(true); needOp(")");
            if (!n->t) errAt(a, 65);
            if (n->t->k != K::Ptr && n->t->k != K::Proc) errAt(a, 65);
            Node* b = nn(N::Bin, tBool, { n, nn(N::Nil, tPointer) }); b->op = "<>"; return b;
        }
        errAt(id, 42, id.raw + " is a procedure");
    }

    // ---------------------------------------------------------- statements --
    Node* ioEnd(Node* b, const Tok& at) const {
        if (!sys && (at.sw & swI)) b->c.push_back(doCall(sysCall("_IOChk", { iconst(at.line + curFile * 1048576, tLong) })));
        return b;
    }
    Node* writeStmt(const Tok& id) {
        bool ln = id.s == "writeln";
        Node* b = nn(N::Block), * file = stdFile("output");
        if (accOp("(")) {
            bool first = true;
            do {
                Tok a = tk(); Node* e = expr();
                if (first && e->t->k == K::Text) { file = e; first = false; continue; }
                first = false;
                Node* w = nullptr, * d = nullptr;
                if (accOp(":")) { w = intArg(); if (accOp(":")) { Tok q = tk(); d = intArg(); if (!isReal(e->t)) errAt(q, 26); } }
                b->c.push_back(doCall(fmtOut(file, e, w, d, a)));
            } while (accOp(","));
            needOp(")");
        }
        if (ln) b->c.push_back(doCall(sysCall("_WLn", { file })));
        b->c.push_back(doCall(sysCall("_WEnd", { file })));
        return ioEnd(b, id);
    }
    Node* fmtOut(Node* file, Node* e, Node* w, Node* d, const Tok& a) const {
        if (!w) w = iconst(isReal(e->t) ? 17 : 0, tLong);
        if (isInt(e->t)) return sysCall("_WInt", { file, e, w });
        if (isReal(e->t)) return sysCall("_WReal", { file, e, w, d ? d : iconst(-1, tLong) });
        if (e->t->k == K::Bool) return sysCall("_WBool", { file, e, w });
        if (root(e->t)->k == K::Char) return sysCall("_WChar", { file, e, w });
        if (Node* s = strVal(e)) return sysCall("_WStr", { file, s, w });
        errAt(a, 64);
    }
    Node* readStmt(const Tok& id) {
        Node* b = nn(N::Block), * file = stdFile("input");
        if (accOp("(")) {
            bool first = true;
            do {
                Tok a = tk(); Node* v = varArg();
                if (first && v->t->k == K::Text) { file = v; first = false; continue; }
                first = false;
                Node* r;
                if (isInt(v->t)) r = nn(N::Conv, v->t, { sysCall("_RInt", { file, iconst(v->t->lo, tInt64), iconst(v->t->hi, tInt64) }) });
                else if (isReal(v->t)) r = sysCall("_RReal", { file });
                else if (root(v->t)->k == K::Char) r = sysCall("_RChar", { file });
                else if (v->t->k == K::Str) r = sysCall("_RStr", { file, iconst(v->t->hi, tLong) });
                else errAt(a, 64);
                b->c.push_back(assignTo(v, r, a));
            } while (accOp(","));
            needOp(")");
        }
        if (id.s == "readln") b->c.push_back(doCall(sysCall("_RLn", { file })));
        return ioEnd(b, id);
    }
    Node* builtinProc(const Tok& id0) {
        Tok id = id0; id.s = bare(id.s);
        const string& f = id.s;
        if (f == "fail") {
            Routine* q = cur; while (q && !q->obj) q = q->parent;
            if (!q || q != cur || !q->method->ctor) errAt(id, 154);
            return nn(N::Block, nullptr, { nn(N::Assign, nullptr, { varN(q->result), iconst(0, tBool) }), nn(N::Exit) });
        }
        if (f == "write" || f == "writeln") return writeStmt(id);
        if (f == "read" || f == "readln") return readStmt(id);
        if (f == "exit") return nn(N::Exit);
        if (f == "break" || f == "continue") { if (!loopDepth) errAt(id, 113, id.raw + " outside a loop"); return nn(f == "break" ? N::Break : N::Continue); }
        if (f == "halt") {
            Node* n = iconst(0, tLong);
            if (accOp("(")) { n = intArg(); needOp(")"); }
            return doCall(sysCall("Halt_", { n }));
        }
        needOp("(");
        Tok a = tk(); Node* r = nullptr;
        if (f == "inc" || f == "dec") {
            Node* v = varArg();
            if (!isOrd(v->t)) errAt(a, 104 - 6);
            Node* by = iconst(1); if (accOp(",")) by = intArg();
            r = nn(N::Inc, nullptr, { v, by }); r->op = f;
        }
        else if (f == "new" || f == "dispose" || f == "getmem" || f == "freemem") {
            Node* v = varArg(f[0] == 'n' || f[0] == 'g');
            if (v->t->k != K::Ptr) errAt(a, 65);
            Node* n = nullptr;
            if (f == "getmem" || f == "freemem") { if (f == "getmem" || isOp(",")) { needOp(","); n = intArg(); } }
            else if (!v->t->elem) errAt(a, 65);
            else if (isOp(",")) {                       // New(P, Init(...)), Dispose(P, Done)
                p++;
                if (f == "new") r = nn(N::Assign, nullptr, { v, newObj(v->t, true) });
                else {
                    Node* q = localPtr(v->t->elem);
                    Tok m = ident(); Method* d = v->t->elem->isObj ? visMethod(v->t->elem, m.s) : nullptr;
                    if (!d || !d->dtor) errAt(m, 153);
                    r = nn(N::Block, nullptr, { nn(N::Assign, nullptr, { q, v }) });
                    r->c.push_back(doCall(methodCall(nn(N::Deref, v->t->elem, { q }), d, m, false, KeepVmt)));
                    r->c.push_back(doCall(sysCall("_FreeMem", { q })));
                }
                needOp(")"); return r;
            }
            if (f == "new") n = iconst(v->t->elem->size, tInt64);
            if (f == "new" || f == "getmem") r = nn(N::Assign, nullptr, { v, sysCall("_GetMem", { n }) });
            else r = doCall(sysCall("_FreeMem", { v }));
        }
        else if (f == "fillchar") {
            Node* v = varArg(); needOp(","); Node* n = intArg(); needOp(",");
            Tok q = tk(); Node* c = ordLit(expr()); if (!isOrd(c->t)) errAt(q, 39);
            r = doCall(sysCall("_Fill", { addrOf(v), n, c }));
        }
        else if (f == "include" || f == "exclude") {
            Node* v = varArg(); if (v->t->k != K::Set) errAt(a, 26);
            needOp(","); Tok q = tk(); Node* e = coerce(ordLit(expr()), v->t->elem, q);
            r = nn(N::SetBit, nullptr, { v, e }); r->op = f;
        }
        else if (f == "insert") {
            Node* s = strVal(expr()); if (!s) errAt(a, 26);
            needOp(","); Tok q = tk(); Node* v = varArg(); if (v->t->k != K::Str) errAt(q, 66);
            needOp(","); Node* i = intArg();
            r = doCall(sysCall("_Insert", { s, v, i, iconst(v->t->hi, tLong) }));
        }
        else if (f == "str") {
            Node* e = numArg(a), * w = nullptr, * d = nullptr;
            if (accOp(":")) { w = intArg(); if (accOp(":")) d = intArg(); }
            if (!w) w = iconst(isReal(e->t) ? 17 : 0, tLong);
            needOp(","); Tok q = tk(); Node* v = varArg(); if (v->t->k != K::Str) errAt(q, 66);
            Node* s = isReal(e->t) ? sysCall("_FmtReal", { e, w, d ? d : iconst(-1, tLong) }) : sysCall("_FmtInt", { e });
            if (w->k != N::Int || w->i != 0) s = sysCall("_Pad", { s, w });
            r = assignTo(v, s, q);
        }
        else if (f == "val") {
            Node* s = strVal(expr()); if (!s) errAt(a, 26);
            needOp(","); Tok q = tk(); Node* v = varArg(); needOp(","); Tok q2 = tk(); Node* c = varArg();
            if (!isInt(c->t)) errAt(q2, 98);
            Node* x;
            if (isInt(v->t)) x = nn(N::Conv, v->t, { sysCall("_ValInt", { s, iconst(v->t->lo, tInt64), iconst(v->t->hi, tInt64) }) });
            else if (isReal(v->t)) x = sysCall("_ValReal", { s });
            else errAt(q, 103);
            r = nn(N::Block, nullptr, { assignTo(v, x, q), nn(N::Assign, nullptr, { c, varN(sysScope->m.at("_valcode")) }) });
        }
        else errAt(id, 113, id.raw + " is a function");
        needOp(")");
        return r;
    }
    Node* asmStmt() {
        Node* n = nn(N::Asm); n->op = tk().s; p++;
        // resolve names now, while the scopes are known
        static const std::set<string> regs = { "al","ah","ax","eax","rax","bl","bh","bx","ebx","rbx","cl","ch","cx","ecx","rcx","dl","dh","dx","edx","rdx",
            "si","esi","rsi","sil","di","edi","rdi","dil","bp","ebp","rbp","sp","esp","rsp","st","ptr","byte","word","dword","qword","offset","cs","ds","es","ss","fs","gs" };
        static int serial = 0; serial++;
        string out; std::istringstream is(n->op); string line;
        while (std::getline(is, line, '\n')) {
            std::istringstream ls(line); string part;
            while (std::getline(ls, part, ';')) {
                size_t b = part.find_first_not_of(" \t\r"); if (b == string::npos) continue;
                part = part.substr(b, part.find_last_not_of(" \t\r") - b + 1);
                string o; bool first = true; int br = 0;
                for (size_t i = 0; i < part.size();) {
                    unsigned char c = (unsigned char)part[i];
                    if (c == '$' && i + 1 < part.size() && isxdigit((unsigned char)part[i + 1])) {
                        size_t j = i + 1; while (j < part.size() && isxdigit((unsigned char)part[j])) j++;
                        o += "0" + part.substr(i + 1, j - i - 1) + "h"; i = j; continue;
                    }
                    if (c == '\'' || c == '"') { size_t j = part.find((char)c, i + 1); if (j == string::npos) j = part.size() - 1; o += part.substr(i, j - i + 1); i = j + 1; continue; }
                    if (!isalnum(c) && c != '_' && c != '@') { br += c == '[' ? 1 : c == ']' ? -1 : 0; o += (char)c; i++; continue; }
                    size_t j = i; while (j < part.size() && (isalnum((unsigned char)part[j]) || part[j] == '_' || part[j] == '@')) j++;
                    string w = part.substr(i, j - i), lw = lower(w); i = j;
                    if (lw == "@result") { if (!cur->result) err(3, w); o += asmVar(cur->result); }
                    else if (w[0] == '@') {
                        size_t q = w.find_first_not_of('@');
                        o += "LA" + num(serial) + "_" + (q == string::npos ? string("x") : w.substr(q));
                    }
                    else if (first || isdigit((unsigned char)w[0]) || regs.count(lw)) o += w;
                    else {
                        Sym* s = find(lw);
                        if (s && s->k == S::Var) {
                            string v = asmVar(s);
                            size_t nx = part.find_first_not_of(" \t", i);
                            if (br > 0 && !o.empty() && o.back() == '[' && nx != string::npos && part[nx] == ']') { o.pop_back(); o += v; i = nx + 1; br--; }   // [x] is x
                            else if (br > 0) { size_t q = v.find("PTR "); if (q != string::npos) v = v.substr(q + 4); if (v[0] == '[') v = v.substr(1, v.size() - 2); o += v; }
                            else o += v;
                        }
                        else if (s && s->k == S::Const && s->cval->k == N::Int) o += num(s->cval->i);
                        else o += w;
                    }
                    first = false;
                }
                bool lab = part[0] == '@' && part.find(':') != string::npos;
                if (lab && o.find(':') + 1 < o.size()) { size_t q = o.find(':'); out += o.substr(0, q + 1) + "\n    " + o.substr(q + 1) + "\n"; }
                else out += (lab ? "" : "    ") + o + "\n";
            }
        }
        n->op = out; return n;
    }
    string asmVar(Sym* s) const {
        if (!s->global && s->level != cur->level) err(122, s->name);
        i64 z = s->byRef ? 8 : s->type->size;
        string w = z == 1 ? "BYTE PTR " : z == 2 ? "WORD PTR " : z == 4 ? "DWORD PTR " : z == 8 ? "QWORD PTR " : "";
        if (s->global) { s->used = true; return w + s->label; }
        return w + "[rbp" + (s->off < 0 ? "" : "+") + num(s->off) + "]";
    }
    Node* compound() {
        needKey("begin", 36);
        Node* b = nn(N::Block);
        stmtList(b, "end");
        needKey("end", 37);
        return b;
    }
    void stmtList(Node* b, const char* stop) {
        for (;;) {
            while (accOp(";")) {}
            if (isKey(stop)) return;
            b->c.push_back(statement());
            if (isKey(stop)) return;
            needOp(";");
        }
    }
    Node* body() { loopDepth++; Node* n = statement(); loopDepth--; return n; }
    Node* boolExpr() { Tok a = tk(); Node* n = expr(); if (n->t->k != K::Bool) errAt(a, 40); return n; }

    Node* statement() {
        Tok a = tk();
        // label:
        if ((a.k == T::Int || a.k == T::Ident) && pk().k == T::Op && pk().s == ":") {
            Sym* s = find(a.k == T::Int ? num(a.i) : a.s);
            if (!s || s->k != S::Label) err(3, a.raw);
            if (s->owner != cur) err(80);
            if (s->defined) err(81);
            s->defined = true; if (s->label.empty()) newLabel(s);
            p += 2;
            Node* l = nn(N::Label); l->sym = s;
            if (isOp(";") || isKey("end") || isKey("until")) return l;
            return nn(N::Block, nullptr, { l, statement() });
        }
        Node* n = statement2();
        n->line = a.line; n->f = a.f; n->sw = a.sw;
        return n;
    }
    void newLabel(Sym* s) { static int k = 0; s->label = "LU" + num(++k) + "_" + s->name; }

    Node* statement2() {
        Tok a = tk();
        if (a.k == T::Asm) return asmStmt();
        if (isKey("inherited")) return finishAssign(postfixIf(inheritedCall()));
        if (a.k == T::Ident || isKey("string")) return identStmt();
        if (isOp(";") || isKey("end") || isKey("until") || isKey("else")) return nn(N::Empty);
        if (isKey("begin")) return compound();
        if (accKey("if")) {
            Node* n = nn(N::If, nullptr, { boolExpr() });
            needKey("then", 57); n->c.push_back(statement());
            if (accKey("else")) n->c.push_back(statement());
            return n;
        }
        if (accKey("while")) { Node* n = nn(N::While, nullptr, { boolExpr() }); needKey("do", 50); n->c.push_back(body()); return n; }
        if (accKey("repeat")) {
            Node* b = nn(N::Block); loopDepth++; stmtList(b, "until"); loopDepth--; p++;
            Node* c = boolExpr(); return nn(N::Repeat, nullptr, { b, c });
        }
        if (accKey("for")) {
            Tok v = ident(); Sym* s = find(v.s);
            if (!s) errAt(v, 3, v.raw);
            if (s->k != S::Var || !isOrd(s->type) || findWith(v.s) || s->byRef || (!s->global && s->level != cur->level)) errAt(v, 97);
            needOp(":=");
            Tok q = tk(); Node* lo = coerce(expr(), s->type, q);
            bool down = isKey("downto"); if (!down && !isKey("to")) err(58);
            p++; q = tk(); Node* hi = expr(); hi = coerce(hi, s->type, q);
            needKey("do", 50);
            Node* n = nn(N::For, nullptr, { varN(s), lo, hi, body() }); n->flag = down; return n;
        }
        if (accKey("case")) {
            Tok q = tk(); Node* sel = ordLit(expr()); if (!isOrd(sel->t)) errAt(q, 39);
            needKey("of", 54);
            Node* n = nn(N::Case, nullptr, { sel });
            while (!isKey("end") && !isKey("else")) {
                Arm arm;
                do {
                    q = tk(); Node* x = constOrd(), * y = x;
                    if (accOp("..")) y = constOrd();
                    for (Node* z : { x, y }) if (isInt(sel->t) ? !isInt(z->t) : root(z->t) != root(sel->t)) errAt(q, 26);
                    arm.v.push_back({ x->i, y->i });
                } while (accOp(","));
                needOp(":"); arm.body = statement(); n->arms.push_back(arm);
                if (!accOp(";")) break;
            }
            if (accKey("else")) { Node* b = nn(N::Block); stmtList(b, "end"); n->c.push_back(b); }
            needKey("end", 37); return n;
        }
        if (accKey("with")) {
            Node* b = nn(N::Block); size_t depth = scopes.size();
            do {
                Tok q = tk(); Node* r = designator(true);
                if (!r->t || !isLV(r) || r->t->k != K::Rec) errAt(q, 26);
                Node* base = r;
                if (!(r->k == N::Var && !r->sym->byRef && (r->sym->global || r->sym->level == cur->level))) {
                    Sym* s = new Sym; s->k = S::Var; s->name = "(with)"; s->type = mkT(K::Ptr, 8); s->type->elem = r->t;
                    s->level = cur->level; s->off = alloc(s->type, cur);
                    b->c.push_back(nn(N::Assign, nullptr, { varN(s), addrOf(r) }));
                    base = nn(N::Deref, r->t, { varN(s) });
                }
                Scope* sc = new Scope; sc->rec = r->t; sc->withBase = base; scopes.push_back(sc);
            } while (accOp(","));
            needKey("do", 50); b->c.push_back(statement());
            scopes.resize(depth); return b;
        }
        if (accKey("goto")) {
            Tok q = tk(); Sym* s = find(q.k == T::Int ? num(q.i) : q.s);
            if (!s || s->k != S::Label) err(35 - 32, q.raw);
            if (s->owner != cur) err(80);
            p++; s->usedLabel = true; if (s->label.empty()) newLabel(s);
            Node* n = nn(N::Goto); n->sym = s; return n;
        }
        if (isKey("inline")) err(999, "INLINE; use ASM");
        if (a.k == T::Eof) err(10);
        err(113);
    }
    Node* postfixIf(Node* n) { return n->t ? postfix(n, true) : n; }
    Node* identStmt() {
        qualify();
        Tok id = tk();
        if (id.k == T::Ident && pk().k == T::Op && pk().s == ":=") {      // method function result
            Method* m = member(id.s).m;
            if (m) {
                Routine* r = cur; while (r && r->method != m) r = r->parent;
                if (!r || !r->ret || m->ctor) errAt(id, 43);
                p += 2; Tok q = tk(); return assignTo(varN(r->result), expr(r->ret), q);
            }
        }
        Sym* s = id.k == T::Ident && !findWith(id.s) ? find(id.s) : nullptr;
        if (s && s->k == S::Builtin) { p++; return builtinProc(id); }
        if (s && s->k == S::Rout) {
            p++;
            if (isOp(":=")) {                          // function result
                Routine* r = cur; while (r && r != s->rout) r = r->parent;
                if (!r || !r->ret) errAt(id, 43);
                p++; Tok q = tk(); return assignTo(varN(r->result), expr(r->ret), q);
            }
            Node* c = callR(s, id);
            c = postfixIf(c);
            if (c->k == N::Call) {
                Node* d = doCall(c);
                static const std::set<string> io = { "reset","rewrite","append","close","erase","rename","flush" };
                if (s->rout->sys && io.count(bare(id.s))) return ioEnd(nn(N::Block, nullptr, { d }), id);
                return d;
            }
            return finishAssign(c);
        }
        return finishAssign(designator(true));
    }
    Node* finishAssign(Node* l) {
        if (l->k == N::CallPtr || l->k == N::Call) return doCall(l);
        if (l->t->k == K::Proc && !isOp(":=")) {
            if (!l->t->params.empty()) needOp("(");
            Node* c = nn(N::CallPtr, l->t->ret, { l }); c->sym = new Sym; c->sym->type = l->t; return doCall(c);
        }
        if (!isOp(":=")) { if (isLV(l)) needOp(":="); err(113); }
        Tok o = tk(); p++;
        if (!isLV(l)) errAt(o, 20);
        Tok q = tk();
        return assignTo(l, expr(l->t), q);
    }
};

// ---------------------------------------------------------- code generator --
//  Ordinals and pointers are computed in RAX, always extended to 64 bits;
//  reals in XMM0; strings, sets, arrays and records by address in RAX.
//  Calls use the Microsoft x64 convention. RSP never moves inside a routine,
//  so it stays 16-byte aligned. R10 carries the static link of nested routines.
struct Ref { string base, label; i64 off = 0; };

class CodeGen {
    Parser& ps;
    std::ostringstream o;
    Routine* R = nullptr;
    int tmpCur = 0, tmpMax = 0, outMax = 0;
    int labels = 0;
    string exitL; vector<std::pair<string, string>> loops;
    vector<Routine*> queue;
    std::set<string> externs;
    std::set<Sym*> sysVars;
    std::map<string, string> strs, sets; std::map<u64, string> reals;
    std::map<std::pair<int, int>, string> fails;
    const SrcFile* lastF = nullptr; int lastLine = 0;

    // ---- output helpers
    void e(const string& s) { o << "    " << s << "\n"; }
    void lab(const string& l) { o << l << ":\n"; }
    string newL() { return "L" + num(++labels); }
    static string hex(u64 v) { char b[24]; snprintf(b, sizeof b, "0%llXh", (unsigned long long)v); return b; }
    static const char* szName(i64 z) { return z == 1 ? "BYTE PTR " : z == 2 ? "WORD PTR " : z == 4 ? "DWORD PTR " : "QWORD PTR "; }
    static string plus(i64 v) { return v == 0 ? "" : v > 0 ? "+" + num(v) : num(v); }
    static string addr(const Ref& r) { return r.label.empty() ? "[" + r.base + plus(r.off) + "]" : r.label + plus(r.off); }
    static string mem(const Ref& r, i64 z) { return szName(z) + addr(r); }
    static string sub(const string& r, i64 z) {            // RAX -> EAX, AX, AL
        static const std::map<string, vector<string>> m = {
            {"rax",{"al","ax","eax"}},{"rcx",{"cl","cx","ecx"}},{"rdx",{"dl","dx","edx"}},{"r8",{"r8b","r8w","r8d"}},{"r9",{"r9b","r9w","r9d"}} };
        if (z == 8) return r;
        return m.at(r)[z == 1 ? 0 : z == 2 ? 1 : 2];
    }
    void lea(const string& r, const Ref& a) {
        if (a.label.empty() && a.off == 0) { if (a.base != r) e("mov " + r + ", " + a.base); }
        else e("lea " + r + ", " + addr(a));
    }
    void imm(const string& r, i64 v) {
        if (v == 0) { string d = sub(r, 4); e("xor " + d + ", " + d); }
        else if (v > 0 && v <= 2147483647) e("mov " + sub(r, 4) + ", " + num(v));
        else if (v >= -2147483647LL - 1 && v < 0) e("mov " + r + ", " + num(v));
        else e("mov " + r + ", " + hex((u64)v));
    }
    static bool fits32(i64 v) { return v >= -2147483647LL - 1 && v <= 2147483647LL; }
    void load(const string& r, const Ref& a, const Type* t) {
        bool sg = t->lo < 0;
        switch (t->size) {
        case 1: case 2: e(sg ? "movsx " + r + ", " + mem(a, t->size) : "movzx " + sub(r, 4) + ", " + mem(a, t->size)); break;
        case 4: e("movsxd " + r + ", " + mem(a, 4)); break;
        default: e("mov " + r + ", " + mem(a, 8));
        }
    }
    void canon(const Type* t) {                            // wrap RAX to the type
        bool sg = t->lo < 0;
        if (t->size == 1) e(sg ? "movsx rax, al" : "movzx eax, al");
        else if (t->size == 2) e(sg ? "movsx rax, ax" : "movzx eax, ax");
        else if (t->size == 4) e("movsxd rax, eax");
    }
    void loadR(const string& x, const Ref& a, const Type* t) {
        if (t->size == 4) e("cvtss2sd " + x + ", " + mem(a, 4)); else e("movsd " + x + ", " + mem(a, 8));
    }
    // ---- temporaries live below the locals
    Ref temp(i64 size) {
        tmpCur += (int)((size + 7) / 8 * 8);
        if (tmpCur > tmpMax) tmpMax = tmpCur;
        Ref r; r.base = "rbp"; r.off = -((R->locals + 7) / 8 * 8 + tmpCur); return r;
    }
    Node* tempN(const Ref& r) const { Node* n = new Node; n->k = N::TempA; n->t = tPointer; n->i = r.off; return n; }
    string fail(int code, int line) {
        string& l = fails[{code, line + R->fileNo * 1048576}]; if (l.empty()) l = "E" + num(++labels); return l;
    }
    static string strLit(const string& s) {
        string r; bool q = false; int n = 0;
        auto sep = [&] { if (!r.empty()) r += ","; };
        for (char ch : s) {
            unsigned char c = (unsigned char)ch;
            if (++n > 60) { if (q) { r += "'"; q = false; } r += "\n    BYTE "; n = 1; if (c >= 32 && c < 127 && c != '\'' && c != '"') { r += "'"; r += ch; q = true; } else r += num(c); continue; }
            if (c >= 32 && c < 127 && c != '\'' && c != '"') { if (!q) { sep(); r += "'"; q = true; } r += ch; }
            else { if (q) { r += "'"; q = false; } sep(); r += num(c); }
        }
        if (q) r += "'";
        return r;
    }
    string strL(const string& s) { string& l = strs[s]; if (l.empty()) l = "S_" + num((i64)strs.size()); return l; }
    string realL(double d) { u64 b; memcpy(&b, &d, 8); string& l = reals[b]; if (l.empty()) l = "R_" + num((i64)reals.size()); return l; }
    void use(Sym* s) { if (s->global && !s->used) s->used = true; for (Routine* r : s->initCalls) want(r); }
    void want(Routine* r) {
        if (r->external) { externs.insert(r->label); libs.insert(r->lib); return; }
        if (!r->queued) { r->queued = true; queue.push_back(r); }
    }

    // ---- addressing
    bool isStatic(const Node* n) const {
        switch (n->k) {
        case N::Var: return !n->sym->byRef && (n->sym->global || n->sym->level == R->level);
        case N::Str: case N::SetC: return true;
        case N::Field: case N::Recast: return isStatic(n->c[0]);
        case N::Index: return n->c[1]->k == N::Int && isStatic(n->c[0]);
        default: return false;
        }
    }
    bool simple(const Node* n) const {                     // can be loaded into any register
        if (n->k == N::Int || n->k == N::Real || n->k == N::Nil || n->k == N::ProcAddr || n->k == N::TempA || n->k == N::VmtAddr) return true;
        if (n->k == N::Addr) return isStatic(n->c[0]);
        if (n->k == N::I2R) return false;
        return isStatic(n);
    }
    static bool hasCall(const Node* n) {
        if (!n) return false;
        if (n->k == N::Call || n->k == N::CallPtr || n->k == N::NewObj) return true;
        for (const Node* x : n->c) if (hasCall(x)) return true;
        return false;
    }
    void outer(const Sym* s) {                             // RAX = frame that owns s
        e("mov rax, QWORD PTR [rbp-8]");
        for (int l = R->level - 1; l > s->level; l--) e("mov rax, QWORD PTR [rax-8]");
    }
    Ref ref(Node* n) {
        Ref r;
        switch (n->k) {
        case N::Var: {
            Sym* s = n->sym; use(s);
            if (s->global) { r.label = s->label; return r; }
            r.base = "rbp"; r.off = s->off;
            if (s->level != R->level) { outer(s); r.base = "rax"; }
            if (s->byRef) { e("mov rax, " + mem(r, 8)); r.base = "rax"; r.off = 0; }
            return r;
        }
        case N::Str: r.label = strL(n->op); return r;
        case N::SetC: { string& l = sets[n->op]; if (l.empty()) l = "SET_" + num((i64)sets.size()); r.label = l; return r; }
        case N::Field: r = ref(n->c[0]); r.off += n->i; return r;
        case N::Recast: return ref(n->c[0]);
        case N::Deref: gen(n->c[0]); r.base = "rax"; return r;
        case N::Index: return indexRef(n);
        default: gen(n); r.base = "rax"; return r;
        }
    }
    void rangeChk(const string& reg, i64 lo, i64 hi, int line) {
        string f = fail(201, line);
        auto cmp = [&](i64 v) { if (fits32(v)) e("cmp " + reg + ", " + num(v)); else { e("mov rdx, " + hex((u64)v)); e("cmp " + reg + ", rdx"); } };
        cmp(lo); e("jl " + f); cmp(hi); e("jg " + f);
    }
    static bool scaleOK(i64 z) { return z == 1 || z == 2 || z == 4 || z == 8; }
    Ref indexRef(Node* n) {
        Node* b = n->c[0], * ix = n->c[1]; i64 z = n->i;
        if (ix->k == N::Int) { Ref r = ref(b); r.off += (ix->i - n->lo) * z; return r; }
        Ref r; string reg = "rax";
        if (isStatic(b)) {
            gen(ix);
            if (n->chk) rangeChk("rax", n->lo, n->hi, n->line);
            r = ref(b);
            if (!r.label.empty()) { e("lea rcx, " + r.label); r.label.clear(); r.base = "rcx"; }
        }
        else if (simple(ix)) {
            r = ref(b); loadInt("rcx", ix); reg = "rcx";
            if (n->chk) rangeChk("rcx", n->lo, n->hi, n->line);
        }
        else {
            r = ref(b); Ref t = temp(8); lea("rax", r); e("mov " + mem(t, 8) + ", rax");
            gen(ix);
            if (n->chk) rangeChk("rax", n->lo, n->hi, n->line);
            e("mov rcx, " + mem(t, 8)); r = Ref(); r.base = "rcx";
        }
        i64 d = r.off - n->lo * z; bool big = !fits32(d);
        string sc;
        if (scaleOK(z)) sc = z == 1 ? "" : "*" + num(z);
        else if (fits32(z)) e("imul " + reg + ", " + reg + ", " + num(z));
        // keep the scaled register second: [base+index*scale+disp]
        e("lea rax, [" + r.base + "+" + reg + sc + (big ? "" : plus(d)) + "]");
        if (big) { e("mov rcx, " + hex((u64)d)); e("add rax, rcx"); }
        Ref q; q.base = "rax"; return q;
    }
    void loadInt(const string& r, Node* n) {               // simple() nodes only
        if (n->k == N::Int) imm(r, n->i);
        else if (n->k == N::Nil) imm(r, 0);
        else if (n->k == N::TempA) e("lea " + r + ", [rbp" + plus(n->i) + "]");
        else if (n->k == N::VmtAddr) e("lea " + r + ", " + n->op);
        else if (n->k == N::ProcAddr) { want(n->sym->rout); e("lea " + r + ", " + n->sym->rout->label); }
        else if (n->k == N::Addr) { Ref a = ref(n->c[0]); a.off += n->i; lea(r, a); }
        else if (isMem(n->t)) lea(r, ref(n));
        else load(r, ref(n), n->t);
    }
    void loadReal(const string& x, Node* n) {
        if (n->k == N::Real) { if (n->r == 0 && !std::signbit(n->r)) e("xorpd " + x + ", " + x); else e("movsd " + x + ", QWORD PTR " + realL(n->r)); }
        else loadR(x, ref(n), n->t);
    }

    // ---- expressions
    string rhs(Node* l, Node* r) {                         // RAX = l, result = operand for r
        if (r->k == N::Int && fits32(r->i)) { gen(l); return num(r->i); }
        if (r->k == N::Nil) { gen(l); return "0"; }
        if (simple(r)) { gen(l); loadInt("rcx", r); return "rcx"; }
        if (simple(l) && !hasCall(r)) { gen(r); e("mov rcx, rax"); loadInt("rax", l); return "rcx"; }
        gen(l); Ref t = temp(8); e("mov " + mem(t, 8) + ", rax");
        gen(r); e("mov rcx, rax"); e("mov rax, " + mem(t, 8)); return "rcx";
    }
    void rhsR(Node* l, Node* r) {                          // XMM0 = l, XMM1 = r
        if (simple(r)) { gen(l); loadReal("xmm1", r); return; }
        if (simple(l) && !hasCall(r)) { gen(r); e("movapd xmm1, xmm0"); loadReal("xmm0", l); return; }
        gen(l); Ref t = temp(8); e("movsd " + mem(t, 8) + ", xmm0");
        gen(r); e("movapd xmm1, xmm0"); e("movsd xmm0, " + mem(t, 8));
    }
    static bool isCmp(const string& s) { return s == "=" || s == "<>" || s == "<" || s == ">" || s == "<=" || s == ">="; }
    // emit a compare; returns the condition code suffix
    string compare(Node* n) {
        static const std::map<string, string> si = { {"=","e"},{"<>","ne"},{"<","l"},{">","g"},{"<=","le"},{">=","ge"} };
        static const std::map<string, string> un = { {"=","e"},{"<>","ne"},{"<","b"},{">","a"},{"<=","be"},{">=","ae"} };
        if (isReal(n->c[0]->t)) { rhsR(n->c[0], n->c[1]); e("ucomisd xmm0, xmm1"); return un.at(n->op); }
        string r = rhs(n->c[0], n->c[1]);
        if (r == "0") e("test rax, rax"); else e("cmp rax, " + r);
        return si.at(n->op);
    }
    static string inv(const string& c) {
        static const std::map<string, string> m = { {"e","ne"},{"ne","e"},{"l","ge"},{"ge","l"},{"g","le"},{"le","g"},{"b","ae"},{"ae","b"},{"a","be"},{"be","a"} };
        return m.at(c);
    }
    void cond(Node* n, const string& l, bool sense) {      // jump to l when n = sense
        if (n->k == N::Int) { if ((n->i != 0) == sense) e("jmp " + l); return; }
        if (n->k == N::Not && n->t->k == K::Bool) { cond(n->c[0], l, !sense); return; }
        if (n->k == N::Bin && (n->op == "and" || n->op == "or")) {
            bool isAnd = n->op == "and";
            if (isAnd != sense) { cond(n->c[0], l, sense); cond(n->c[1], l, sense); }
            else { string s = newL(); cond(n->c[0], s, !sense); cond(n->c[1], l, sense); lab(s); }
            return;
        }
        if (n->k == N::Bin && isCmp(n->op)) { string c = compare(n); e("j" + (sense ? c : inv(c)) + " " + l); return; }
        gen(n); e("test al, al"); e(string(sense ? "jnz " : "jz ") + l);
    }
    void genBin(Node* n) {
        Node* l = n->c[0], * r = n->c[1]; const string& op = n->op; Type* t = n->t;
        if (isCmp(op)) { string c = compare(n); e("set" + c + " al"); e("movzx eax, al"); return; }
        if (t->k == K::Bool && op != "xor") {
            string f = newL(), d = newL();
            cond(n, f, false); e("mov eax, 1"); e("jmp " + d); lab(f); e("xor eax, eax"); lab(d); return;
        }
        if (t->k == K::Set) {
            gen(l); Ref a = temp(8); e("mov " + mem(a, 8) + ", rax");
            gen(r); e("mov rcx, " + mem(a, 8)); Ref q = temp(32);
            for (int k = 0; k < 32; k += 16) {
                e("movups xmm0, XMMWORD PTR [rcx" + plus(k) + "]"); e("movups xmm1, XMMWORD PTR [rax" + plus(k) + "]");
                if (op == "+") e("orps xmm0, xmm1"); else if (op == "*") e("andps xmm0, xmm1");
                else { e("andnps xmm1, xmm0"); e("movaps xmm0, xmm1"); }
                Ref w = q; w.off += k; e("movups XMMWORD PTR " + addr(w) + ", xmm0");
            }
            lea("rax", q); return;
        }
        if (isReal(t)) {
            rhsR(l, r);
            if (op == "/" && r->k != N::Real) { e("xorpd xmm2, xmm2"); e("ucomisd xmm1, xmm2"); e("je " + fail(200, n->line)); }
            e(string(op == "+" ? "addsd" : op == "-" ? "subsd" : op == "*" ? "mulsd" : "divsd") + " xmm0, xmm1"); return;
        }
        string b = rhs(l, r);
        if (op == "div" || op == "mod") {
            bool k = b != "rcx";
            if (k && op == "div") { i64 v = r->i; if (v == 1) { canon(t); return; } }
            if (k) e("mov ecx, " + b);
            if (k && r->i < 0) e("movsxd rcx, ecx");
            if (!k) { e("test rcx, rcx"); e("jz " + fail(200, n->line)); }
            if (k && r->i > 0 && t->size <= 4) { e("cdq"); e("idiv ecx"); e(op == "div" ? "movsxd rax, eax" : "movsxd rax, edx"); }
            else { e("cqo"); e("idiv rcx"); if (op == "mod") e("mov rax, rdx"); }
            canon(t); return;
        }
        if (op == "shl" || op == "shr") {
            if (op == "shr") { if (t->size == 2) e("movzx eax, ax"); else if (t->size == 4) e("mov eax, eax"); }
            if (b == "rcx") e(op + " rax, cl"); else e(op + " rax, " + num(r->i & 63));
            if (r->k == N::Int && r->i > 63) e("xor eax, eax");
            canon(t); return;
        }
        if (op == "*") e(b == "rcx" ? "imul rax, rcx" : "imul rax, rax, " + b);
        else if (b == "1" && op == "+") e("inc rax");
        else if (b == "1" && op == "-") e("dec rax");
        else e(string(op == "+" ? "add" : op == "-" ? "sub" : op) + " rax, " + b);
        if (op == "and" || op == "or" || op == "xor") { if (b != "rcx" || l->t->size > t->size) canon(t); return; }
        overflow(n, t);
    }
    void overflow(Node* n, Type* t) {
        if ((n->sw & swQ) && t->k == K::Int) {
            if (t->size == 8) { e("jo " + fail(215, n->line)); return; }
            e("mov rdx, rax"); canon(t); e("cmp rax, rdx"); e("jne " + fail(215, n->line));
        }
        else canon(t);
    }

    void gen(Node* n) {
        switch (n->k) {
        case N::Int: case N::Nil: case N::TempA: case N::ProcAddr: case N::VmtAddr: loadInt("rax", n); return;
        case N::Real: loadReal("xmm0", n); return;
        case N::Str: case N::SetC: lea("rax", ref(n)); return;
        case N::Var: case N::Deref: case N::Index: case N::Field: case N::Recast: {
            Ref r = ref(n);
            if (isMem(n->t)) lea("rax", r); else if (isReal(n->t)) loadR("xmm0", r, n->t); else load("rax", r, n->t);
            return;
        }
        case N::Addr: { Ref r = ref(n->c[0]); r.off += n->i; lea("rax", r); return; }
        case N::Conv: {
            gen(n->c[0]); Type* a = n->c[0]->t, * b = n->t;
            if (b->size < a->size || (b->size < 8 && a->size == b->size && (a->lo < 0) != (b->lo < 0)) || (b->lo >= 0 && a->lo < 0 && b->size < 8)) canon(b);
            return;
        }
        case N::I2R: gen(n->c[0]); e("cvtsi2sd xmm0, rax"); return;
        case N::Range: gen(n->c[0]); rangeChk("rax", n->lo, n->hi, n->line); return;
        case N::Bin: genBin(n); return;
        case N::Neg:
            gen(n->c[0]);
            if (isReal(n->t)) { e("xorpd xmm1, xmm1"); e("subsd xmm1, xmm0"); e("movapd xmm0, xmm1"); }
            else { e("neg rax"); overflow(n, n->t); }
            return;
        case N::Not: gen(n->c[0]); if (n->t->k == K::Bool) e("xor eax, 1"); else { e("not rax"); canon(n->t); } return;
        case N::Abs:
            gen(n->c[0]);
            if (isReal(n->t)) { Ref t = temp(8); e("movsd " + mem(t, 8) + ", xmm0"); e("btr " + mem(t, 8) + ", 63"); e("movsd xmm0, " + mem(t, 8)); }
            else { e("mov rcx, rax"); e("neg rcx"); e("cmovns rax, rcx"); canon(n->t); }
            return;
        case N::Sqr: gen(n->c[0]); if (isReal(n->t)) e("mulsd xmm0, xmm0"); else { e("imul rax, rax"); overflow(n, n->t); } return;
        case N::Odd: gen(n->c[0]); e("and eax, 1"); return;
        case N::Hi: gen(n->c[0]); e("movzx eax, ah"); return;
        case N::Lo: gen(n->c[0]); e("movzx eax, al"); return;
        case N::Swap: gen(n->c[0]); e("xchg al, ah"); canon(n->t); return;
        case N::Len: { Ref r = ref(n->c[0]); e("movzx eax, " + mem(r, 1)); return; }
        case N::Trunc64: gen(n->c[0]); e("cvttsd2si rax, xmm0"); return;
        case N::In: {
            Node* s = n->c[1]; Ref t;
            if (isStatic(s)) gen(n->c[0]);
            else if (simple(n->c[0]) && !hasCall(s)) { gen(s); e("mov rdx, rax"); loadInt("rax", n->c[0]); }
            else { gen(n->c[0]); t = temp(8); e("mov " + mem(t, 8) + ", rax"); gen(s); e("mov rdx, rax"); e("mov rax, " + mem(t, 8)); }
            string f = newL(); e("xor ecx, ecx"); e("cmp rax, 255"); e("ja " + f);
            if (isStatic(s)) e("bt DWORD PTR " + addr(ref(s)) + ", eax"); else e("bt DWORD PTR [rdx], eax");
            e("setc cl"); lab(f); e("mov eax, ecx"); return;
        }
        case N::SetCons: {
            Ref t = temp(32); e("xorps xmm0, xmm0");
            for (int k = 0; k < 32; k += 16) { Ref w = t; w.off += k; e("movups XMMWORD PTR " + addr(w) + ", xmm0"); }
            for (size_t k = 0; k < n->c.size(); k += 2) {
                if (n->c[k + 1]) { gen(ps.sysCall("_SetRange", { tempN(t), n->c[k], n->c[k + 1] })); continue; }
                gen(n->c[k]); e("movzx eax, al"); e("bts DWORD PTR " + addr(t) + ", eax");
            }
            lea("rax", t); return;
        }
        case N::C2S: { gen(n->c[0]); Ref t = temp(2); Ref u = t; u.off++; e("mov " + mem(t, 1) + ", 1"); e("mov " + mem(u, 1) + ", al"); lea("rax", t); return; }
        case N::A2S: {
            Ref t = temp(256); Node* a = new Node; a->k = N::Addr; a->t = tPointer; a->c = { n->c[0] };
            gen(ps.sysCall("_SFromArr", { tempN(t), a, ps.iconst(n->c[0]->t->size, tLong) })); lea("rax", t); return;
        }
        case N::Concat: {
            Ref t = temp(256); bool first = true;
            for (Node* x : n->c) {
                if (!first && x->k == N::C2S) { gen(ps.sysCall("_SAppendC", { tempN(t), x->c[0] })); continue; }
                Node* a = new Node; a->k = N::Addr; a->t = tPointer; a->c = { x };
                gen(first ? ps.sysCall("_SAssign", { tempN(t), a, ps.iconst(255, tLong) }) : ps.sysCall("_SAppend", { tempN(t), a }));
                first = false;
            }
            lea("rax", t); return;
        }
        case N::NewObj: {
            Node* v = new Node; v->k = N::Var; v->t = n->t; v->sym = n->sym; string m = mem(ref(v), 8), l = newL();
            Node* z = ps.iconst(n->i, tInt64);
            Node* g = ps.sysCall("_GetMem", { z }); g->line = n->line; gen(g); e("mov " + m + ", rax");
            if (!n->c.empty()) {
                gen(n->c[0]); e("test al, al"); e("jnz " + l);          // the constructor called Fail?
                g = ps.sysCall("_FreeMem", { v }); g->line = n->line; gen(g); e("mov " + m + ", 0"); lab(l); e("mov rax, " + m);
            }
            return;
        }
        case N::Call: case N::CallPtr: genCall(n); return;
        default: std::cerr << "internal error: expression node\n"; exit(3);
        }
    }

    void genCall(Node* n) {
        static const char* ir[] = { "rcx", "rdx", "r8", "r9" };
        Routine* q = n->k == N::Call ? n->sym->rout : nullptr;
        const vector<Sym*>& ps2 = q ? q->params : n->sym->type->params;
        Type* ret = q ? q->ret : n->sym->type->ret;
        size_t skip = q ? 0 : 1;
        static const std::set<string> mayFail = { "Sqrt", "Ln", "Exp", "_GetMem", "_FreeMem", "_Trunc", "_Round", "RunError" };
        if (q && q->sys && !R->sys && mayFail.count(q->name)) { Sym* s = ps.sysScope->m.at("_line"); use(s); e("mov DWORD PTR " + s->label + ", " + num(n->line + R->fileNo * 1048576)); }
        Ref target;
        if (!q) { gen(n->c[0]); target = temp(8); e("mov " + mem(target, 8) + ", rax"); }

        struct A { Node* n; int kind; Type* t; Ref tmp; bool cx; };      // kind 0 int, 1 real, 2 address
        vector<A> as; Ref sret;
        if (ret && ret->k == K::Str) { sret = temp(ret->size); as.push_back({ tempN(sret), 0, tPointer, {}, false }); }
        for (size_t i = 0; i < ps2.size(); i++) {
            Node* x = n->c[i + skip]; Sym* p = ps2[i];
            bool byAddr = (p->byRef && !isMem(x->t)) || p->type->k == K::Void;
            A a{ x, byAddr || isMem(p->type) ? 2 : isReal(p->type) ? 1 : 0, p->type, {}, false };
            a.cx = a.kind == 2 ? !isStatic(x) : !simple(x);
            as.push_back(a);
        }
        // a variable passed by value must be read before a later call changes it
        bool later = false;
        for (size_t i = as.size(); i-- > 0;) {
            if (!as[i].cx && later && as[i].kind != 2 && as[i].n->k != N::Int && as[i].n->k != N::Real && as[i].n->k != N::TempA) as[i].cx = true;
            if (hasCall(as[i].n)) later = true;
        }
        int last = -1;
        for (size_t i = 0; i < as.size(); i++) if (as[i].cx) last = (int)i;
        auto toReg = [&](size_t i) {                       // value is in RAX / XMM0
            string slot = "[rsp+" + num(32 + 8 * ((i64)i - 4)) + "]";
            if (as[i].kind == 1) {
                if (as[i].t->size == 4) e("cvtsd2ss xmm0, xmm0");
                if (i >= 4) e("movsd QWORD PTR " + slot + ", xmm0"); else if (i) e("movapd xmm" + num((i64)i) + ", xmm0");
            }
            else if (i >= 4) e("mov QWORD PTR " + slot + ", rax");
            else e(string("mov ") + ir[i] + ", rax");
        };
        for (size_t i = 0; i < as.size(); i++) if (as[i].cx) {
            if (as[i].kind == 2) lea("rax", ref(as[i].n)); else gen(as[i].n);
            if ((int)i == last) { toReg(i); break; }
            as[i].tmp = temp(8);
            e("mov" + string(as[i].kind == 1 ? "sd " : " ") + mem(as[i].tmp, 8) + (as[i].kind == 1 ? ", xmm0" : ", rax"));
        }
        for (size_t i = as.size(); i-- > 0;) {
            if ((int)i == last) continue;
            A& a = as[i]; string slot = "[rsp+" + num(32 + 8 * ((i64)i - 4)) + "]";
            if (a.kind == 1) {
                string x = i < 4 ? "xmm" + num((i64)i) : "xmm5";
                if (a.cx) e("movsd " + x + ", " + mem(a.tmp, 8)); else loadReal(x, a.n);
                if (a.t->size == 4) e("cvtsd2ss " + x + ", " + x);
                if (i >= 4) e("movsd QWORD PTR " + slot + ", xmm5");
            }
            else {
                string r = i < 4 ? ir[i] : "rax";
                if (a.cx) e("mov " + r + ", " + mem(a.tmp, 8));
                else if (a.kind == 2) lea(r, ref(a.n));
                else loadInt(r, a.n);
                if (i >= 4) e("mov QWORD PTR " + slot + ", rax");
            }
        }
        int out = 32 + (as.size() > 4 ? (int)(as.size() - 4) * 8 : 0);
        if (out > outMax) outMax = out;
        if (q && q->level >= 2) {
            if (q->level == R->level + 1) e("mov r10, rbp");
            else { e("mov r10, QWORD PTR [rbp-8]"); for (int l = R->level - 1; l > q->level - 1; l--) e("mov r10, QWORD PTR [r10-8]"); }
        }
        if (q && n->flag) {                                // virtual: Self -> VMT -> method
            e("mov rax, QWORD PTR [" + string(ret && ret->k == K::Str ? "rdx" : "rcx") + plus(n->lo) + "]");
            if (n->chk) { string f = fail(210, n->line); e("test rax, rax"); e("jz " + f); e("mov r11, QWORD PTR [rax]"); e("add r11, QWORD PTR [rax+8]"); e("jnz " + f); }
            e("call QWORD PTR [rax" + plus(n->i) + "]    ; " + q->name);
        }
        else if (q && q->external && !R->sys) {            // other DLLs expect floating-point traps to be off
            Sym* a = ps.sysScope->m.at("_mxoff"), * b = ps.sysScope->m.at("_mxon"); use(a); use(b); want(q);
            e("ldmxcsr DWORD PTR " + a->label); e("call " + q->label); e("ldmxcsr DWORD PTR " + b->label);
        }
        else if (q) { want(q); e("call " + q->label); } else e("call " + mem(target, 8));
        if (ret && isReal(ret) && ret->size == 4) e("cvtss2sd xmm0, xmm0");
        if (q && q->external && ret && isOrd(ret)) canon(ret);
    }

    // ---- statements
    void copyMem(Node* dst, Node* src, i64 z) {
        Ref d; bool st = isStatic(dst);
        if (!st) { Ref a = ref(dst); lea("rax", a); d = temp(8); e("mov " + mem(d, 8) + ", rax"); }
        Ref s = ref(src);
        string dr;
        if (st) d = ref(dst); else { e("mov rdx, " + mem(d, 8)); d = Ref(); d.base = "rdx"; }
        if (dst->t->isObj && dst->t->vmtOff >= 0) {        // an object keeps its own VMT pointer
            Ref v; v.base = "r9"; v.off = dst->t->vmtOff; bool ex = Parser::exactType(dst);
            lea("rsi", s); lea("rdi", d); e("mov r9, rdi");
            if (ex) e("lea r8, " + dst->t->vmtLabel); else e("mov r8, " + mem(v, 8));
            e("mov ecx, " + num(z)); e("cld"); e("rep movsb"); e("mov " + mem(v, 8) + ", r8"); return;
        }
        if (z == 1 || z == 2 || z == 4 || z == 8) { e("mov " + sub("rcx", z) + ", " + mem(s, z)); e("mov " + mem(d, z) + ", " + sub("rcx", z)); return; }
        if (z == 16 || z == 32) {
            for (i64 k = 0; k < z; k += 16) { Ref a = s, b = d; a.off += k; b.off += k; e("movups xmm" + num(k / 16) + ", XMMWORD PTR " + addr(a)); (void)b; }
            for (i64 k = 0; k < z; k += 16) { Ref b = d; b.off += k; e("movups XMMWORD PTR " + addr(b) + ", xmm" + num(k / 16)); }
            return;
        }
        lea("rsi", s); lea("rdi", d); e("mov ecx, " + num(z)); e("cld"); e("rep movsb");
    }
    void store(const Ref& d, const Type* t) {              // RAX / XMM0 -> memory; d must not use RAX
        if (t->k == K::Real) { if (t->size == 4) { e("cvtsd2ss xmm0, xmm0"); e("movss " + mem(d, 4) + ", xmm0"); } else e("movsd " + mem(d, 8) + ", xmm0"); }
        else e("mov " + mem(d, t->size) + ", " + sub("rax", t->size));
    }
    void assign(Node* l, Node* r) {
        Type* t = l->t;
        if (isMem(t)) { copyMem(l, r, t->size); return; }
        bool st = isStatic(l);
        if (!isReal(t) && (r->k == N::Nil || (r->k == N::Int && fits32(r->i)))) { Ref d = ref(l); e("mov " + mem(d, t->size) + ", " + num(r->i)); return; }
        if (st) { gen(r); store(ref(l), t); return; }
        if (simple(r)) {
            Ref d = ref(l); if (d.base == "rax" && !isReal(t)) { lea("rdx", d); d = Ref(); d.base = "rdx"; }
            gen(r); store(d, t); return;
        }
        Ref d = ref(l); lea("rax", d); Ref a = temp(8); e("mov " + mem(a, 8) + ", rax");
        gen(r); e("mov rdx, " + mem(a, 8)); d = Ref(); d.base = "rdx"; store(d, t);
    }
    void mark(const Node* n) {                             // show the Pascal line in the listing
        if (!n->f || n->f->sys || (n->f == lastF && n->line == lastLine)) return;
        lastF = n->f; lastLine = n->line;
        string s = n->line >= 1 && n->line <= (int)n->f->lines.size() ? n->f->lines[(size_t)n->line - 1] : "";
        size_t b = s.find_first_not_of(" \t"); s = b == string::npos ? "" : s.substr(b, 100);
        for (char& c : s) if ((unsigned char)c < 32 || (unsigned char)c > 126) c = '.';
        while (!s.empty() && (s.back() == '\\' || s.back() == ' ')) s.pop_back();
        string fn = n->f->name; fn = fn.substr(fn.find_last_of("/\\") + 1);
        o << "; " << (n->f->unit ? fn + " " : "") << n->line << ": " << s << "\n";
    }
    void stmt(Node* n) {
        int saved = tmpCur;
        if (n->k != N::Block && n->k != N::Empty) mark(n);
        switch (n->k) {
        case N::Empty: break;
        case N::Block: for (Node* x : n->c) stmt(x); break;
        case N::Assign: assign(n->c[0], n->c[1]); break;
        case N::Do: gen(n->c[0]); break;
        case N::If: {
            string f = newL(); cond(n->c[0], f, false); tmpCur = saved; stmt(n->c[1]);
            if (n->c.size() > 2) { string d = newL(); e("jmp " + d); lab(f); stmt(n->c[2]); lab(d); } else lab(f);
            break;
        }
        case N::While: {
            string top = newL(), d = newL(); lab(top); cond(n->c[0], d, false); tmpCur = saved;
            loops.push_back({ d, top }); stmt(n->c[1]); loops.pop_back(); e("jmp " + top); lab(d); break;
        }
        case N::Repeat: {
            string top = newL(), c = newL(), d = newL(); lab(top);
            loops.push_back({ d, c }); stmt(n->c[0]); loops.pop_back(); lab(c); cond(n->c[1], top, false); lab(d); break;
        }
        case N::For: {
            Node* v = n->c[0]; Type* t = v->t; bool dn = n->flag, k = n->c[2]->k == N::Int && fits32(n->c[2]->i);
            string top = newL(), c = newL(), d = newL(); Ref lim;
            bool bothK = k && n->c[1]->k == N::Int;
            if (bothK && (dn ? n->c[1]->i < n->c[2]->i : n->c[1]->i > n->c[2]->i)) break;
            if (!k) {                                      // both limits are evaluated before the variable changes
                Ref s;
                bool st = simple(n->c[1]) && !hasCall(n->c[2]);
                if (!st) { gen(n->c[1]); s = temp(8); e("mov " + mem(s, 8) + ", rax"); }
                gen(n->c[2]); lim = temp(8); e("mov " + mem(lim, 8) + ", rax");
                if (st) loadInt("rax", n->c[1]); else e("mov rax, " + mem(s, 8));
            }
            else gen(n->c[1]);
            string limit = k ? num(n->c[2]->i) : mem(lim, 8);
            if (!bothK) { e("cmp rax, " + limit); e(string(dn ? "jl " : "jg ") + d); }
            store(ref(v), t); lab(top);
            loops.push_back({ d, c }); stmt(n->c[3]); loops.pop_back();
            lab(c); load("rax", ref(v), t); e("cmp rax, " + limit); e("je " + d);
            e(string(dn ? "dec " : "inc ") + mem(ref(v), t->size)); e("jmp " + top); lab(d); break;
        }
        case N::Case: {
            gen(n->c[0]); tmpCur = saved; string d = newL(); vector<string> ls;
            for (const Arm& a : n->arms) {
                string l = newL(); ls.push_back(l);
                for (auto& v : a.v) {
                    if (v.first > v.second) continue;
                    if (v.first == v.second) { e("cmp rax, " + num(v.first)); e("je " + l); }
                    else { string s = newL(); e("cmp rax, " + num(v.first)); e("jl " + s); e("cmp rax, " + num(v.second)); e("jle " + l); lab(s); }
                }
            }
            if (n->c.size() > 1) stmt(n->c[1]);
            e("jmp " + d);
            for (size_t k = 0; k < ls.size(); k++) { lab(ls[k]); stmt(n->arms[k].body); if (k + 1 < ls.size()) e("jmp " + d); }
            lab(d); break;
        }
        case N::Goto: e("jmp " + n->sym->label); break;
        case N::Label: lab(n->sym->label); break;
        case N::Exit: e("jmp " + exitL); break;
        case N::Break: e("jmp " + loops.back().first); break;
        case N::Continue: e("jmp " + loops.back().second); break;
        case N::Asm: o << n->op; break;
        case N::Inc: {
            Node* v = n->c[0], * by = n->c[1]; bool inc = n->op == "inc"; i64 z = v->t->size;
            bool rc = (n->sw & swR) && (v->t->k != K::Int || v->t->host);
            if (rc) {                                      // {$R+}: go through a checked assignment
                Node* x = new Node(*n); x->k = N::Bin; x->t = tInt64; x->op = inc ? "+" : "-"; x->c = { v, by };
                Node* r = new Node(*n); r->k = N::Range; r->t = v->t; r->lo = v->t->lo; r->hi = v->t->hi; r->c = { x };
                assign(v, r); break;
            }
            if (by->k == N::Int && fits32(by->i)) {
                Ref r = ref(v);
                if (by->i == 1) e(n->op + " " + mem(r, z)); else e(string(inc ? "add " : "sub ") + mem(r, z) + ", " + num(z == 1 ? (i64)(int8_t)by->i : z == 2 ? (i64)(int16_t)by->i : by->i));
            }
            else {
                if (isStatic(v)) { gen(by); e("mov rcx, rax"); }
                else { gen(by); Ref t = temp(8); e("mov " + mem(t, 8) + ", rax"); Ref r = ref(v); lea("rax", r); e("mov rcx, " + mem(t, 8)); Ref q; q.base = "rax"; e(string(inc ? "add " : "sub ") + mem(q, z) + ", " + sub("rcx", z)); break; }
                e(string(inc ? "add " : "sub ") + mem(ref(v), z) + ", " + sub("rcx", z));
            }
            break;
        }
        case N::SetBit: {
            gen(n->c[1]); Ref t = temp(8); e("mov " + mem(t, 8) + ", rax");
            Ref r = ref(n->c[0]); e("mov rcx, " + mem(t, 8)); e("movzx ecx, cl");
            e(string(n->op == "include" ? "bts" : "btr") + " DWORD PTR " + addr(r) + ", ecx"); break;
        }
        default: std::cerr << "internal error: statement node\n"; exit(3);
        }
        tmpCur = saved;
    }

    string routine(Routine* r) {
        R = r; o.str(""); tmpCur = tmpMax = 0; outMax = 32; fails.clear(); loops.clear(); exitL = newL(); lastF = nullptr; lastLine = 0;
        static const char* ir[] = { "rcx", "rdx", "r8", "r9" };
        // copy value parameters that live in memory
        int slot = r->ret && r->ret->k == K::Str ? 1 : 0;
        for (Sym* p : r->params) {
            int home = 16 + 8 * slot++;
            if (p->byRef || !isMem(p->type)) continue;
            Ref h, d; h.base = "rbp"; h.off = home; d.base = "rbp"; d.off = p->off;
            if (p->type->k == K::Str) {
                Node* s = new Node; s->k = N::Var; s->t = tPointer; s->sym = new Sym; s->sym->type = tPointer; s->sym->level = r->level; s->sym->off = home;
                gen(ps.sysCall("_SAssign", { tempN(d), s, ps.iconst(p->type->hi, tLong) }));
            }
            else { e("mov rsi, " + mem(h, 8)); lea("rdi", d); e("mov ecx, " + num(p->type->size)); e("cld"); e("rep movsb"); }
            if (p->type->isObj && p->type->vmtOff >= 0) { Ref v = d; v.off += p->type->vmtOff; e("lea rax, " + p->type->vmtLabel); e("mov " + mem(v, 8) + ", rax"); }
        }
        if (r->isMain) {
            gen(ps.sysCall("_Init", {}));
            if (ps.fileNames.size() > 1) { Sym* t = ps.sysScope->m.at("_files"); use(t); e("lea rax, FILES"); e("mov QWORD PTR " + t->label + ", rax"); for (const string& x : ps.fileNames) strL(x); }
            for (Routine* u : ps.unitInits) { want(u); e("call " + u->label); }
        }
        stmt(r->body);
        lab(exitL);
        if (r->isMain) { gen(ps.sysCall("Halt_", { [&] { Node* n = new Node; n->k = N::Int; n->t = tLong; return n; }() })); }
        if (r->ret) {
            Ref q; q.base = "rbp"; q.off = r->result->off;
            if (r->ret->k == K::Str) e("mov rax, " + mem(q, 8));
            else if (isReal(r->ret)) { if (r->ret->size == 4) e("movss xmm0, " + mem(q, 4)); else e("movsd xmm0, " + mem(q, 8)); }
            else load("rax", q, r->ret);
        }
        string body = o.str(); o.str("");
        string tail;
        for (auto& f : fails) {
            Routine* x = ps.sysScope->m.at("_runerr")->rout; want(x);
            o << f.second << ":\n"; e("mov ecx, " + num(f.first.first)); e("mov edx, " + num(f.first.second)); e("call " + x->label); e("int 3");
        }
        tail = o.str(); o.str("");

        i64 frame = (r->locals + 7) / 8 * 8 + tmpMax + outMax; frame = (frame + 15) / 16 * 16;
        o << "\n;-----------------------------------------------------------------------\n";
        if (r->isMain) o << "; main program\n";
        else {
            o << "; " << (r->ret ? "function " : "procedure ") << r->name << "\n";
            if (!r->sys) for (Sym* v : r->vars)
                o << ";   " << v->name << ": " << (v->type->name.empty() ? "(unnamed type)" : v->type->name) << (v->byRef ? " by address" : "") << " at [rbp" << plus(v->off) << "]\n";
            if (!r->sys && r->result) o << ";   result at [rbp" << plus(r->result->off) << "]\n";
        }
        o << r->label << " PROC FRAME\n";
        e("push rbp"); e(".pushreg rbp"); e("mov rbp, rsp"); e(".setframe rbp, 0");
        if (frame >= 4096) { e("mov eax, " + num(frame)); e("call SYS_StackProbe"); e("sub rsp, rax"); probe = true; } else e("sub rsp, " + num(frame));
        e(".allocstack " + num(frame)); e(".endprolog");
        if (r->level >= 2) e("mov QWORD PTR [rbp-8], r10");
        slot = 0;
        if (r->ret && r->ret->k == K::Str) { e("mov QWORD PTR [rbp+16], rcx"); slot = 1; }
        for (Sym* p : r->params) {
            if (slot < 4) {
                string a = "[rbp+" + num(16 + 8 * slot) + "]";
                if (isReal(p->type) && !p->byRef) e(p->type->size == 4 ? "movss DWORD PTR " + a + ", xmm" + num(slot) : "movsd QWORD PTR " + a + ", xmm" + num(slot));
                else e("mov QWORD PTR " + a + ", " + ir[slot]);
            }
            slot++;
        }
        o << body;
        if (r->isMain) e("int 3");
        else { e("lea rsp, [rbp]"); e("pop rbp"); e("ret"); }
        o << tail << r->label << " ENDP\n";
        return o.str();
    }
    bool probe = false;

    void dataBytes(std::ostream& f, const uint8_t* d, size_t n, string name = "") {
        auto lead = [&] { string r = name.empty() ? "    " : name + " "; name.clear(); return r; };
        for (size_t i = 0; i < n; ) {
            size_t j = i; while (j < n && d[j] == 0) j++;
            if (j - i >= 16) { f << lead() << "BYTE " << (j - i) << " DUP(0)\n"; i = j; continue; }
            f << lead() << "BYTE ";
            size_t k = i + 16 < n ? i + 16 : n;
            for (size_t q = i; q < k; q++) f << (q > i ? "," : "") << (int)d[q];
            f << "\n"; i = k;
        }
    }
public:
    explicit CodeGen(Parser& p) : ps(p) {}
    std::set<string> libs;                                 // DLLs named by EXTERNAL
    string libList() const {
        string r = "kernel32.lib";
        for (string s : libs) {
            s = lower(s); size_t d = s.rfind(".dll"); if (d != string::npos && d + 4 == s.size()) s.resize(d);
            if (!s.empty() && s != "kernel32") r += (s.find(' ') == string::npos ? " " + s + ".lib" : " \"" + s + ".lib\"");
        }
        return r;
    }
    void run(std::ostream& f, const string& srcName) {
        string user, lib;
        user = routine(ps.mainR);
        for (Routine* r : ps.routines) if (!r->sys && !r->external) want(r);
        for (Sym* s : ps.globals) if (s->used) for (Routine* r : s->initCalls) want(r);
        for (Type* t : ps.objTypes) for (Method* m : t->vmt) want(m->sym->rout);
        string userR;
        for (size_t i = 0; i < queue.size(); i++) { Routine* r = queue[i]; string t = routine(r); (r->sys ? lib : userR) += t; }

        f << "; " << srcName << " - compiled by TPC64 (Turbo Pascal to 64-bit Microsoft Assembly)\n"
          << ";\n;   ml64 /c " << srcName << "\n;   link /subsystem:console /entry:Start <name>.obj " << libList() << "\n\n";
        for (const string& x : externs) f << "EXTERN " << x << ":PROC\n";
        f << "\n.data\n";
        if (!reals.empty()) f << "    ALIGN 8\n";
        for (auto& k : reals) { double d; memcpy(&d, &k.first, 8); char b[40]; snprintf(b, sizeof b, "%.17g", d); f << k.second << " QWORD " << hex(k.first) << "    ; " << b << "\n"; }
        for (auto& k : strs) { string l = strLit(k.first); f << k.second << " BYTE " << k.first.size() << (l.empty() ? "" : ",") << l << "\n"; }
        if (!sets.empty()) f << "    ALIGN 8\n";
        for (auto& k : sets) dataBytes(f, (const uint8_t*)k.first.data(), 32, k.second);
        for (Sym* s : ps.globals) if (s->used && s->hasInit) {
            i64 z = s->type->size; f << "    ALIGN " << (z >= 8 ? 8 : z >= 4 ? 4 : z >= 2 ? 2 : 1) << "\n";
            if (s->rel.empty() && (z == 1 || z == 2 || z == 4 || z == 8)) {
                u64 v = 0; memcpy(&v, s->init.data(), (size_t)z);
                f << s->label << (z == 1 ? " BYTE " : z == 2 ? " WORD " : z == 4 ? " DWORD " : " QWORD ") << (v < 10 ? num((i64)v) : hex(v)) << "\n"; continue;
            }
            size_t at = 0; string nm = s->label;
            for (auto& r : s->rel) {
                if ((size_t)r.first > at) { dataBytes(f, s->init.data() + at, (size_t)r.first - at, nm); nm.clear(); }
                f << (nm.empty() ? "    " : nm + " ") << "QWORD " << r.second << "\n"; nm.clear(); at = (size_t)r.first + 8;
            }
            dataBytes(f, s->init.data() + at, s->init.size() - at, nm);
        }
        if (ps.fileNames.size() > 1) for (size_t i = 0; i < ps.fileNames.size(); i++) f << (i ? "    " : "    ALIGN 8\nFILES ") << "QWORD " << strL(ps.fileNames[i]) << "\n";
        for (Type* t : ps.objTypes) if (t->vmtOff >= 0) {
            f << "    ALIGN 8\n" << t->vmtLabel << " QWORD " << t->size << ", -" << t->size << "    ; virtual method table of " << t->name << "\n";
            for (Method* m : t->vmt) f << "    QWORD " << m->sym->rout->label << "\n";
        }
        f << "\n.data?\n";
        for (Sym* s : ps.globals) if (s->used && !s->hasInit) {
            i64 z = s->type->size; f << "    ALIGN " << (z >= 8 ? 8 : z >= 4 ? 4 : z >= 2 ? 2 : 1) << "\n";
            if (!isMem(s->type)) f << s->label << (z == 1 ? " BYTE" : z == 2 ? " WORD" : z == 4 ? " DWORD" : " QWORD") << " ?\n";
            else f << s->label << " BYTE " << (z ? z : 1) << " DUP(?)\n";
        }
        f << "\n.code\n" << userR << user << "\n;=======================================================================\n"
          << "; Turbo Pascal runtime library (only the routines this program uses)\n;=======================================================================\n" << lib;
        if (probe) f << "\nSYS_StackProbe PROC            ; touch each page so Windows can grow the stack\n"
            "    mov r11, rsp\n    push rax\n    push rcx\n    push rdx\n"
            "SP1:\n    sub r11, 4096\n    test QWORD PTR [r11], r11\n    sub rax, 4096\n    cmp rax, 4096\n    jae SP1\n"
            "    pop rdx\n    pop rcx\n    pop rax\n    ret\nSYS_StackProbe ENDP\n";
        f << "\nEND\n";
    }
};

// ------------------------------------------------------------------ driver --
static bool runTool(const string& cmd) { std::cout << std::flush; return std::system(cmd.c_str()) == 0; }

int main(int argc, char** argv) {
    bool asmOnly = false, keepAsm = false, keep = false, run = false; string in;
    Parser ps;
    for (int i = 1; i < argc; i++) {
        string a = argv[i];
        if (a.size() > 1 && (a[0] == '-' || a[0] == '/') && (a.find('.') == string::npos || toupper((unsigned char)a[1]) == 'U')) {
            char c = (char)toupper((unsigned char)a[1]);
            if (c == 'S') keepAsm = true; else if (c == 'A') asmOnly = true; else if (c == 'K') keep = true; else if (c == 'R') run = true;
            else if (c == 'D') ps.defs.insert(upper(a.substr(2)));
            else if (c == '$') {
                for (size_t k = 2; k + 1 < a.size(); k += 2) {
                    char s = (char)toupper((unsigned char)a[k]);
                    unsigned bit = s == 'R' ? swR : s == 'I' ? swI : s == 'Q' ? swQ : s == 'V' ? swV : 0u;
                    if (!bit || (a[k + 1] != '+' && a[k + 1] != '-')) { std::cerr << "Unknown option " << a << "\n"; return 2; }
                    if (a[k + 1] == '+') ps.startSw |= bit; else ps.startSw &= ~bit;
                }
            }
            else if (c == 'U') { string d = a.substr(2); if (!d.empty() && d.back() != '/' && d.back() != '\\') d += '/'; ps.unitDirs.push_back(d); }
            else { std::cerr << "Unknown option " << a << "\n"; return 2; }
        }
        else in = a;
    }
    std::cout << "TPC64  Turbo Pascal 64-bit Compiler\n";
    if (in.empty()) {
        std::cout << "Syntax: TPC64 [options] filename[.PAS]\n"
            "  -S       Keep the .ASM file (it is deleted once the .EXE is made)\n  -A       Write the .ASM file only, no .EXE\n  -R       Run the program after compiling\n"
            "  -Udir    Look for units in dir as well (repeat for more)\n"
            "  -$R+     Set a compiler directive (R, I, Q or V, + or -) for every file\n"
            "  -K       Keep the .OBJ file\n  -Dname   Define a conditional symbol\n";
        return 2;
    }
    if (in.find_last_of('.') == string::npos || in.find_last_of('.') + 1 < in.find_last_of("/\\") + 1) in += ".pas";
    string libs, base = in.substr(0, in.find_last_of('.'));
    try {
        SrcFile* f = Lexer::load(in);
        if (!f) { std::cerr << "Error 15: File not found (" << in << ").\n"; return 1; }
        ps.predefine(); ps.startMain();
        ps.parseLibrary(kSystemSrc, "SYSTEM");
        ps.parseProgram(f);
        std::ofstream out(base + ".asm", std::ios::binary);
        if (!out) { std::cerr << "Cannot write " << base << ".asm\n"; return 1; }
        CodeGen cg(ps);
        size_t sl = base.find_last_of("/\\");
        std::ostringstream text; cg.run(text, (sl == string::npos ? base : base.substr(sl + 1)) + ".asm");
        string t = text.str(), crlf; crlf.reserve(t.size() + t.size() / 20);
        for (char c : t) { if (c == '\n') crlf += '\r'; crlf += c; }
        out << crlf; out.close(); libs = cg.libList();
        std::cout << in << "(" << f->lines.size() << ")\n" << ps.linesCompiled << " lines -> " << base << (asmOnly || keepAsm ? ".asm\n" : ".exe\n");
    }
    catch (const CompileError& x) {
        std::cerr << (x.f ? x.f->name : in) << "(" << x.line << "): Error " << x.code << ": " << x.msg << ".\n";
        if (x.f && x.line >= 1 && x.line <= (int)x.f->lines.size()) {
            string l = x.f->lines[(size_t)x.line - 1]; for (char& c : l) if (c == '\t') c = ' ';
            std::cerr << l << "\n" << string((size_t)(x.col > 0 ? x.col - 1 : 0), ' ') << "^\n";
        }
        return 1;
    }
    if (asmOnly) return 0;
#ifdef _WIN32
    if (!runTool("ml64 /nologo /c /Fo\"" + base + ".obj\" \"" + base + ".asm\"")) {
        std::cerr << "\nThe assembly step failed. If ml64 was not found, run TPC64 from the\n\"x64 Native Tools Command Prompt for VS\".\n"; return 1;
    }
    if (!runTool("link /nologo /subsystem:console /entry:Start /stack:8388608 /out:\"" + base + ".exe\" \"" + base + ".obj\" " + libs)) {
        std::cerr << "\nThe link step failed.\n"; return 1;
    }
    if (!keep) std::remove((base + ".obj").c_str());
    if (keepAsm) std::cout << base << ".exe\n"; else std::remove((base + ".asm").c_str());      // stays if ml64 or link fails, to look at
    if (run) { std::cout << std::flush; string q = base + ".exe"; for (char& c : q) if (c == '/') c = '\\'; return std::system(("\"" + q + "\"").c_str()); }
#else
    (void)keep; (void)run; (void)keepAsm; (void)runTool;
    std::cout << "(not Windows: stopping after the .asm file)\n";
#endif
    return 0;
}

// ======================================================================
//  Runtime library, in Pascal
// ======================================================================
extern const char* const kSystemSrc[] = {
R"~~(const
  MaxInt = 32767;  MaxLongInt = 2147483647;
  Pi = 3.14159265358979323846;
  _EOF = #26;
  _MxOff: LongInt = $1F80;  _MxOn: LongInt = $1B00;   { SSE exception masks }
  fmClosed = $D7B0;  fmInput = $D7B1;  fmOutput = $D7B2;  fmInOut = $D7B3;
type
  _BA = array[0..1999999999] of Byte;
  _PB = ^_BA;
  _TextRec = record
    Handle: Int64;  Mode: Word;  BPos, BLen: LongInt;
    Con, AtEnd: Boolean;  FName: string;
    Buf: array[0..4095] of Char;
  end;
  _FileTab = array[0..1023] of ^string;
  _W4 = array[0..3] of Word;
var
  Input, Output: Text;
  ExitCode: Integer;
  InOutRes: Integer;
  RandSeed: LongInt;
  _ValCode: LongInt;
  _Line: LongInt;
  _OldCP: LongInt;
  ExitProc, ErrorAddr: Pointer;
  _ErrLine: LongInt;
  _Files: ^_FileTab;            { set by the compiler when units are used }
  _CBuf: array[0..1, 0..255] of Char;

function GetStdHandle(n: LongInt): Int64; external 'kernel32.dll';
function GetConsoleMode(h: Int64; m: Pointer): LongInt; external 'kernel32.dll';
function GetConsoleOutputCP: LongInt; external 'kernel32.dll';
function SetConsoleOutputCP(n: LongInt): LongInt; external 'kernel32.dll';
function WriteFile(h: Int64; b: Pointer; n: LongInt; w, o: Pointer): LongInt; external 'kernel32.dll';
function ReadFile(h: Int64; b: Pointer; n: LongInt; r, o: Pointer): LongInt; external 'kernel32.dll';
function CreateFileA(n: Pointer; acc, sh: Int64; sa: Pointer; disp, flags: LongInt; t: Int64): Int64; external 'kernel32.dll';
function CloseHandle(h: Int64): LongInt; external 'kernel32.dll';
function DeleteFileA(n: Pointer): LongInt; external 'kernel32.dll';
function MoveFileA(a, b: Pointer): LongInt; external 'kernel32.dll';
function SetFilePointer(h: Int64; d: LongInt; hi: Pointer; m: LongInt): LongInt; external 'kernel32.dll';
function GetLastError: LongInt; external 'kernel32.dll';
function GetProcessHeap: Int64; external 'kernel32.dll';
function HeapAlloc(h: Int64; f: LongInt; n: Int64): Pointer; external 'kernel32.dll';
function HeapFree(h: Int64; f: LongInt; p: Pointer): LongInt; external 'kernel32.dll';
function GetTickCount: LongInt; external 'kernel32.dll';
function GetCommandLineA: Pointer; external 'kernel32.dll';
function AddVectoredExceptionHandler(f: LongInt; h: Pointer): Pointer; external 'kernel32.dll';
function SetThreadStackGuarantee(p: Pointer): LongInt; external 'kernel32.dll';
procedure ExitProcess(n: LongInt); external 'kernel32.dll';

procedure _SAssign(dst, src: Pointer; max: LongInt); assembler;
asm
  mov rsi, src
  mov rdi, dst
  movzx ecx, BYTE PTR [rsi]
  cmp ecx, max
  jbe @1
  mov ecx, max
@1:
  mov [rdi], cl
  inc rsi
  inc rdi
  cld
  rep movsb
end;

procedure _SAppend(dst, src: Pointer); assembler;
asm
  mov rsi, src
  mov rdi, dst
  movzx ecx, BYTE PTR [rsi]
  movzx eax, BYTE PTR [rdi]
  mov edx, 255
  sub edx, eax
  cmp ecx, edx
  jbe @1
  mov ecx, edx
@1:
  add [rdi], cl
  inc rsi
  lea rdi, [rdi+rax+1]
  cld
  rep movsb
end;

procedure _SAppendC(dst: Pointer; c: Char); assembler;
asm
  mov rdi, dst
  movzx eax, BYTE PTR [rdi]
  cmp eax, 255
  je @1
  inc eax
  mov [rdi], al
  mov cl, c
  mov [rdi+rax], cl
@1:
end;

procedure _SFromArr(dst, src: Pointer; n: LongInt); assembler;
asm
  mov rsi, src
  mov rdi, dst
  mov ecx, n
  cmp ecx, 255
  jbe @1
  mov ecx, 255
@1:
  mov [rdi], cl
  inc rdi
  cld
  rep movsb
end;

function _SCmp(a, b: Pointer): LongInt; assembler;
asm
  mov rsi, a
  mov rdi, b
  movzx eax, BYTE PTR [rsi]
  movzx edx, BYTE PTR [rdi]
  mov ecx, eax
  cmp ecx, edx
  jbe @1
  mov ecx, edx
@1:
  sub eax, edx
  mov @Result, eax
  test ecx, ecx
  jz @3
@2:
  inc rsi
  inc rdi
  movzx eax, BYTE PTR [rsi]
  movzx edx, BYTE PTR [rdi]
  sub eax, edx
  jnz @4
  dec ecx
  jnz @2
  jmp @3
@4:
  mov @Result, eax
@3:
end;

procedure _Move(src, dst: Pointer; n: Int64); assembler;
asm
  mov rsi, src
  mov rdi, dst
  mov rcx, n
  test rcx, rcx
  jle @2
  cmp rdi, rsi
  jbe @1
  lea rax, [rsi+rcx]
  cmp rdi, rax
  jae @1
  lea rsi, [rsi+rcx-1]
  lea rdi, [rdi+rcx-1]
  std
  rep movsb
  cld
  jmp @2
@1:
  cld
  rep movsb
@2:
end;

procedure _Fill(dst: Pointer; n: Int64; v: Byte); assembler;
asm
  mov rdi, dst
  mov rcx, n
  mov al, v
  test rcx, rcx
  jle @1
  cld
  rep stosb
@1:
end;

procedure Move(var src; var dst; n: LongInt);
begin _Move(@src, @dst, n); end;

procedure Halt_(n: LongInt); forward;
function Copy(const s: string; i, n: LongInt): string; forward;
function UpCase(c: Char): Char; forward;

procedure _PutBuf(var f: Text; p: Pointer; n: LongInt); forward;
procedure _WStr(var f: Text; const s: string; w: LongInt); forward;
procedure _WLn(var f: Text); forward;
procedure _Flush(var f: Text); forward;

function _FmtInt(v: Int64): string;
var s: string[24]; i: Integer; neg: Boolean; b: array[1..24] of Char;
begin
  neg := v < 0;  i := 25;
  if not neg then v := -v;
  repeat
    Dec(i);  b[i] := Chr(48 - v mod 10);  v := v div 10;
  until v = 0;
  if neg then begin Dec(i); b[i] := '-'; end;
  s[0] := Chr(25 - i);
  _Move(@b[i], @s[1], 25 - i);
  _FmtInt := s;
end;

procedure _RunErr(code, line: LongInt);
begin
  ErrorAddr := Pointer(1);
  _ErrLine := line;
  if code = 202 then ExitProc := nil;
  Halt_(code);
end;

procedure RunError(code: LongInt);
begin _RunErr(code, _Line); end;

procedure _IOChk(line: LongInt);
begin if InOutRes <> 0 then _RunErr(InOutRes, line); end;

function IOResult: Integer;
begin IOResult := InOutRes; InOutRes := 0; end;

function _Veh(p: Pointer): LongInt;
type PP = ^Pointer; PL = ^LongInt;
var c, r: LongInt;
begin
  c := PL(PP(p)^)^;  r := 0;
  if c = LongInt($C0000005) then r := 216
  else if c = LongInt($C0000094) then r := 200
  else if c = LongInt($C0000095) then r := 215
  else if c = LongInt($C00000FD) then r := 202
  else if (c = LongInt($C0000091)) then r := 205
  else if (c = LongInt($C0000090)) or (c = LongInt($C00002B4)) or (c = LongInt($C00002B5)) then r := 207;
  if r <> 0 then _RunErr(r, 0);
  _Veh := 0;
end;

procedure _FpInit; assembler;
var c: LongInt;
asm
  fninit
  mov c, 1B00h
)~~",
R"~~(  ldmxcsr c
end;

procedure _OpenStd(var f: Text; n: LongInt; m: Word);
var md: LongInt;
begin
  with _TextRec(f) do begin
    Handle := GetStdHandle(n);  Mode := m;
    Con := GetConsoleMode(Handle, @md) <> 0;
  end;
end;

procedure _Init;
var g: LongInt; p: Pointer;
begin
  _FpInit;
  g := 65536;
  if SetThreadStackGuarantee(@g) = 0 then ;
  p := AddVectoredExceptionHandler(1, @_Veh);
  _OpenStd(Input, -10, fmInput);
  _OpenStd(Output, -11, fmOutput);
  if _TextRec(Output).Con then begin
    _OldCP := GetConsoleOutputCP;
    g := SetConsoleOutputCP(437);
  end;
end;

procedure Halt_(n: LongInt);
type TProc = procedure;
var g: LongInt; p: TProc;
begin
  ExitCode := n;
  while ExitProc <> nil do begin
    Pointer(p) := ExitProc;
    ExitProc := nil;
    p;
  end;
  _Flush(Output);
  if ErrorAddr <> nil then begin
    InOutRes := 0;
    _WStr(Output, 'Runtime error ', 0);  _WStr(Output, _FmtInt(ExitCode), 0);
    if _ErrLine > 0 then begin _WStr(Output, ' at line ', 0); _WStr(Output, _FmtInt(_ErrLine and $FFFFF), 0); end;
    if _ErrLine shr 20 > 0 then begin _WStr(Output, ' of ', 0); _WStr(Output, _Files^[_ErrLine shr 20]^, 0); end;
    _WStr(Output, '.', 0);  _WLn(Output);
    _Flush(Output);
  end;
  if _OldCP <> 0 then g := SetConsoleOutputCP(_OldCP);
  ExitProcess(ExitCode);
end;

{ ---- text files ---- }

procedure _Flush(var f: Text);
var n: LongInt;
begin
  with _TextRec(f) do
    if (Mode = fmOutput) and (BPos > 0) then begin
      if WriteFile(Handle, @Buf, BPos, @n, nil) = 0 then InOutRes := 101;
      BPos := 0;
    end;
end;

procedure Flush(var f: Text);
begin _Flush(f); end;

procedure _PutBuf(var f: Text; p: Pointer; n: LongInt);
var k: LongInt;
begin
  if InOutRes <> 0 then Exit;
  with _TextRec(f) do begin
    if Mode <> fmOutput then begin
      if Mode = fmInput then InOutRes := 105 else InOutRes := 103;
      Exit;
    end;
    while n > 0 do begin
      if BPos = 4096 then _Flush(f);
      k := 4096 - BPos;
      if k > n then k := n;
      _Move(p, @Buf[BPos], k);
      BPos := BPos + k;  n := n - k;
      p := Pointer(Int64(p) + k);
    end;
  end;
end;

procedure _WStr(var f: Text; const s: string; w: LongInt);
var b: string;
begin
  w := w - Length(s);
  while w > 0 do begin
    b := '                ';
    if w < 16 then b[0] := Chr(w);
    _PutBuf(f, @b[1], Length(b));
    w := w - 16;
  end;
  _PutBuf(f, @s[1], Length(s));
end;

procedure _WInt(var f: Text; v: Int64; w: LongInt);
begin _WStr(f, _FmtInt(v), w); end;

procedure _WChar(var f: Text; c: Char; w: LongInt);
begin
  if w > 1 then _WStr(f, c, w) else _PutBuf(f, @c, 1);
end;

function _FmtBool(b: Boolean): string;
begin if b then _FmtBool := 'TRUE' else _FmtBool := 'FALSE'; end;

procedure _WBool(var f: Text; b: Boolean; w: LongInt);
begin _WStr(f, _FmtBool(b), w); end;

procedure _WLn(var f: Text);
var c: array[0..1] of Char;
begin
  c[0] := #13; c[1] := #10;
  _PutBuf(f, @c, 2);
end;

procedure _WEnd(var f: Text);
begin
  if _TextRec(f).Con then begin
    if @f <> @Output then _Flush(Output);
    _Flush(f);
  end;
end;

{ x * 10^e, rounded to an integer, in 80-bit arithmetic }
function _Scale(x: Double; e: LongInt): Int64; assembler;
var t: LongInt;
asm
  fld x
  fld1
  mov t, 10
  fild t
  mov ecx, e
  test ecx, ecx
  jns @1
  neg ecx
@1:
  test ecx, 1
  jz @2
  fmul st(1), st(0)
@2:
  fmul st(0), st(0)
  shr ecx, 1
  jnz @1
  fstp st(0)
  cmp e, 0
  jl @3
  fmulp st(1), st(0)
  jmp @4
@3:
  fdivp st(1), st(0)
@4:
  mov t, 3F000000h
  fadd t
  fisttp @Result
end;

{ m * 10^e }
function _FromDec(m: Int64; e: LongInt): Double; assembler;
var t: LongInt;
asm
  fild m
  fld1
  mov t, 10
  fild t
  mov ecx, e
  test ecx, ecx
  jns @1
  neg ecx
@1:
  test ecx, 1
  jz @2
  fmul st(1), st(0)
@2:
  fmul st(0), st(0)
  shr ecx, 1
  jnz @1
  fstp st(0)
  cmp e, 0
  jl @3
  fmulp st(1), st(0)
  jmp @4
@3:
  fdivp st(1), st(0)
@4:
  fstp @Result
end;

function _Log10(x: Double): Double; assembler;
asm
  fldlg2
  fld x
  fyl2x
  fstp @Result
end;

function _FmtReal(x: Double; w, d: LongInt): string;
var s, r: string; e, dd, nd, i: LongInt; m: Int64; neg: Boolean; lg: Double;
begin
  if (Int64(x) shr 52) and 2047 = 2047 then begin
    if Int64(x) and $FFFFFFFFFFFFF <> 0 then _FmtReal := 'NAN'
    else if Int64(x) < 0 then _FmtReal := '-INF' else _FmtReal := 'INF';
    Exit;
  end;
  neg := x < 0;  x := Abs(x);  e := 0;
  if x > 0 then begin
    lg := _Log10(x);
    e := _Trunc64(lg);
    if lg < e then Dec(e);
  end;
  if d >= 0 then begin
    dd := 16 - e;
    if dd > d then dd := d;
    m := _Scale(x, dd);
    s := _FmtInt(m);
    while dd < 0 do begin s := s + '0'; Inc(dd); end;
    while Length(s) < dd + 1 do s := '0' + s;
    if d > 0 then begin
      r := Copy(s, Length(s) - dd + 1, dd);
      s := Copy(s, 1, Length(s) - dd) + '.' + r;
      for i := dd + 1 to d do s := s + '0';
    end;
    if neg then s := '-' + s;
  end else begin
    nd := w - 7;
    if nd < 1 then nd := 1;
    if nd > 14 then nd := 14;
    m := 0;
    if x > 0 then begin
      m := _Scale(x, nd - e);
      s := _FmtInt(m);
      if Length(s) <> nd + 1 then begin
        if Length(s) > nd + 1 then Inc(e) else Dec(e);
        m := _Scale(x, nd - e);
      end;
    end;
    s := _FmtInt(m);
    while Length(s) < nd + 1 do s := s + '0';
    if neg then r := '-' else r := ' ';
    r := r + s[1] + '.' + Copy(s, 2, nd) + 'E';
    if e < 0 then begin r := r + '-'; e := -e; end else r := r + '+';
    if e < 10 then r := r + '0';
    s := r + _FmtInt(e);
  end;
  _FmtReal := s;
end;

procedure _WReal(var f: Text; x: Double; w, d: LongInt);
begin _WStr(f, _FmtReal(x, w, d), w); end;

function _Pad(const s: string; w: LongInt): string;
var r: string;
begin
  r := s;
  while (Length(r) < w) and (Length(r) < 255) do r := ' ' + r;
  _Pad := r;
end;

function _Fill4(var f: Text): Boolean;   { make sure a char is buffered }
var n: LongInt;
begin
  _Fill4 := False;
  with _TextRec(f) do begin
    if Mode <> fmInput then begin
      if InOutRes = 0 then
)~~",
R"~~(        if Mode = fmOutput then InOutRes := 104 else InOutRes := 103;
      Exit;
    end;
    if (BPos >= BLen) and not AtEnd then begin
      if @f = @Input then _Flush(Output);
      n := 0;
      if ReadFile(Handle, @Buf, 4096, @n, nil) = 0 then n := 0;
      BPos := 0;  BLen := n;
      if n = 0 then AtEnd := not Con;
    end;
    _Fill4 := (BPos < BLen) and (Buf[BPos] <> _EOF);
  end;
end;

function _Peek(var f: Text): Char;
begin
  if _Fill4(f) then with _TextRec(f) do _Peek := Buf[BPos] else _Peek := _EOF;
end;

function _RChar(var f: Text): Char;
begin
  if _Fill4(f) then
    with _TextRec(f) do begin _RChar := Buf[BPos]; Inc(BPos); end
  else _RChar := _EOF;
end;

function Eof_(var f: Text): Boolean;
begin Eof_ := not _Fill4(f); end;

function Eoln_(var f: Text): Boolean;
var c: Char;
begin c := _Peek(f); Eoln_ := (c = #13) or (c = #10) or (c = _EOF); end;

function SeekEof_(var f: Text): Boolean;
var c: Char;
begin
  while _Fill4(f) and (_Peek(f) <= ' ') do c := _RChar(f);
  SeekEof_ := not _Fill4(f);
end;

function SeekEoln_(var f: Text): Boolean;
var c: Char;
begin
  while (_Peek(f) = ' ') or (_Peek(f) = #9) do c := _RChar(f);
  SeekEoln_ := Eoln_(f);
end;

procedure _RLn(var f: Text);
var c: Char;
begin
  if InOutRes <> 0 then Exit;
  repeat c := _RChar(f) until (c = #10) or (c = #13) or (c = _EOF);
  if c = #13 then if _Peek(f) = #10 then c := _RChar(f);
end;

function _RStr(var f: Text; max: LongInt): string;
var s: string; n: LongInt; c: Char;
begin
  n := 0;
  while (n < max) and not Eoln_(f) do begin
    Inc(n);  s[n] := _RChar(f);
  end;
  s[0] := Chr(n);
  _RStr := s;
end;

function _RTok(var f: Text): string;
var s: string; c: Char;
begin
  s := '';
  while _Fill4(f) and (_Peek(f) <= ' ') do c := _RChar(f);
  while _Fill4(f) and (_Peek(f) > ' ') do s := s + _RChar(f);
  _RTok := s;
end;

function _ValInt(const s: string; lo, hi: Int64): Int64;
var i, n, d: LongInt; neg: Boolean; v, base: Int64; c: Char;
begin
  _ValInt := 0;  i := 1;  n := Length(s);  neg := False;  v := 0;  base := 10;
  while (i <= n) and (s[i] = ' ') do Inc(i);
  if i <= n then
    if (s[i] = '-') or (s[i] = '+') then begin neg := s[i] = '-'; Inc(i); end;
  if i <= n then
    if s[i] = '$' then begin base := 16; Inc(i); end;
  _ValCode := i;
  if i > n then Exit;
  while i <= n do begin
    _ValCode := i;
    c := UpCase(s[i]);
    if (c >= '0') and (c <= '9') then d := Ord(c) - 48
    else if (base = 16) and (c >= 'A') and (c <= 'F') then d := Ord(c) - 55
    else Exit;
    if v > (9223372036854775807 - d) div base then Exit;
    v := v * base + d;
    Inc(i);
  end;
  if neg then v := -v;
  if (base = 16) and (v > hi) and (v <= 2 * hi + 1) and (lo < 0) then v := v - 2 * hi - 2;
  if (v < lo) or (v > hi) then Exit;
  _ValCode := 0;
  _ValInt := v;
end;

function _ValReal(const s: string): Double;
var i, n, e, x, digs: LongInt; neg, eneg, any: Boolean; m: Int64;
begin
  _ValReal := 0;  i := 1;  n := Length(s);  neg := False;  m := 0;  e := 0;  any := False;
  digs := 0;
  while (i <= n) and (s[i] = ' ') do Inc(i);
  if i <= n then
    if (s[i] = '-') or (s[i] = '+') then begin neg := s[i] = '-'; Inc(i); end;
  while (i <= n) and (s[i] >= '0') and (s[i] <= '9') do begin
    any := True;
    if digs < 18 then begin m := m * 10 + Ord(s[i]) - 48; if m > 0 then Inc(digs); end else Inc(e);
    Inc(i);
  end;
  if (i <= n) and (s[i] = '.') then begin
    Inc(i);
    while (i <= n) and (s[i] >= '0') and (s[i] <= '9') do begin
      any := True;
      if digs < 18 then begin m := m * 10 + Ord(s[i]) - 48; if m > 0 then Inc(digs); Dec(e); end;
      Inc(i);
    end;
  end;
  _ValCode := i;
  if not any then Exit;
  if (i <= n) and (UpCase(s[i]) = 'E') then begin
    Inc(i);  eneg := False;
    if (i <= n) and ((s[i] = '-') or (s[i] = '+')) then begin eneg := s[i] = '-'; Inc(i); end;
    _ValCode := i;
    if (i > n) or (s[i] < '0') or (s[i] > '9') then Exit;
    x := 0;
    while (i <= n) and (s[i] >= '0') and (s[i] <= '9') do begin
      if x < 10000 then x := x * 10 + Ord(s[i]) - 48;
      Inc(i);
    end;
    if eneg then e := e - x else e := e + x;
  end;
  _ValCode := i;
  if i <= n then Exit;
  if (m <> 0) and (e + digs > 309) then Exit;
  _ValCode := 0;
  if neg then m := -m;
  if e < -400 then m := 0;
  if m <> 0 then _ValReal := _FromDec(m, e);
end;

function _RInt(var f: Text; lo, hi: Int64): Int64;
var s: string;
begin
  _RInt := 0;
  s := _RTok(f);
  if (InOutRes <> 0) or (s = '') then Exit;
  _RInt := _ValInt(s, lo, hi);
  if _ValCode <> 0 then InOutRes := 106;
end;

function _RReal(var f: Text): Double;
var s: string;
begin
  _RReal := 0;
  s := _RTok(f);
  if (InOutRes <> 0) or (s = '') then Exit;
  _RReal := _ValReal(s);
  if _ValCode <> 0 then InOutRes := 106;
end;

function _CStr(const s: string; k: Integer): Pointer;
begin
  _Move(@s[1], @_CBuf[k, 0], Length(s));
  if Length(s) < 255 then _CBuf[k, Length(s)] := #0 else _CBuf[k, 255] := #0;
  _CStr := @_CBuf[k];
end;

procedure _IOErr;
var e: LongInt;
begin
  e := GetLastError;
  if (e = 2) or (e = 3) or (e = 4) or (e = 5) then InOutRes := e
  else if (e = 32) or (e = 80) or (e = 183) then InOutRes := 5
  else if e = 123 then InOutRes := 2
  else InOutRes := 100;
end;

procedure Assign(var f: Text; const name: string);
begin
  with _TextRec(f) do begin Mode := fmClosed; FName := name; BPos := 0; BLen := 0; end;
end;

procedure Close(var f: Text);
begin
  if InOutRes <> 0 then Exit;
  with _TextRec(f) do begin
    if (Mode <> fmInput) and (Mode <> fmOutput) then begin InOutRes := 103; Exit; end;
    _Flush(f);
    if FName <> '' then if CloseHandle(Handle) = 0 then _IOErr;
    Mode := fmClosed;
  end;
end;

procedure _Open(var f: Text; acc: Int64; disp: LongInt; m: Word);
begin
  if InOutRes <> 0 then Exit;
  with _TextRec(f) do begin
    if (Mode = fmInput) or (Mode = fmOutput) then Close(f);
    if Mode <> fmClosed then begin InOutRes := 102; Exit; end;
    BPos := 0;  BLen := 0;  AtEnd := False;  Con := False;
)~~",
R"~~(    if FName = '' then begin
      if m = fmInput then _OpenStd(f, -10, m)
      else begin _Flush(Output); _OpenStd(f, -11, m); Con := True; end;
      Exit;
    end;
    Handle := CreateFileA(_CStr(FName, 0), acc, 1, nil, disp, 128, 0);
    if Handle = -1 then _IOErr else Mode := m;
  end;
end;

procedure Reset(var f: Text);
begin _Open(f, $0080000000, 3, fmInput); end;
procedure Rewrite(var f: Text);
begin _Open(f, $40000000, 2, fmOutput); end;
procedure Append(var f: Text);
var n: LongInt;
begin
  _Open(f, $40000000, 3, fmOutput);
  if InOutRes = 0 then n := SetFilePointer(_TextRec(f).Handle, 0, nil, 2);
end;
procedure Erase(var f: Text);
begin if InOutRes = 0 then if DeleteFileA(_CStr(_TextRec(f).FName, 0)) = 0 then _IOErr; end;
procedure Rename(var f: Text; const n: string);
begin
  if InOutRes <> 0 then Exit;
  if MoveFileA(_CStr(_TextRec(f).FName, 0), _CStr(n, 1)) = 0 then _IOErr
  else _TextRec(f).FName := n;
end;

{ ---- strings ---- }

function UpCase(c: Char): Char;
begin if (c >= 'a') and (c <= 'z') then UpCase := Chr(Ord(c) - 32) else UpCase := c; end;

function Copy(const s: string; i, n: LongInt): string;
var r: string;
begin
  if i < 1 then i := 1;
  if n > Length(s) - i + 1 then n := Length(s) - i + 1;
  if n < 0 then n := 0;
  r[0] := Chr(n);
  _Move(@s[i], @r[1], n);
  Copy := r;
end;

function Pos(const t, s: string): LongInt;
var i, j, n: LongInt;
begin
  Pos := 0;  n := Length(t);
  if n = 0 then Exit;
  for i := 1 to Length(s) - n + 1 do
    if s[i] = t[1] then begin
      j := 2;
      while (j <= n) and (s[i + j - 1] = t[j]) do Inc(j);
      if j > n then begin Pos := i; Exit; end;
    end;
end;

procedure Delete(var sv; i, n: LongInt);
var len: LongInt; p: _PB;
begin
  p := @sv;  len := p^[0];
  if (n <= 0) or (i < 1) or (i > len) then Exit;
  if n > len - i + 1 then n := len - i + 1;
  _Move(@p^[i + n], @p^[i], len - i - n + 1);
  p^[0] := len - n;
end;

procedure _Insert(const t: string; var sv; i, max: LongInt);
var r: string; p: _PB;
begin
  p := @sv;
  if i < 1 then i := 1;
  if i > p^[0] + 1 then i := p^[0] + 1;
  r := Copy(string(sv), 1, i - 1) + t + Copy(string(sv), i, 255);
  _SAssign(p, @r, max);
end;

{ ---- numbers ---- }

function _Trunc(x: Double): LongInt;
begin
  if Abs(x) >= 2147483648.0 then RunError(207);
  _Trunc := _Trunc64(x);
end;

function _Round(x: Double): LongInt;
var t: Int64;
begin
  if Abs(x) >= 2147483647.5 then RunError(207);
  t := _Trunc64(x);
  if x - t >= 0.5 then Inc(t) else if t - x >= 0.5 then Dec(t);
  _Round := t;
end;

function Int(x: Double): Double;
begin if Abs(x) < 4.5E15 then Int := _Trunc64(x) else Int := x; end;
function Frac(x: Double): Double;
begin Frac := x - Int(x); end;

function _Sqrt(x: Double): Double; assembler;
asm
  sqrtsd xmm0, x
  movsd @Result, xmm0
end;
function Sqrt(x: Double): Double;
begin if x < 0 then RunError(207); Sqrt := _Sqrt(x); end;
function Sin(x: Double): Double; assembler;
asm
  fld x
  fsin
  fstp @Result
end;
function Cos(x: Double): Double; assembler;
asm
  fld x
  fcos
  fstp @Result
end;
function ArcTan(x: Double): Double; assembler;
asm
  fld x
  fld1
  fpatan
  fstp @Result
end;
function _Ln(x: Double): Double; assembler;
asm
  fldln2
  fld x
  fyl2x
  fstp @Result
end;
function Ln(x: Double): Double;
begin if x <= 0 then RunError(207); Ln := _Ln(x); end;
function _Exp(x: Double): Double; assembler;
asm
  fld x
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
  fstp @Result
end;
function Exp(x: Double): Double;
begin if x > 709.78 then RunError(205); Exp := _Exp(x); end;

procedure Randomize;
begin RandSeed := GetTickCount; end;
function _NextRand: Int64;
begin
  RandSeed := RandSeed * $08088405 + 1;
  _NextRand := RandSeed and $0FFFFFFFF;
end;
function _RandI(n: LongInt): LongInt;
begin if n <= 0 then _RandI := 0 else _RandI := (_NextRand * n) shr 32; end;
function _RandR: Double;
begin _RandR := _NextRand / 4294967296.0; end;

{ ---- heap ---- }

function _GetMem(n: Int64): Pointer;
var p: Pointer;
begin
  p := HeapAlloc(GetProcessHeap, 0, n);
  if p = nil then RunError(203);
  _GetMem := p;
end;
procedure _FreeMem(p: Pointer);
begin
  if p = nil then RunError(204);
  if HeapFree(GetProcessHeap, 0, p) = 0 then RunError(204);
end;
function MemAvail: LongInt;
begin MemAvail := MaxLongInt; end;
function MaxAvail: LongInt;
begin MaxAvail := MaxLongInt; end;

{ ---- sets ---- }

procedure _SetRange(p: _PB; a, b: LongInt);
var i: LongInt;
begin
  if a < 0 then a := 0;
  if b > 255 then b := 255;
  for i := a to b do p^[i shr 3] := p^[i shr 3] or (1 shl (i and 7));
end;
function _SetEq(a, b: _PB): Boolean;
var i: LongInt;
begin
  _SetEq := True;
  for i := 0 to 31 do if a^[i] <> b^[i] then _SetEq := False;
end;
function _SetLE(a, b: _PB): Boolean;
var i: LongInt;
begin
  _SetLE := True;
  for i := 0 to 31 do if a^[i] and not b^[i] <> 0 then _SetLE := False;
end;

{ ---- command line ---- }

function _Param(want: LongInt; var cnt: LongInt): string;
var p: _PB; i, n: LongInt; s: string; q: Boolean;
begin
  p := GetCommandLineA;  i := 0;  n := -1;  _Param := '';
  repeat
    while (p^[i] = 32) or (p^[i] = 9) do Inc(i);
    if p^[i] = 0 then begin cnt := n; Exit; end;
    s := '';  q := False;
    while (p^[i] <> 0) and (q or ((p^[i] <> 32) and (p^[i] <> 9))) do begin
      if p^[i] = 34 then q := not q else s := s + Chr(p^[i]);
      Inc(i);
    end;
    Inc(n);
    if n = want then begin _Param := s; Exit; end;
  until False;
end;
function ParamCount: LongInt;
var n: LongInt; s: string;
begin s := _Param(-5, n); ParamCount := n; end;
function ParamStr(i: LongInt): string;
var n: LongInt;
begin ParamStr := _Param(i, n); end;
)~~",
nullptr };

extern const char* const kCrtSrc[] = {
R"~~(const
  Black = 0; Blue = 1; Green = 2; Cyan = 3; Red = 4; Magenta = 5; Brown = 6;
  LightGray = 7; DarkGray = 8; LightBlue = 9; LightGreen = 10; LightCyan = 11;
  LightRed = 12; LightMagenta = 13; Yellow = 14; White = 15; Blink = 128;
  BW40 = 0; CO40 = 1; BW80 = 2; CO80 = 3; Mono = 7; Font8x8 = 256;
type
  _Info = record
    SX, SY, CX, CY: Integer; Attr: Word; L, T, R, B, MX, MY: Integer;
  end;
  _Rec = record
    Kind, Pad1: Word; Down: LongInt; Rep, VK, Scan: Word;
    Ch, Pad2: Char; Ctl: LongInt;
  end;
var
  _Ext: Integer;
const
  TextAttr: Byte = 7;
  LastMode: Word = CO80;
  CheckBreak: Boolean = True;

function GetConsoleScreenBufferInfo(h: Int64; p: Pointer): LongInt; external 'kernel32.dll';
function SetConsoleCursorPosition(h: Int64; c: LongInt): LongInt; external 'kernel32.dll';
function SetConsoleTextAttribute(h: Int64; a: LongInt): LongInt; external 'kernel32.dll';
function FillConsoleOutputCharacterA(h: Int64; c: Char; n, at: LongInt; w: Pointer): LongInt; external 'kernel32.dll';
function FillConsoleOutputAttribute(h: Int64; a, n, at: LongInt; w: Pointer): LongInt; external 'kernel32.dll';
function PeekConsoleInputA(h: Int64; p: Pointer; n: LongInt; r: Pointer): LongInt; external 'kernel32.dll';
function ReadConsoleInputA(h: Int64; p: Pointer; n: LongInt; r: Pointer): LongInt; external 'kernel32.dll';
procedure Sleep(n: LongInt); external 'kernel32.dll';

procedure _Get(var i: _Info);
begin
  _Flush(Output);
  if GetConsoleScreenBufferInfo(_TextRec(Output).Handle, @i) = 0 then begin
    i.CX := 0; i.CY := 0; i.L := 0; i.T := 0; i.R := 79; i.B := 24; i.SX := 80;
  end;
end;
function _XY(x, y: LongInt): LongInt;
begin _XY := (y shl 16) or (x and $FFFF); end;

procedure GotoXY(x, y: LongInt);
var i: _Info; r: LongInt;
begin
  _Get(i);
  if (x < 1) or (y < 1) or (x > i.R - i.L + 1) or (y > i.B - i.T + 1) then Exit;
  r := SetConsoleCursorPosition(_TextRec(Output).Handle, _XY(i.L + x - 1, i.T + y - 1));
end;
function WhereX: LongInt;
var i: _Info;
begin _Get(i); WhereX := i.CX - i.L + 1; end;
function WhereY: LongInt;
var i: _Info;
begin _Get(i); WhereY := i.CY - i.T + 1; end;

procedure _Attr;
var r: LongInt;
begin
  _Flush(Output);
  r := SetConsoleTextAttribute(_TextRec(Output).Handle, TextAttr and 127);
end;
procedure TextColor(c: LongInt);
begin TextAttr := (TextAttr and $70) or (c and 15); _Attr; end;
procedure TextBackground(c: LongInt);
begin TextAttr := (TextAttr and $8F) or ((c and 7) shl 4); _Attr; end;
procedure NormVideo;
begin TextAttr := 7; _Attr; end;
procedure HighVideo;
begin TextAttr := TextAttr or 8; _Attr; end;
procedure LowVideo;
begin TextAttr := TextAttr and $F7; _Attr; end;

procedure _Blank(x, y, n: LongInt);
var w, r: LongInt;
begin
  r := FillConsoleOutputCharacterA(_TextRec(Output).Handle, ' ', n, _XY(x, y), @w);
  r := FillConsoleOutputAttribute(_TextRec(Output).Handle, TextAttr and 127, n, _XY(x, y), @w);
end;
procedure ClrScr;
var i: _Info; y: LongInt;
begin
  _Get(i);
  for y := i.T to i.B do _Blank(i.L, y, i.R - i.L + 1);
  _Attr;
  GotoXY(1, 1);
end;
procedure ClrEol;
var i: _Info;
begin _Get(i); _Blank(i.CX, i.CY, i.R - i.CX + 1); end;
procedure TextMode(m: LongInt);
begin TextAttr := 7; ClrScr; end;
procedure Delay(ms: LongInt);
begin _Flush(Output); Sleep(ms); end;
procedure Sound(hz: LongInt);
begin end;
procedure NoSound;
begin end;

function _IsKey(var k: _Rec): Boolean;
begin
  _IsKey := (k.Kind = 1) and (k.Down <> 0) and
    ((k.Ch <> #0) or ((k.VK >= 33) and (k.VK <= 40)) or (k.VK = 45) or (k.VK = 46) or
     ((k.VK >= 112) and (k.VK <= 123)));
end;
function KeyPressed: Boolean;
var k: _Rec; n, r: LongInt;
begin
  _Flush(Output);
  KeyPressed := False;
  if _Ext <> 0 then begin KeyPressed := True; Exit; end;
  if not _TextRec(Input).Con then begin KeyPressed := _Fill4(Input); Exit; end;
  repeat
    n := 0;
    r := PeekConsoleInputA(_TextRec(Input).Handle, @k, 1, @n);
    if (r = 0) or (n = 0) then Exit;
    if _IsKey(k) then begin KeyPressed := True; Exit; end;
    r := ReadConsoleInputA(_TextRec(Input).Handle, @k, 1, @n);
  until False;
end;
function ReadKey: Char;
var k: _Rec; n: LongInt;
begin
  _Flush(Output);
  if _Ext <> 0 then begin ReadKey := Chr(_Ext); _Ext := 0; Exit; end;
  if not _TextRec(Input).Con then begin ReadKey := _RChar(Input); Exit; end;
  repeat
    n := 0;
    if ReadConsoleInputA(_TextRec(Input).Handle, @k, 1, @n) = 0 then begin ReadKey := #27; Exit; end;
  until (n = 1) and _IsKey(k);
  if k.Ch = #0 then _Ext := k.Scan and 255;
  ReadKey := k.Ch;
end;
)~~",
nullptr };

extern const char* const kDosSrc[] = {
R"~~(type _ST = array[0..7] of Word;
procedure GetLocalTime(p: Pointer); external 'kernel32.dll';
procedure GetDate(var y, m, d, dow: Word);
var t: _ST;
begin GetLocalTime(@t); y := t[0]; m := t[1]; dow := t[2]; d := t[3]; end;
procedure GetTime(var h, m, s, hund: Word);
var t: _ST;
begin GetLocalTime(@t); h := t[4]; m := t[5]; s := t[6]; hund := t[7] div 10; end;
)~~",
nullptr };
