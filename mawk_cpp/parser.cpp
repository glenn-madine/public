// parser.cpp -- recursive-descent parser for awk.

#include "awk.h"

namespace awk {

namespace {

const char* tokName(Tok t) {
    switch (t) {
        case T_EOF: return "end of input";
        case T_NL: return "newline";
        case T_NUM: return "number";
        case T_STR: return "string";
        case T_RE: return "regexp";
        case T_NAME: return "name";
        case T_BUILTIN: return "built-in function";
        case T_FUNC_NAME: return "function name";
        case T_BEGIN: return "BEGIN";
        case T_END: return "END";
        case T_BEGINFILE: return "BEGINFILE";
        case T_ENDFILE: return "ENDFILE";
        case T_FUNCTION: return "function";
        case T_IF: return "if";
        case T_ELSE: return "else";
        case T_WHILE: return "while";
        case T_FOR: return "for";
        case T_DO: return "do";
        case T_SWITCH: return "switch";
        case T_CASE: return "case";
        case T_DEFAULT: return "default";
        case T_BREAK: return "break";
        case T_CONTINUE: return "continue";
        case T_NEXT: return "next";
        case T_NEXTFILE: return "nextfile";
        case T_EXIT: return "exit";
        case T_RETURN: return "return";
        case T_DELETE: return "delete";
        case T_IN: return "in";
        case T_GETLINE: return "getline";
        case T_PRINT: return "print";
        case T_PRINTF: return "printf";
        case T_LBRACE: return "{";
        case T_RBRACE: return "}";
        case T_LPAREN: return "(";
        case T_RPAREN: return ")";
        case T_LBRACKET: return "[";
        case T_RBRACKET: return "]";
        case T_SEMI: return ";";
        case T_COMMA: return ",";
        case T_QUESTION: return "?";
        case T_COLON: return ":";
        case T_DOLLAR: return "$";
        case T_ASSIGN: return "=";
        case T_ADD_ASSIGN: return "+=";
        case T_SUB_ASSIGN: return "-=";
        case T_MUL_ASSIGN: return "*=";
        case T_DIV_ASSIGN: return "/=";
        case T_MOD_ASSIGN: return "%=";
        case T_POW_ASSIGN: return "^=";
        case T_OR: return "||";
        case T_AND: return "&&";
        case T_NOT: return "!";
        case T_MATCH: return "~";
        case T_NOMATCH: return "!~";
        case T_LT: return "<";
        case T_LE: return "<=";
        case T_GT: return ">";
        case T_GE: return ">=";
        case T_EQ: return "==";
        case T_NE: return "!=";
        case T_PLUS: return "+";
        case T_MINUS: return "-";
        case T_STAR: return "*";
        case T_SLASH: return "/";
        case T_PERCENT: return "%";
        case T_CARET: return "^";
        case T_INCR: return "++";
        case T_DECR: return "--";
        case T_APPEND: return ">>";
        case T_PIPE: return "|";
    }
    return "token";
}

// A case label is a constant (optionally signed) or a regexp; anything else
// is rejected the way gawk rejects it.
bool isCaseConstant(const Expr* e) {
    if (!e) return false;
    if (e->kind == ExprKind::Number || e->kind == ExprKind::String ||
        e->kind == ExprKind::Regex)
        return true;
    return e->kind == ExprKind::Unary && (e->op == T_MINUS || e->op == T_PLUS) &&
           !e->kids.empty() && e->kids[0]->kind == ExprKind::Number;
}

std::string caseNumText(double d) {
    char buf[64];
    if (d == std::floor(d) && std::fabs(d) < 1e16)
        std::snprintf(buf, sizeof buf, "%.0f", d);
    else
        std::snprintf(buf, sizeof buf, "%.6g", d);
    return std::string(buf);
}

std::string caseText(const Value& v) { return v.hasStr ? v.str : caseNumText(v.num); }

// gawk reports duplicate case values; a numeric constant and a string that
// reads as the same number count as duplicates, "1" and "1.0" do not.
bool sameCase(const Value& a, const Value& b) {
    if (a.hasNum && b.hasNum) return a.num == b.num;
    return caseText(a) == caseText(b);
}

bool isAssignTok(Tok t) {
    return t == T_ASSIGN || t == T_ADD_ASSIGN || t == T_SUB_ASSIGN || t == T_MUL_ASSIGN ||
           t == T_DIV_ASSIGN || t == T_MOD_ASSIGN || t == T_POW_ASSIGN;
}

void collectArrayNames(Expr* e, const std::set<std::string>& params, std::set<std::string>& out);

// A parameter is used as an array when the root of a subscript chain is its
// name: `p[i]', `p[i][j]' and plain `p' all count.
void collectArrayName(Expr* e, const std::set<std::string>& params,
                      std::set<std::string>& out) {
    while (e && e->kind == ExprKind::Index) e = e->kids[0].get();
    if (e && e->kind == ExprKind::Var && params.count(e->str)) out.insert(e->str);
}

void collectArrayNamesStmt(Stmt* s, const std::set<std::string>& params,
                           std::set<std::string>& out) {
    if (!s) return;
    // `for (k in p[i])' and `delete p[i]' use p as an array.
    collectArrayName(s->arrExpr.get(), params, out);
    for (size_t i = 0; i < s->kids.size(); ++i) collectArrayNamesStmt(s->kids[i].get(), params, out);
    for (size_t i = 0; i < s->exprs.size(); ++i) collectArrayNames(s->exprs[i].get(), params, out);
    collectArrayNames(s->target.get(), params, out);
}

void collectArrayNames(Expr* e, const std::set<std::string>& params, std::set<std::string>& out) {
    if (!e) return;
    if (e->kind == ExprKind::Index) collectArrayName(e, params, out);
    if (e->kind == ExprKind::In) collectArrayName(e->arrBase.get(), params, out);
    // Builtins that take arrays: split(s, a, ..), patsplit(s, a, .., seps) and
    // asort/asorti(src, dest, how).
    if (e->kind == ExprKind::Call) {
        size_t argc = e->kids.size();
        if (e->str == "split") {
            if (argc >= 2) collectArrayName(e->kids[1].get(), params, out);
            if (argc >= 4) collectArrayName(e->kids[3].get(), params, out);
        }
        if (e->str == "match" && argc >= 3) collectArrayName(e->kids[2].get(), params, out);
        if (e->str == "patsplit") {
            if (argc >= 2) collectArrayName(e->kids[1].get(), params, out);
            if (argc >= 4) collectArrayName(e->kids[3].get(), params, out);
        }
        if (e->str == "asort" || e->str == "asorti") {
            if (argc >= 1) collectArrayName(e->kids[0].get(), params, out);
            if (argc >= 2) collectArrayName(e->kids[1].get(), params, out);
        }
    }
    for (size_t i = 0; i < e->kids.size(); ++i) collectArrayNames(e->kids[i].get(), params, out);
}

class Parser {
public:
    explicit Parser(const std::string& src) : lx_(src) {}

