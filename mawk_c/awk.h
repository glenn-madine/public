// awk.h -- shared declarations for the GNU-awk-compatible interpreter.
//
// Target: Microsoft Visual C++ (C++17), also builds with any conforming
// compiler.  See README-less build notes in gnuawk.vcxproj / build.cmd.
#ifndef AWK_H_INCLUDED
#define AWK_H_INCLUDED

// Release information.  These sit inside the include guard like everything
// else, but each macro is #ifndef-guarded so a build can supply its own value
// on the command line (e.g. /DAWK_PROGNAME=\"gawk\") without editing this
// file.  main.cpp holds the matching constants.
#ifndef AWK_VERSION
#define AWK_VERSION "1.0.1"
#endif  // AWK_VERSION

#ifndef AWK_AUTHOR
#define AWK_AUTHOR "Glenn Madine"
#endif  // AWK_AUTHOR

// The program name printed in usage and diagnostics -- the progname, not a
// shell alias: it is what --version, --help and error messages show.
#ifndef AWK_PROGNAME
#define AWK_PROGNAME "mawk"
#endif  // AWK_PROGNAME

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include "regex.h"
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace awk {

// ------------------------------------------------------------------ errors
// Runtime failures carry a message; the others are control-flow signals.
struct AwkError {
    std::string msg;
};

// `next', `nextfile' and `exit' normally travel as a status code returned by
// Interp::exec().  Only when one of them happens inside a user function --
// where the function call sits in the middle of an expression -- is it thrown
// as one of these to get back out to the rule that is running.  `misuse' is
// the diagnostic used when the signal escapes to the top level.
struct Flow {
    const char* misuse;
    explicit Flow(const char* m) : misuse(m) {}
};

struct NextStmt : Flow {
    NextStmt() : Flow("'next' used in BEGIN or END") {}
};
struct NextFileStmt : Flow {
    NextFileStmt() : Flow("'nextfile' used in BEGIN or END") {}
};
struct ExitStmt {};  // the status itself is in Interp::exitCode_

// Statement outcome: how control leaves a statement.
enum class Ctl { Normal, Break, Continue, Next, NextFile, Return, Exit };

// ------------------------------------------------------------------ stack
// The interpreter runs on a thread with a large stack (see main.cpp).  Deep
// recursion -- user functions, deeply nested expressions -- is checked
// against that budget so it ends in an error message instead of a crash.
// stackInit() is called once, near the base of the thread that runs the
// program; a budget of 0 disables the check.
void stackInit(size_t budgetBytes);
void stackCheck();

// ------------------------------------------------------------------ values
// An awk value is a scalar that may have a string form, a numeric form, or
// both.  "strnum" (input data) has both when the text looks like a number,
// which is what makes `$1 == 10` compare numerically.
struct Value {
    double num = 0.0;
    std::string str;
    bool hasNum = true;  // uninitialised: hasNum && hasStr, num == 0, str == ""
    bool hasStr = true;

    static bool looksNumeric(const std::string& s);

    static Value Num(double d) {
        Value v;
        v.num = d;
        v.hasNum = true;
        v.hasStr = false;
        return v;
    }
    static Value Str(std::string s) {
        Value v;
        v.str = std::move(s);
        v.hasNum = false;
        v.hasStr = true;
        return v;
    }
    static Value StrNum(std::string s) {
        Value v;
        v.str = std::move(s);
        v.hasNum = looksNumeric(v.str);
        v.hasStr = true;
        v.num = v.hasNum ? std::strtod(v.str.c_str(), nullptr) : 0.0;
        return v;
    }
    static Value Uninit() { return Value(); }
};

// One FIELDWIDTHS designator: skip this many characters, then take `len' of
// them (-1 means everything left in the record).
struct FieldWidth {
    long skip;
    long len;
};

// A variable slot: either a scalar or an associative array (never both).
// Elements are cells too, so an array can hold arrays to any depth and the
// sub-array reached through a[i] is that very cell, not a copy of it.  Cells
// are always held by shared_ptr, so code that is working on one (a function
// parameter, a for-in loop, a builtin) keeps it alive even if the program
// deletes the array that contained it.
struct Cell {
    Value val;
    bool isArray = false;
    bool isScalar = false;  // used as a scalar; using it as an array is an error
    bool fresh = true;      // never read or assigned: typeof() says "untyped"
    std::map<std::string, std::shared_ptr<Cell> > arr;
};
using CellPtr = std::shared_ptr<Cell>;

// ------------------------------------------------------------------ tokens
enum Tok {
    T_EOF = 0,
    T_NL,
    T_NUM,
    T_STR,
    T_RE,
    T_NAME,
    T_BUILTIN,
    T_FUNC_NAME,
    T_BEGIN,
    T_END,
    T_BEGINFILE,
    T_ENDFILE,
    T_FUNCTION,
    T_IF,
    T_ELSE,
    T_WHILE,
    T_FOR,
    T_DO,
    T_SWITCH,
    T_CASE,
    T_DEFAULT,
    T_BREAK,
    T_CONTINUE,
    T_NEXT,
    T_NEXTFILE,
    T_EXIT,
    T_RETURN,
    T_DELETE,
    T_IN,
    T_GETLINE,
    T_PRINT,
    T_PRINTF,
    T_LBRACE,
    T_RBRACE,
    T_LPAREN,
    T_RPAREN,
    T_LBRACKET,
    T_RBRACKET,
    T_SEMI,
    T_COMMA,
    T_QUESTION,
    T_COLON,
    T_DOLLAR,
    T_ASSIGN,
    T_ADD_ASSIGN,
    T_SUB_ASSIGN,
    T_MUL_ASSIGN,
    T_DIV_ASSIGN,
    T_MOD_ASSIGN,
    T_POW_ASSIGN,
    T_OR,
    T_AND,
    T_NOT,
    T_MATCH,
    T_NOMATCH,
    T_LT,
    T_LE,
    T_GT,
    T_GE,
    T_EQ,
    T_NE,
    T_PLUS,
    T_MINUS,
    T_STAR,
    T_SLASH,
    T_PERCENT,
    T_CARET,
    T_INCR,
    T_DECR,
    T_APPEND,
    T_PIPE
};

struct Token {
    Tok type = T_EOF;
    std::string text;
    double num = 0.0;
    size_t end = 0;
    int line = 1;
    int endLine = 1;
};

bool isBuiltinName(const std::string& s);

// Decodes awk escape sequences (\n, \t, \\, \", \/, octal, \x hex) the way a
// string literal does.  Also used for -v and command-line assignments, which
// awk processes for escapes too.
std::string decodeEscapes(const std::string& raw);

class Lexer {
public:
    struct Mark {
        size_t pos;
        int line;
    };

    explicit Lexer(std::string src);

    // `primary` tells the scanner that a '/' here starts a regexp literal
    // rather than a division operator.  The parser knows the difference.
    const Token& peek(bool primary);
    void advance();
    Mark mark() const { return Mark{pos_, line_}; }
    void reset(Mark m) {
        pos_ = m.pos;
        line_ = m.line;
        cacheValid_ = false;
    }

private:
    Token scan(bool primary);
    void skipBlanks();

    std::string src_;
    size_t pos_ = 0;
    int line_ = 1;
    Token cache_;
    bool cacheValid_ = false;
    bool cachePrimary_ = false;
};

// ------------------------------------------------------------------ syntax tree
enum class ExprKind {
    Number,
    String,
    Regex,
    Var,
    Field,
    Index,
    In,
    Tuple,
    Call,
    Unary,
    Binary,
    Assign,
    Ternary,
    Concat,
    PreIncr,
    PostIncr,
    Getline
};

struct Expr;
using ExprPtr = std::unique_ptr<Expr>;

struct Expr {
    ExprKind kind;
    double num = 0.0;
    std::string str;  // literal text / name / function name
    std::vector<ExprPtr> kids;
    Tok op = T_EOF;
    int getlineKind = 0;  // 0 main input, 1 "< file", 2 "cmd |"
    ExprPtr arrBase;      // In: the array (a Var or an Index chain) being tested

    // Var only.  `slot' is the parameter index when the name is a parameter
    // of the function this expression belongs to, else -1 (a global).
    // `special' marks the globals whose reads or writes have side effects
    // (NF, FS, FPAT, FIELDWIDTHS) and so go through getVar()/setVar().
    // `global' caches the global's cell after the first use.
    int slot = -1;
    bool special = false;
    CellPtr global;

    explicit Expr(ExprKind k) : kind(k) {}
};

// The value of a constant in a switch/case label.
Value caseValue(const Expr* e);

enum class StmtKind {
    Block,
    ExprStmt,
    Print,
    Printf,
    If,
    While,
    DoWhile,
    For,
    ForIn,
    Break,
    Continue,
    Next,
    NextFile,
    Exit,
    Return,
    Delete,
    DeleteAll,
    Switch
};

struct Stmt;
using StmtPtr = std::unique_ptr<Stmt>;

struct Stmt {
    StmtKind kind;
    std::vector<StmtPtr> kids;
    std::vector<ExprPtr> exprs;  // ForIn: exprs[0] is the loop variable
    ExprPtr target;   // print/printf redirection destination
    std::string name;   // for-in variable, delete-whole-array name
    ExprPtr arrExpr;    // for-in array / delete target (a Var or Index chain)
    int redir = 0;      // 0, T_GT, T_APPEND, T_PIPE
    int line = 0;       // source line the statement starts on (0: not recorded)

    explicit Stmt(StmtKind k) : kind(k) {}
};

struct Rule {
    ExprPtr pat1;
    ExprPtr pat2;  // non-null for a range pattern
    StmtPtr action;
    int line = 0;  // source line of the pattern (or of BEGIN, END, ...)
};

struct Function {
    std::string name;
    std::vector<std::string> params;
    std::vector<bool> arrayParams;
    StmtPtr body;
};

struct Program {
    std::vector<Rule> begin;
    std::vector<Rule> end;
    std::vector<Rule> beginfile;
    std::vector<Rule> endfile;
    std::vector<Rule> main;
    std::map<std::string, Function> funcs;
};

Program parseProgram(const std::string& source);

// ------------------------------------------------------------------ platform
// File names, commands and the environment are UTF-8 strings everywhere in
// the interpreter; on Windows these convert to the wide-character APIs so
// non-ASCII names work.  Defined in interp.cpp.

// Reads a whole file into `out'; false when it cannot be opened, in which
// case `err' (when given) receives the system's message for the failure.
bool readWholeFile(const std::string& path, std::string& out, std::string* err = nullptr);

std::FILE* openFile(const std::string& path, const char* mode);
// Opens a file for reading; -1 on failure with `err' set.  `isDir' is set
// when the path names a directory (which is not opened).
int openReadFd(const std::string& path, std::string& err, bool& isDir);
long readFd(int fd, char* buf, size_t n);
void closeFd(int fd);
std::FILE* openPipe(const std::string& cmd, bool forWriting);
int closePipe(std::FILE* p);  // the command's exit status, awk-style
int runSystem(const std::string& cmd);
std::vector<std::string> environmentStrings();

// ------------------------------------------------------------------ interpreter
class Interp {
public:
    Interp();

    int run(const Program& prog, const std::vector<std::string>& operands,
            const std::vector<std::pair<std::string, std::string> >& assigns);

    // The name runtime diagnostics report.  main() sets it, so one run prints
    // the same progname in its usage, its --version and its error messages.
    void setProgName(const std::string& name) { progName_ = name; }
    // ARGV[0]: the name the interpreter was invoked by.
    void setArgv0(const std::string& name) { argv0_ = name; }

private:
    // An input source read incrementally, so records are processed as they
    // arrive (pipelines, `tail -f', interactive input) and memory stays
    // bounded by the longest record rather than the whole input.
    struct Reader {
        int fd = -1;
        std::FILE* pipe = nullptr;  // set for `cmd | getline'
        bool ownsFd = false;
        bool eof = false;
        std::string data;
        size_t pos = 0;
        int status = 0;  // a pipe's exit status, once it has been closed
        ~Reader();
    };
    using ReaderPtr = std::shared_ptr<Reader>;

    // A resolved assignment target, so `a[i++] += 1' evaluates i++ once.
    struct LRef {
        int kind = 0;  // 0: special variable by name, 1: cell, 2: field
        CellPtr cell;
        int field = 0;
        Expr* expr = nullptr;
    };

    const Program* prog_ = nullptr;
    std::string progName_ = AWK_PROGNAME;
    std::string argv0_ = "awk";

    std::map<std::string, CellPtr> globals_;
    std::vector<CellPtr> frame_;
    std::vector<std::string> frameNames_;

    // Cells of the built-in variables the interpreter itself reads all the
    // time; globals are never removed, so these stay valid.
    Cell* convfmt_ = nullptr;
    Cell* ofmt_ = nullptr;
    Cell* subsep_ = nullptr;
    Cell* ignorecase_ = nullptr;
    Cell* ofs_ = nullptr;
    Cell* ors_ = nullptr;
    Cell* rs_ = nullptr;
    Cell* rt_ = nullptr;
    Cell* nr_ = nullptr;
    Cell* fnr_ = nullptr;

    Value retVal_;       // set by `return', read by the caller
    int exitCode_ = 0;   // set by `exit expr'
    // Source line of the statement (or rule pattern) being run, so runtime
    // errors and warnings can say where they happened: "line 12: ...".
    // 0 when no program text is running (e.g. while opening the next file).
    int curLine_ = 0;

    std::string record_;
    std::vector<Value> fields_;  // 0-based; $1 is fields_[0]
    bool fieldsValid_ = true;
    bool recordSet_ = false;  // $0 has been set (a record read or assigned)

    // How a record splits into fields.  FS, FPAT and FIELDWIDTHS all describe
    // that, and whichever one the program assigned last wins; the choice and
    // its value are frozen when the record is read, so a later assignment
    // only affects the next record (or a new assignment to $0).
    enum class FieldSplit { FS, Fpat, Widths };
    struct SplitSpec {
        FieldSplit mode;
        std::string value;               // the FS or FPAT text
        std::vector<FieldWidth> widths;  // the parsed FIELDWIDTHS
        bool paragraph = false;          // RS == "": newline also separates
        SplitSpec() : mode(FieldSplit::FS), value(" ") {}
    };

    FieldSplit fieldMode_ = FieldSplit::FS;
    std::vector<FieldWidth> fieldWidths_;
    SplitSpec split_;

    // Position in ARGV for the main input.  ARGV and ARGC are re-read every
    // time a file is opened, so edits made by the program take effect.
    size_t argIdx_ = 1;
    bool openedInput_ = false;
    bool stdinRead_ = false;
    ReaderPtr current_;
    ReaderPtr stdin_;              // shared by main input and getline < "-"
    bool currentFailed_ = false;  // the open failed; BEGINFILE can still skip it

    std::map<std::string, std::FILE*> outFiles_;
    std::map<std::string, std::FILE*> outPipes_;
    std::map<std::string, ReaderPtr> inFiles_;

    // Keyed by (IGNORECASE, pattern): the same pattern compiles differently
    // depending on the flag, which the program can change at any time.
    // Bounded: a program that builds patterns from its input would otherwise
    // grow it by one entry per record.
    std::map<std::pair<bool, std::string>, std::shared_ptr<const Regex> > regexCache_;
    std::set<const Rule*> rangesActive_;

    std::mt19937 rng_;
    double prevSeed_ = 1.0;

    // --- variables and fields
    void initVars(const std::vector<std::string>& operands);
    Cell* cellFor(const std::string& name);
    Cell* findCell(const std::string& name);
    Cell* arrayFor(const std::string& name);
    const CellPtr& varCell(Expr* e);
    // Resolves a name or a chain of subscripts to its cell; see interp.cpp.
    CellPtr cellOf(Expr* e, bool makeArrays);
    CellPtr deleteBase(Expr* e);
    CellPtr peekCell(Expr* e);
    std::string cellLabel(Expr* e);
    Value readCell(Cell* c, Expr* where);
    void writeCell(Cell* c, const Value& v, Expr* where);
    std::string joinKey(const std::vector<ExprPtr>& kids, size_t from);
    Value getVar(const std::string& name);
    void setVar(const std::string& name, const Value& v);
    LRef resolveLvalue(Expr* lv);
    Value readRef(const LRef& r);
    void writeRef(const LRef& r, const Value& v);
    int fieldIndex(const Value& v);

    void ensureFields();
    void setRecord(const std::string& s);
    const std::string& getRecord() const { return record_; }
    Value getField(int i);
    void setField(int i, const Value& v);
    void rebuildRecord();

    // --- conversions
    std::string toStr(const Value& v);
    std::string outStr(const Value& v);
    double toNum(const Value& v);
    bool truth(const Value& v);
    bool ignoreCase();
    int compare(const Value& a, const Value& b);
    std::string subsep();

    // --- regular expressions
    std::shared_ptr<const Regex> compileRegex(const std::string& pat);
    bool regexTest(const std::string& pat, const std::string& s);
    std::string regexArgValue(Expr* e);
    // `seps', when given, receives (index, text) for each separator, the way
    // split()'s fourth argument reports them.  `nlSep' makes newline a
    // separator too (paragraph mode with a single-character FS).
    std::vector<std::string> splitString(const std::string& s, const std::string& fs,
                                         std::vector<std::pair<long, std::string> >* seps = nullptr,
                                         bool nlSep = false);
    // `seps', when given, receives the n+1 separators patsplit() reports.
    std::vector<std::string> splitFpat(const std::string& s, const std::string& pat,
                                       std::vector<std::string>* seps = nullptr);
    std::vector<std::string> splitWidths(const std::string& s, const std::vector<FieldWidth>& fw);
    // Rewrites the matches of `re' in `s': `which' is 0 for all matches or the
    // 1-based number of the single match to rewrite.  Returns how many matched.
    int replaceMatches(const Regex& re, const std::string& s, long long which,
                       const std::function<std::string(const RegexMatch&)>& repl,
                       std::string& out);
    int doSub(const std::string& pat, const std::string& repl, std::string& target, bool global);

    // --- evaluation
    Value eval(Expr* e);
    Ctl exec(Stmt* s);
    void assign(Expr* lv, const Value& v);
    Value callFunction(const std::string& name, const std::vector<ExprPtr>& args);
    Value invokeFunction(const Function& fn, const std::vector<Value>& values,
                         const std::vector<CellPtr>& refs);
    Value callBuiltin(const std::string& name, const std::vector<ExprPtr>& args);

    // An argument that has to be an array: a name or an element, never
    // something already holding a scalar.  The cell is created as an array.
    CellPtr arrayArg(Expr* e, const std::string& msg);

    // --- asort()/asorti()
    struct SortItem {
        std::string key;
        CellPtr cell;
    };
    enum SortMode { SortValType, SortValNum, SortValStr, SortIndStr, SortIndNum };
    Value sortArray(const std::string& name, const std::vector<ExprPtr>& args);
    int compareSortItems(const SortItem& a, const SortItem& b, SortMode mode);
    Value callSortCompare(const std::string& name, const SortItem& a, const SortItem& b);
    Value doGetline(Expr* e);

    // --- output
    void execPrint(Stmt* s);
    void execPrintf(Stmt* s);
    std::string formatPrintf(const std::vector<ExprPtr>& exprs);
    void writeOut(const std::string& s, int redir, const std::string& target);
    void flushAll();

    // --- input
    ReaderPtr stdinReader();
    bool fillReader(Reader& r);
    bool openNextInput();
    bool readRecord(Reader& r, std::string& out);
    bool nextMainRecord(std::string& out);
    void endCurrentFile();
    void mainLoop();
    Ctl runActions(const std::vector<Rule>& rules);
    void topLevel(Ctl c, const char* where);
    Ctl runRule(const Rule& r);

    // Writes "<progname>: <msg>" to stderr after flushing any pending output.
    void diag(const std::string& msg);
    // "line N: " for the statement being run, or "" when there is none.
    std::string lineTag() const;
    // A runtime warning: "<progname>: line N: warning: <msg>".
    void warn(const std::string& msg);

    void cleanup();
};

}  // namespace awk

#endif  // AWK_H_INCLUDED