    Program parseProgram();

private:
    Lexer lx_;

    // Which special block is being parsed, for the statements gawk refuses
    // there: `next' in BEGINFILE/ENDFILE, `nextfile' in ENDFILE, and
    // non-redirected `getline' in BEGINFILE.
    enum BlockKind { BlkNone, BlkBeginFile, BlkEndFile };
    BlockKind block_ = BlkNone;

    // Parameters of the function whose body is being parsed (empty outside
    // one): a name found here is that parameter, by position.
    std::vector<std::string> curParams_;
    // Every name used as a variable or array, with the line of its first use,
    // to report a function name used that way (`foo (x)' with a space).
    std::map<std::string, int> usedNames_;

    ExprPtr makeVar(const std::string& name, int line);

    Token peek(bool primary = false) { return lx_.peek(primary); }
    Token peekP() { return lx_.peek(true); }
    void adv() { lx_.advance(); }
    Lexer::Mark mark() { return lx_.mark(); }
    void reset(Lexer::Mark m) { lx_.reset(m); }

    Tok type() { return lx_.peek(false).type; }
    bool at(Tok t) { return type() == t; }
    bool atP(Tok t) { return lx_.peek(true).type == t; }

    [[noreturn]] void err(const std::string& m) {
        Token t = peek();
        std::string where = tokName(t.type);
        if (!t.text.empty()) where += " '" + t.text + "'";
        throw AwkError{"syntax error at line " + std::to_string(t.line) + ": " + m +
                       " (at " + where + ")"};
    }

    void expect(Tok t, const char* what) {
        if (type() != t) err(std::string("expected ") + what);
        adv();
    }

    void skipNL() {
        while (type() == T_NL) adv();
    }
    void skipSeps() {
        for (;;) {
            Tok t = type();
            if (t == T_NL || t == T_SEMI)
                adv();
            else
                return;
        }
    }

    bool atStmtEnd() {
        Tok t = type();
        return t == T_NL || t == T_SEMI || t == T_RBRACE || t == T_EOF;
    }

    void parseFunction(Program& p);
    StmtPtr parseBlock();
    StmtPtr parseStmt();
    StmtPtr parseStmtBody();
    StmtPtr parseSwitch();
    StmtPtr parsePrintStmt(bool isPrintf);

    ExprPtr parseExpr(bool noGT);
    ExprPtr parseTernary(bool noGT);
    ExprPtr parseOr(bool noGT);
    ExprPtr parseAnd(bool noGT);
    ExprPtr parseIn(bool noGT);
    ExprPtr parseMatch(bool noGT);
    ExprPtr parseRel(bool noGT);
    ExprPtr parseConcat(bool noGT);
    ExprPtr parseAdditive(bool noGT);
    ExprPtr parseMul(bool noGT);
    ExprPtr parseUnary(bool noGT);
    ExprPtr parsePow(bool noGT);
    ExprPtr parsePostfix();
    ExprPtr parsePrimary();
    ExprPtr parseSubscript(const std::string& name);
    ExprPtr parseSubscriptChain(ExprPtr base);
    ExprPtr parseFieldOperand();
    ExprPtr parseLvalue();
    ExprPtr parseGetline();
    ExprPtr parseGetlineAfterPipe(ExprPtr cmd);
    bool startsOperand();
};

bool Parser::startsOperand() {
    Tok t = type();
    switch (t) {
        case T_NUM:
        case T_STR:
        case T_RE:
        case T_NAME:
        case T_FUNC_NAME:
        case T_BUILTIN:
        case T_DOLLAR:
        case T_LPAREN:
        case T_NOT:
            return true;
        default:
            return false;
    }
}

// ---------------------------------------------------------------- program
Program Parser::parseProgram() {
    Program p;
    for (;;) {
        skipSeps();
        Token t = peek();
        if (t.type == T_EOF) break;

        if (t.type == T_BEGIN || t.type == T_END || t.type == T_BEGINFILE ||
            t.type == T_ENDFILE) {
            adv();
            skipNL();
            Rule r;
            r.line = t.line;
            if (t.type == T_BEGINFILE) block_ = BlkBeginFile;
            if (t.type == T_ENDFILE) block_ = BlkEndFile;
            r.action = parseBlock();
            block_ = BlkNone;
            if (t.type == T_BEGIN)
                p.begin.push_back(std::move(r));
            else if (t.type == T_END)
                p.end.push_back(std::move(r));
            else if (t.type == T_BEGINFILE)
                p.beginfile.push_back(std::move(r));
            else
                p.endfile.push_back(std::move(r));
            continue;
        }

        if (t.type == T_FUNCTION) {
            adv();
            parseFunction(p);
            continue;
        }

        Rule r;
        r.line = t.line;
        if (t.type == T_LBRACE) {
            r.action = parseBlock();
            p.main.push_back(std::move(r));
            continue;
        }

        r.pat1 = parseExpr(false);
        if (type() == T_COMMA) {
            adv();
            skipNL();
            r.pat2 = parseExpr(false);
        }
        if (type() == T_LBRACE) r.action = parseBlock();
        p.main.push_back(std::move(r));
        // Rules may follow one another directly: `p1 { ... } p2 { ... }'.
        // Separators are consumed by the loop head.
    }

    // A user function's name used as a variable or an array is an error.
    // The usual way to get here is a call with a space before the '(':
    // `foo (x)' lexes as the variable foo concatenated with (x).
    for (std::map<std::string, int>::const_iterator it = usedNames_.begin();
         it != usedNames_.end(); ++it) {
        if (p.funcs.count(it->first))
            throw AwkError{"line " + std::to_string(it->second) + ": function `" + it->first +
                           "' called with space between name and `(', or used as a variable"
                           " or an array"};
    }
    return p;
}

ExprPtr Parser::makeVar(const std::string& name, int line) {
    ExprPtr e(new Expr(ExprKind::Var));
    e->str = name;
    for (size_t i = 0; i < curParams_.size(); ++i)
        if (curParams_[i] == name) e->slot = (int)i;
    if (e->slot < 0)
        e->special = (name == "NF" || name == "FS" || name == "FPAT" || name == "FIELDWIDTHS");
    usedNames_.insert(std::make_pair(name, line));
    return e;
}

void Parser::parseFunction(Program& p) {
    Token nt = peek();
    if (nt.type != T_NAME && nt.type != T_FUNC_NAME) err("expected a function name");
    Function f;
    f.name = nt.text;
    adv();

    expect(T_LPAREN, "'('");
    skipNL();
    if (!at(T_RPAREN)) {
        for (;;) {
            Token pt = peek();
            if (pt.type != T_NAME) err("expected a parameter name");
            f.params.push_back(pt.text);
            adv();
            if (at(T_COMMA)) {
                adv();
                skipNL();
                continue;
            }
            break;
        }
    }
    expect(T_RPAREN, "')'");
    skipNL();
    curParams_ = f.params;
    f.body = parseBlock();
    curParams_.clear();

    std::set<std::string> ps(f.params.begin(), f.params.end());
    std::set<std::string> arrs;
    collectArrayNamesStmt(f.body.get(), ps, arrs);
    f.arrayParams.assign(f.params.size(), false);
    for (size_t i = 0; i < f.params.size(); ++i)
        f.arrayParams[i] = arrs.count(f.params[i]) != 0;

    if (p.funcs.count(f.name)) throw AwkError{"function '" + f.name + "' redefined"};
    p.funcs[f.name] = std::move(f);
}

StmtPtr Parser::parseBlock() {
    if (!at(T_LBRACE)) err("expected '{'");
    const int line = peek().line;
    adv();
    StmtPtr s(new Stmt(StmtKind::Block));
    s->line = line;
    for (;;) {
        skipSeps();
        if (at(T_RBRACE)) {
            adv();
            break;
        }
        if (at(T_EOF)) err("missing '}'");
        s->kids.push_back(parseStmt());
    }
    return s;
}

StmtPtr Parser::parsePrintStmt(bool isPrintf) {
    adv();
    StmtPtr s(new Stmt(isPrintf ? StmtKind::Printf : StmtKind::Print));
    Tok nt = type();
    bool noArgs = nt == T_NL || nt == T_SEMI || nt == T_RBRACE || nt == T_EOF || nt == T_GT ||
                  nt == T_APPEND || nt == T_PIPE;
    if (!noArgs) {
        for (;;) {
            s->exprs.push_back(parseExpr(true));
            if (at(T_COMMA)) {
                adv();
                skipNL();
                continue;
            }
            break;
        }
        // `printf("%s\n", x)' and `print(a, b)': the parentheses enclose the
        // whole argument list, which parsePrimary() returned as one Tuple.
        if (s->exprs.size() == 1 && s->exprs[0]->kind == ExprKind::Tuple) {
            std::vector<ExprPtr> list = std::move(s->exprs[0]->kids);
            s->exprs = std::move(list);
        }
    }
    Tok rt = type();
    if (rt == T_GT || rt == T_APPEND || rt == T_PIPE) {
        s->redir = rt;
        adv();
        skipNL();
        s->target = parseExpr(false);
    }
    return s;
}

// Every statement records the line it starts on, for runtime messages.
StmtPtr Parser::parseStmt() {
    const int line = peek().line;
    StmtPtr s = parseStmtBody();
    if (s && s->line == 0) s->line = line;
    return s;
}

StmtPtr Parser::parseStmtBody() {
    stackCheck();
    Token t = peek();
    switch (t.type) {
        case T_LBRACE:
            return parseBlock();

        case T_SEMI:
            adv();
            return StmtPtr(new Stmt(StmtKind::Block));

        case T_IF: {
            adv();
            expect(T_LPAREN, "'('");
            skipNL();
            StmtPtr s(new Stmt(StmtKind::If));
            s->exprs.push_back(parseExpr(false));
            skipNL();
            expect(T_RPAREN, "')'");
            skipNL();
            s->kids.push_back(parseStmt());
            Lexer::Mark m = mark();
            skipSeps();
            if (at(T_ELSE)) {
                adv();
                skipNL();
                s->kids.push_back(parseStmt());
            } else {
                reset(m);
            }
            return s;
        }

        case T_WHILE: {
            adv();
            expect(T_LPAREN, "'('");
            skipNL();
            StmtPtr s(new Stmt(StmtKind::While));
            s->exprs.push_back(parseExpr(false));
            skipNL();
            expect(T_RPAREN, "')'");
            skipNL();
            s->kids.push_back(parseStmt());
            return s;
        }

        case T_DO: {
            adv();
            skipNL();
            StmtPtr s(new Stmt(StmtKind::DoWhile));
            s->kids.push_back(parseStmt());
            skipSeps();
            if (!at(T_WHILE)) err("expected 'while' after 'do' body");
            adv();
            expect(T_LPAREN, "'('");
            skipNL();
            s->exprs.push_back(parseExpr(false));
            skipNL();
            expect(T_RPAREN, "')'");
            return s;
        }

        case T_FOR: {
            adv();
            expect(T_LPAREN, "'('");
            skipNL();

            // for (var in array)
            Lexer::Mark m = mark();
            if (atP(T_NAME)) {
                Token vt = peekP();
                adv();
                if (at(T_IN)) {
                    adv();
                    Token at2 = peek();
                    if (at2.type != T_NAME) err("expected an array name after 'in'");
                    adv();
                    ExprPtr arr = makeVar(at2.text, at2.line);
                    arr = parseSubscriptChain(std::move(arr));
                    expect(T_RPAREN, "')'");
                    skipNL();
                    StmtPtr s(new Stmt(StmtKind::ForIn));
                    s->name = vt.text;
                    s->exprs.push_back(makeVar(vt.text, vt.line));
                    s->arrExpr = std::move(arr);
                    s->kids.push_back(parseStmt());
                    return s;
                }
                reset(m);
            }

            StmtPtr s(new Stmt(StmtKind::For));
            s->exprs.push_back(nullptr);
            s->exprs.push_back(nullptr);
            s->exprs.push_back(nullptr);
            if (!at(T_SEMI)) s->exprs[0] = parseExpr(false);
            expect(T_SEMI, "';'");
            skipNL();
            if (!at(T_SEMI)) s->exprs[1] = parseExpr(false);
            expect(T_SEMI, "';'");
            skipNL();
            if (!at(T_RPAREN)) s->exprs[2] = parseExpr(false);
            skipNL();
            expect(T_RPAREN, "')'");
            skipNL();
            s->kids.push_back(parseStmt());
            return s;
        }

        case T_BREAK:
            adv();
            return StmtPtr(new Stmt(StmtKind::Break));

        case T_CONTINUE:
            adv();
            return StmtPtr(new Stmt(StmtKind::Continue));

        case T_NEXT:
            if (block_ != BlkNone) err("'next' is not allowed in a BEGINFILE/ENDFILE action");
            adv();
            return StmtPtr(new Stmt(StmtKind::Next));

        case T_NEXTFILE:
            if (block_ == BlkEndFile) err("'nextfile' is not allowed in an ENDFILE action");
            adv();
            return StmtPtr(new Stmt(StmtKind::NextFile));

        case T_EXIT: {
            adv();
            StmtPtr s(new Stmt(StmtKind::Exit));
            if (!atStmtEnd()) s->exprs.push_back(parseExpr(false));
            return s;
        }

        case T_RETURN: {
            adv();
            StmtPtr s(new Stmt(StmtKind::Return));
            if (!atStmtEnd()) s->exprs.push_back(parseExpr(false));
            return s;
        }

        case T_SWITCH:
            return parseSwitch();

        case T_PRINT:
            return parsePrintStmt(false);

        case T_PRINTF:
            return parsePrintStmt(true);

        case T_DELETE: {
            adv();
            Token nt = peek();
            if (nt.type != T_NAME) err("expected an array name after 'delete'");
            adv();
            ExprPtr target = makeVar(nt.text, nt.line);
            StmtPtr s(new Stmt(StmtKind::DeleteAll));
            s->name = nt.text;
            if (at(T_LBRACKET)) {
                s->kind = StmtKind::Delete;
                target = parseSubscriptChain(std::move(target));
            }
            s->arrExpr = std::move(target);
            return s;
        }

        default: {
            StmtPtr s(new Stmt(StmtKind::ExprStmt));
            s->exprs.push_back(parseExpr(false));
            return s;
        }
    }
}

StmtPtr Parser::parseSwitch() {
    adv();
    expect(T_LPAREN, "'('");
    skipNL();
    StmtPtr s(new Stmt(StmtKind::Switch));
    s->exprs.push_back(parseExpr(false));
    skipNL();
    expect(T_RPAREN, "')'");
    skipNL();
    expect(T_LBRACE, "'{'");

    std::vector<Value> seen;
    for (;;) {
        skipSeps();
        if (at(T_RBRACE)) {
            adv();
            break;
        }
        if (at(T_EOF)) err("missing '}' in switch body");

        ExprPtr label;
        if (at(T_CASE)) {
            adv();
            skipNL();
            label = parseExpr(false);
            if (!isCaseConstant(label.get()))
                err("case value must be a constant or a regexp");
            skipNL();
            expect(T_COLON, "':'");
            if (label->kind != ExprKind::Regex) {
                Value v = caseValue(label.get());
                for (size_t i = 0; i < seen.size(); ++i)
                    if (sameCase(seen[i], v))
                        err("duplicate case values in switch body: " + caseText(v));
                seen.push_back(v);
            }
        } else if (at(T_DEFAULT)) {
            adv();
            skipNL();
            expect(T_COLON, "':'");
        } else {
            err("expected 'case', 'default' or '}'");
        }

        StmtPtr body(new Stmt(StmtKind::Block));
        for (;;) {
            skipSeps();
            if (at(T_CASE) || at(T_DEFAULT) || at(T_RBRACE) || at(T_EOF)) break;
            body->kids.push_back(parseStmt());
        }
        s->exprs.push_back(std::move(label));
        s->kids.push_back(std::move(body));
    }
    return s;
}

// ---------------------------------------------------------------- expressions
ExprPtr Parser::parseExpr(bool noGT) {
    stackCheck();
    ExprPtr lhs = parseTernary(noGT);
    Tok t = type();
    if (!isAssignTok(t)) return lhs;
    if (lhs->kind != ExprKind::Var && lhs->kind != ExprKind::Field && lhs->kind != ExprKind::Index)
        err("assignment to a non-lvalue");
    adv();
    skipNL();
    ExprPtr rhs = parseExpr(noGT);
    ExprPtr e(new Expr(ExprKind::Assign));
    e->op = t;
    e->kids.push_back(std::move(lhs));
    e->kids.push_back(std::move(rhs));
    return e;
}

ExprPtr Parser::parseTernary(bool noGT) {
    ExprPtr c = parseOr(noGT);
    if (!at(T_QUESTION)) return c;
    adv();
    skipNL();
    ExprPtr e(new Expr(ExprKind::Ternary));
    e->kids.push_back(std::move(c));
    // Both branches inherit noGT, so in `print c ? a : b > "file"' the `>'
    // stays a redirection instead of becoming part of the false branch.
    e->kids.push_back(parseExpr(noGT));
    skipNL();
    expect(T_COLON, "':'");
    skipNL();
    e->kids.push_back(parseExpr(noGT));
    return e;
}

ExprPtr Parser::parseOr(bool noGT) {
    ExprPtr l = parseAnd(noGT);
    while (at(T_OR)) {
        adv();
        skipNL();
        ExprPtr e(new Expr(ExprKind::Binary));
        e->op = T_OR;
        e->kids.push_back(std::move(l));
        e->kids.push_back(parseAnd(noGT));
        l = std::move(e);
    }
    return l;
}

ExprPtr Parser::parseAnd(bool noGT) {
    ExprPtr l = parseIn(noGT);
    while (at(T_AND)) {
        adv();
        skipNL();
        ExprPtr e(new Expr(ExprKind::Binary));
        e->op = T_AND;
        e->kids.push_back(std::move(l));
        e->kids.push_back(parseIn(noGT));
        l = std::move(e);
    }
    return l;
}

ExprPtr Parser::parseIn(bool noGT) {
    ExprPtr l = parseMatch(noGT);
    while (at(T_IN)) {
        adv();
        Token nm = peek();
        if (nm.type != T_NAME) err("expected an array name after 'in'");
        adv();
        ExprPtr base = makeVar(nm.text, nm.line);
        base = parseSubscriptChain(std::move(base));
        ExprPtr e(new Expr(ExprKind::In));
        e->arrBase = std::move(base);
        if (l->kind == ExprKind::Tuple)
            e->kids = std::move(l->kids);
        else
            e->kids.push_back(std::move(l));
        l = std::move(e);
    }
    return l;
}

ExprPtr Parser::parseMatch(bool noGT) {
    ExprPtr l = parseRel(noGT);
    for (;;) {
        Tok t = type();
        if (t != T_MATCH && t != T_NOMATCH) break;
        adv();
        skipNL();
        ExprPtr e(new Expr(ExprKind::Binary));
        e->op = t;
        e->kids.push_back(std::move(l));
        e->kids.push_back(parseRel(noGT));
        l = std::move(e);
    }
    return l;
}

ExprPtr Parser::parseRel(bool noGT) {
    ExprPtr l = parseConcat(noGT);
    for (;;) {
        Tok t = type();
        if (t == T_GT && noGT) break;
        if (t != T_LT && t != T_LE && t != T_GT && t != T_GE && t != T_EQ && t != T_NE) break;
        adv();
        skipNL();
        ExprPtr e(new Expr(ExprKind::Binary));
        e->op = t;
        e->kids.push_back(std::move(l));
        e->kids.push_back(parseConcat(noGT));
        l = std::move(e);
        // Comparisons are non-associative: `a < b < c' is a syntax error, as
        // in gawk (write `(a < b) < c').
        Tok n2 = type();
        if ((n2 == T_LT || n2 == T_LE || n2 == T_GE || n2 == T_EQ || n2 == T_NE ||
             (n2 == T_GT && !noGT)))
            err("comparison operators cannot be chained");
    }
    return l;
}

ExprPtr Parser::parseConcat(bool noGT) {
    ExprPtr l = parseAdditive(noGT);
    for (;;) {
        // command | getline [var]
        if (at(T_PIPE)) {
            Lexer::Mark m = mark();
            adv();
            if (at(T_GETLINE)) {
                l = parseGetlineAfterPipe(std::move(l));
                continue;
            }
            reset(m);
        }
        if (!startsOperand()) break;
        ExprPtr e(new Expr(ExprKind::Concat));
        e->kids.push_back(std::move(l));
        e->kids.push_back(parseAdditive(noGT));
        l = std::move(e);
    }
    return l;
}

ExprPtr Parser::parseAdditive(bool noGT) {
    ExprPtr l = parseMul(noGT);
    while (at(T_PLUS) || at(T_MINUS)) {
        Tok t = type();
        adv();
        skipNL();
        ExprPtr e(new Expr(ExprKind::Binary));
        e->op = t;
        e->kids.push_back(std::move(l));
        e->kids.push_back(parseMul(noGT));
        l = std::move(e);
    }
    return l;
}

ExprPtr Parser::parseMul(bool noGT) {
    ExprPtr l = parseUnary(noGT);
    while (at(T_STAR) || at(T_SLASH) || at(T_PERCENT)) {
        Tok t = type();
        adv();
        skipNL();
        ExprPtr e(new Expr(ExprKind::Binary));
        e->op = t;
        e->kids.push_back(std::move(l));
        e->kids.push_back(parseUnary(noGT));
        l = std::move(e);
    }
    return l;
}

ExprPtr Parser::parseUnary(bool noGT) {
    stackCheck();
    Tok t = type();
    if (t == T_MINUS || t == T_PLUS || t == T_NOT) {
        adv();
        skipNL();
        ExprPtr e(new Expr(ExprKind::Unary));
        e->op = t;
        e->kids.push_back(parseUnary(noGT));
        return e;
    }
    return parsePow(noGT);
}

ExprPtr Parser::parsePow(bool noGT) {
    ExprPtr l = parsePostfix();
    if (!at(T_CARET)) return l;
    adv();
    skipNL();
    ExprPtr e(new Expr(ExprKind::Binary));
    e->op = T_CARET;
    e->kids.push_back(std::move(l));
    e->kids.push_back(parseUnary(noGT));  // right associative; allows 2^-1
    return e;
}

ExprPtr Parser::parsePostfix() {
    stackCheck();
    if (at(T_INCR) || at(T_DECR)) {
        Tok t = type();
        adv();
        ExprPtr e(new Expr(ExprKind::PreIncr));
        e->op = t;
        e->kids.push_back(parsePostfix());
        return e;
    }
    ExprPtr l = parsePrimary();
    for (;;) {
        Tok t = type();
        if (t != T_INCR && t != T_DECR) break;
        adv();
        ExprPtr e(new Expr(ExprKind::PostIncr));
        e->op = t;
        e->kids.push_back(std::move(l));
        l = std::move(e);
    }
    return l;
}

ExprPtr Parser::parseFieldOperand() {
    stackCheck();
    if (at(T_INCR) || at(T_DECR)) {
        Tok t = type();
        adv();
        ExprPtr e(new Expr(ExprKind::PreIncr));
        e->op = t;
        e->kids.push_back(parseFieldOperand());
        return e;
    }
    // `$-1`, `$+2`, `$!x` are field numbers computed from a unary expression.
    if (at(T_MINUS) || at(T_PLUS) || at(T_NOT)) {
        Tok t = type();
        adv();
        ExprPtr e(new Expr(ExprKind::Unary));
        e->op = t;
        e->kids.push_back(parseFieldOperand());
        return e;
    }
    return parsePrimary();
}

// Parses a subscript list for array `name'.  The cursor is on '[' and is left
// after the matching ']'.
ExprPtr Parser::parseSubscript(const std::string& name) {
    ExprPtr base = makeVar(name, peek().line);
    return parseSubscriptChain(std::move(base));
}

// Parses every `[...]' group that follows an array name, so `a[i][j]' becomes
// Index(Index(a, i), j) and reads as a sub-array element.
ExprPtr Parser::parseSubscriptChain(ExprPtr base) {
    while (at(T_LBRACKET)) {
        ExprPtr e(new Expr(ExprKind::Index));
        e->kids.push_back(std::move(base));
        adv();  // '['
        for (;;) {
            skipNL();
            e->kids.push_back(parseExpr(false));
            skipNL();
            if (at(T_COMMA)) {
                adv();
                continue;
            }
            break;
        }
        expect(T_RBRACKET, "']'");
        base = std::move(e);
    }
    return base;
}

ExprPtr Parser::parseLvalue() {
    Token t = peekP();
    if (t.type == T_DOLLAR) {
        adv();
        skipNL();
        ExprPtr e(new Expr(ExprKind::Field));
        e->kids.push_back(parseFieldOperand());
        return e;
    }
    if (t.type == T_NAME) {
        adv();
        if (at(T_LBRACKET)) return parseSubscript(t.text);
        return makeVar(t.text, t.line);
    }
    err("expected an assignment target");
}

ExprPtr Parser::parseGetline() {
    adv();  // getline
    ExprPtr e(new Expr(ExprKind::Getline));
    e->getlineKind = 0;
    if (atP(T_NAME) || at(T_DOLLAR))
        e->kids.push_back(parseLvalue());
    else
        e->kids.push_back(nullptr);
    if (at(T_LT)) {
        adv();
        skipNL();
        e->getlineKind = 1;
        e->kids.push_back(parseConcat(false));
    } else {
        if (block_ != BlkNone)
            err("non-redirected 'getline' is not allowed in a BEGINFILE/ENDFILE action");
        e->kids.push_back(nullptr);
    }
    return e;
}

ExprPtr Parser::parseGetlineAfterPipe(ExprPtr cmd) {
    adv();  // getline
    ExprPtr e(new Expr(ExprKind::Getline));
    e->getlineKind = 2;
    e->kids.push_back(nullptr);
    e->kids.push_back(std::move(cmd));
    if (atP(T_NAME) || at(T_DOLLAR)) e->kids[0] = parseLvalue();
    return e;
}

ExprPtr Parser::parsePrimary() {
    Token t = peekP();
    switch (t.type) {
        case T_NUM: {
            adv();
            ExprPtr e(new Expr(ExprKind::Number));
            e->num = t.num;
            return e;
        }
        case T_STR: {
            adv();
            ExprPtr e(new Expr(ExprKind::String));
            e->str = t.text;
            return e;
        }
        case T_RE: {
            // A regexp constant is checked now, so a bad one is a syntax
            // error (exit status 1) before anything runs, as in gawk.
            try {
                compileRegexProgram(t.text, false);
            } catch (const std::runtime_error& ex) {
                err(std::string("invalid regexp: ") + ex.what() + ": /" + t.text + "/");
            }
            adv();
            ExprPtr e(new Expr(ExprKind::Regex));
            e->str = t.text;
            return e;
        }
        case T_DOLLAR: {
            adv();
            skipNL();
            ExprPtr e(new Expr(ExprKind::Field));
            e->kids.push_back(parseFieldOperand());
            return e;
        }
        case T_LPAREN: {
            adv();
            skipNL();
            ExprPtr first = parseExpr(false);
            skipNL();
            if (at(T_COMMA)) {
                ExprPtr e(new Expr(ExprKind::Tuple));
                e->kids.push_back(std::move(first));
                while (at(T_COMMA)) {
                    adv();
                    skipNL();
                    e->kids.push_back(parseExpr(false));
                    skipNL();
                }
                expect(T_RPAREN, "')'");
                return e;
            }
            expect(T_RPAREN, "')'");
            return first;
        }
        case T_NAME: {
            adv();
            if (at(T_LBRACKET)) return parseSubscript(t.text);
            return makeVar(t.text, t.line);
        }
        case T_FUNC_NAME: {
            adv();
            expect(T_LPAREN, "'('");
            ExprPtr e(new Expr(ExprKind::Call));
            e->str = t.text;
            skipNL();
            if (!at(T_RPAREN)) {
                for (;;) {
                    e->kids.push_back(parseExpr(false));
                    skipNL();
                    if (at(T_COMMA)) {
                        adv();
                        skipNL();
                        continue;
                    }
                    break;
                }
            }
            expect(T_RPAREN, "')'");
            return e;
        }
        case T_BUILTIN: {
            adv();
            ExprPtr e(new Expr(ExprKind::Call));
            e->str = t.text;
            if (at(T_LPAREN)) {
                adv();
                skipNL();
                if (!at(T_RPAREN)) {
                    for (;;) {
                        e->kids.push_back(parseExpr(false));
                        skipNL();
                        if (at(T_COMMA)) {
                            adv();
                            skipNL();
                            continue;
                        }
                        break;
                    }
                }
                expect(T_RPAREN, "')'");
            }
            // sub()/gsub() store into their third argument, so it has to be
            // something assignable (gawk rejects it at parse time).
            if ((e->str == "sub" || e->str == "gsub") && e->kids.size() >= 3) {
                const ExprKind k = e->kids[2]->kind;
                if (k != ExprKind::Var && k != ExprKind::Field && k != ExprKind::Index)
                    err(e->str + ": third argument is not a changeable object");
            }
            return e;
        }
        case T_GETLINE:
            return parseGetline();
        default:
            err("unexpected token in expression");
    }
}

}  // namespace

Program parseProgram(const std::string& source) {
    Parser p(source);
    return p.parseProgram();
}

}  // namespace awk
