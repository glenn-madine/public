// lexer.cpp -- awk tokenizer.

#include "awk.h"

namespace awk {

namespace {

Tok keywordTok(const std::string& s) {
    static const std::map<std::string, Tok> kw = {
        {"BEGIN", T_BEGIN},     {"END", T_END},         {"BEGINFILE", T_BEGINFILE},
        {"ENDFILE", T_ENDFILE}, {"function", T_FUNCTION},
        {"func", T_FUNCTION},   {"if", T_IF},           {"else", T_ELSE},
        {"while", T_WHILE},     {"for", T_FOR},         {"do", T_DO},
        {"switch", T_SWITCH},   {"case", T_CASE},       {"default", T_DEFAULT},
        {"break", T_BREAK},     {"continue", T_CONTINUE}, {"next", T_NEXT},
        {"nextfile", T_NEXTFILE}, {"exit", T_EXIT},     {"return", T_RETURN},
        {"delete", T_DELETE},   {"in", T_IN},           {"getline", T_GETLINE},
        {"print", T_PRINT},     {"printf", T_PRINTF}};
    std::map<std::string, Tok>::const_iterator it = kw.find(s);
    return it == kw.end() ? T_EOF : it->second;
}

bool isNameStart(char c) { return std::isalpha((unsigned char)c) != 0 || c == '_'; }
bool isNameChar(char c) { return std::isalnum((unsigned char)c) != 0 || c == '_'; }

}  // namespace

bool isBuiltinName(const std::string& s) {
    static const std::set<std::string> names = {
        "length", "substr", "index",  "split",  "sprintf", "sub",    "gsub",
        "match",  "sin",    "cos",    "atan2",  "exp",     "log",    "sqrt",
        "int",    "rand",   "srand",  "tolower", "toupper", "system", "close",
        "fflush", "gensub",  "and",    "or",     "xor",     "compl", "lshift",
        "rshift", "strtonum", "systime", "strftime", "mktime", "isarray", "typeof",
        "asort",  "asorti", "patsplit"};
    return names.count(s) != 0;
}

std::string decodeEscapes(const std::string& raw) {
    std::string s;
    s.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        char ch = raw[i];
        if (ch != '\\' || i + 1 >= raw.size()) {
            s.push_back(ch);  // a trailing lone backslash stays as it is
            continue;
        }
        char e = raw[++i];
        switch (e) {
            case 'n': s.push_back('\n'); break;
            case 't': s.push_back('\t'); break;
            case 'r': s.push_back('\r'); break;
            case 'a': s.push_back('\a'); break;
            case 'b': s.push_back('\b'); break;
            case 'f': s.push_back('\f'); break;
            case 'v': s.push_back('\v'); break;
            case '\\': s.push_back('\\'); break;
            case '"': s.push_back('"'); break;
            case '/': s.push_back('/'); break;
            case '0': case '1': case '2': case '3':
            case '4': case '5': case '6': case '7': {
                int v = 0, k = 0;
                while (k < 3 && i < raw.size() && raw[i] >= '0' && raw[i] <= '7') {
                    v = v * 8 + (raw[i] - '0');
                    ++i;
                    ++k;
                }
                --i;  // the loop's ++i moves past the last digit
                s.push_back((char)v);
                break;
            }
            case 'x': {
                int v = 0, k = 0;
                while (k < 2 && i + 1 < raw.size() && std::isxdigit((unsigned char)raw[i + 1])) {
                    char h = raw[++i];
                    int d = (h >= '0' && h <= '9') ? h - '0'
                            : (h >= 'a' && h <= 'f') ? h - 'a' + 10
                                                    : h - 'A' + 10;
                    v = v * 16 + d;
                    ++k;
                }
                s.push_back(k == 0 ? 'x' : (char)v);
                break;
            }
            default:  // unknown escape: the character itself, as gawk does
                s.push_back(e);
                break;
        }
    }
    return s;
}

Lexer::Lexer(std::string src) : src_(std::move(src)) {}

void Lexer::skipBlanks() {
    for (;;) {
        if (pos_ >= src_.size()) return;
        char c = src_[pos_];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            ++pos_;
            continue;
        }
        // Line continuation.
        if (c == '\\' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '\n') {
            pos_ += 2;
            ++line_;
            continue;
        }
        if (c == '\\' && pos_ + 2 < src_.size() && src_[pos_ + 1] == '\r' && src_[pos_ + 2] == '\n') {
            pos_ += 3;
            ++line_;
            continue;
        }
        // Comment: '#' to end of line.
        if (c == '#') {
            while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
            continue;
        }
        return;
    }
}

// Invariant: while a token is cached, pos_/line_ point at its first character
// and only advance() moves the cursor past it.  Scanning therefore works on a
// temporary cursor that is rolled back afterwards.
const Token& Lexer::peek(bool primary) {
    if (cacheValid_ && cachePrimary_ == primary) return cache_;
    const size_t savePos = pos_;
    const int saveLine = line_;
    cache_ = scan(primary);
    pos_ = savePos;
    line_ = saveLine;
    cacheValid_ = true;
    cachePrimary_ = primary;
    return cache_;
}

void Lexer::advance() {
    if (!cacheValid_) peek(false);
    pos_ = cache_.end;
    line_ = cache_.endLine;
    cacheValid_ = false;
}

Token Lexer::scan(bool primary) {
    skipBlanks();

    Token t;
    t.line = line_;

    // Closes the token off at the current position.
    auto finish = [&](Tok ty) {
        t.type = ty;
        t.end = pos_;
        t.endLine = line_;
        return t;
    };

    if (pos_ >= src_.size()) return finish(T_EOF);

    char c = src_[pos_];

    if (c == '\n') {
        ++pos_;
        ++line_;
        return finish(T_NL);
    }

    // ---- string literal.  The raw text up to the closing quote is collected
    // first (a backslash-newline continues the string onto the next line and
    // contributes nothing), then decodeEscapes() turns it into the value.
    if (c == '"') {
        ++pos_;
        std::string raw;
        bool closed = false;
        while (pos_ < src_.size()) {
            char ch = src_[pos_];
            if (ch == '"') {
                ++pos_;
                closed = true;
                break;
            }
            if (ch == '\n') throw AwkError{"newline in string literal at line " + std::to_string(line_)};
            if (ch == '\\' && pos_ + 1 < src_.size()) {
                const char nx = src_[pos_ + 1];
                if (nx == '\n' || (nx == '\r' && pos_ + 2 < src_.size() && src_[pos_ + 2] == '\n')) {
                    pos_ += (nx == '\n') ? 2 : 3;
                    ++line_;
                    continue;
                }
                raw.push_back(ch);
                raw.push_back(nx);
                pos_ += 2;
                continue;
            }
            raw.push_back(ch);
            ++pos_;
        }
        if (!closed) throw AwkError{"unterminated string literal"};
        t.text = decodeEscapes(raw);
        return finish(T_STR);
    }

    // ---- regexp literal (only where the grammar wants an operand).  A '/'
    // inside a bracket expression does not end the regexp, so brackets are
    // scanned as a unit, including [:class:], [.x.] and [=x=] items and a
    // leading ']' that is a literal member.
    if (c == '/' && primary) {
        ++pos_;
        std::string p;
        bool closed = false;
        while (pos_ < src_.size()) {
            char ch = src_[pos_];
            if (ch == '\\') {
                const char nx = (pos_ + 1 < src_.size()) ? src_[pos_ + 1] : '\0';
                if (nx == '/') {
                    p.push_back('/');
                    pos_ += 2;
                    continue;
                }
                if (nx == '\n') {  // continuation: drop both characters
                    pos_ += 2;
                    ++line_;
                    continue;
                }
                p.push_back(ch);
                ++pos_;
                if (pos_ < src_.size()) {
                    p.push_back(src_[pos_]);
                    ++pos_;
                }
                continue;
            }
            if (ch == '[') {
                size_t j = pos_ + 1;
                if (j < src_.size() && src_[j] == '^') ++j;
                if (j < src_.size() && src_[j] == ']') ++j;  // literal ']' first
                bool ok = false;
                while (j < src_.size() && src_[j] != '\n') {
                    const char b = src_[j];
                    if (b == '[' && j + 1 < src_.size() &&
                        (src_[j + 1] == ':' || src_[j + 1] == '.' || src_[j + 1] == '=')) {
                        const char kind = src_[j + 1];
                        size_t k = j + 2;
                        while (k + 1 < src_.size() && src_[k] != '\n' &&
                               !(src_[k] == kind && src_[k + 1] == ']'))
                            ++k;
                        if (k + 1 >= src_.size() || src_[k] == '\n') break;
                        j = k + 2;
                        continue;
                    }
                    if (b == '\\' && j + 1 < src_.size() && src_[j + 1] != '\n') {
                        j += 2;
                        continue;
                    }
                    if (b == ']') {
                        ok = true;
                        ++j;
                        break;
                    }
                    ++j;
                }
                if (!ok) throw AwkError{"unterminated regexp literal"};
                p.append(src_, pos_, j - pos_);
                pos_ = j;
                continue;
            }
            if (ch == '/') {
                ++pos_;
                closed = true;
                break;
            }
            if (ch == '\n') break;
            p.push_back(ch);
            ++pos_;
        }
        if (!closed) throw AwkError{"unterminated regexp literal"};
        t.text = p;
        return finish(T_RE);
    }

    // ---- names, keywords, builtins
    if (isNameStart(c)) {
        std::string name;
        while (pos_ < src_.size() && isNameChar(src_[pos_])) {
            name.push_back(src_[pos_]);
            ++pos_;
        }
        t.text = name;
        Tok kw = keywordTok(name);
        if (kw != T_EOF) return finish(kw);
        if (isBuiltinName(name)) return finish(T_BUILTIN);
        if (pos_ < src_.size() && src_[pos_] == '(') return finish(T_FUNC_NAME);
        return finish(T_NAME);
    }

    // ---- numbers.  strtod() already reads "0x10" as hex; only a literal made
    // entirely of octal digits needs treating as octal, as gawk does ("08"
    // stays decimal).
    if (std::isdigit((unsigned char)c) ||
        (c == '.' && pos_ + 1 < src_.size() && std::isdigit((unsigned char)src_[pos_ + 1]))) {
        const size_t start = pos_;
        if (c == '0' && pos_ + 1 < src_.size() && src_[pos_ + 1] >= '0' && src_[pos_ + 1] <= '7') {
            size_t p = pos_ + 1;
            while (p < src_.size() && src_[p] >= '0' && src_[p] <= '7') ++p;
            // "077" is octal but "0779", "077.5" and "077e3" are decimal.
            bool octalTail = p >= src_.size() ||
                             (!std::isdigit((unsigned char)src_[p]) && src_[p] != '.' &&
                              src_[p] != 'e' && src_[p] != 'E');
            if (octalTail) {
                unsigned long long v = 0;
                for (size_t q = pos_ + 1; q < p; ++q) v = v * 8 + (unsigned)(src_[q] - '0');
                t.num = (double)v;
                t.text = src_.substr(start, p - start);
                pos_ = p;
                return finish(T_NUM);
            }
        }
        const char* str = src_.c_str() + pos_;
        char* endp = nullptr;
        double d = std::strtod(str, &endp);
        size_t len = (size_t)(endp - str);
        if (len == 0) throw AwkError{"malformed number"};
        t.num = d;
        t.text = src_.substr(start, len);
        pos_ += len;
        return finish(T_NUM);
    }

    // ---- operators
    const char n1 = (pos_ + 1 < src_.size()) ? src_[pos_ + 1] : '\0';
    const char n2 = (pos_ + 2 < src_.size()) ? src_[pos_ + 2] : '\0';

    switch (c) {
        case '{': ++pos_; return finish(T_LBRACE);
        case '}': ++pos_; return finish(T_RBRACE);
        case '(': ++pos_; return finish(T_LPAREN);
        case ')': ++pos_; return finish(T_RPAREN);
        case '[': ++pos_; return finish(T_LBRACKET);
        case ']': ++pos_; return finish(T_RBRACKET);
        case ';': ++pos_; return finish(T_SEMI);
        case ',': ++pos_; return finish(T_COMMA);
        case '?': ++pos_; return finish(T_QUESTION);
        case ':': ++pos_; return finish(T_COLON);
        case '$': ++pos_; return finish(T_DOLLAR);
        case '~': ++pos_; return finish(T_MATCH);
        case '!':
            if (n1 == '~') { pos_ += 2; return finish(T_NOMATCH); }
            if (n1 == '=') { pos_ += 2; return finish(T_NE); }
            ++pos_;
            return finish(T_NOT);
        case '=':
            if (n1 == '=') { pos_ += 2; return finish(T_EQ); }
            ++pos_;
            return finish(T_ASSIGN);
        case '<':
            if (n1 == '=') { pos_ += 2; return finish(T_LE); }
            ++pos_;
            return finish(T_LT);
        case '>':
            if (n1 == '>') { pos_ += 2; return finish(T_APPEND); }
            if (n1 == '=') { pos_ += 2; return finish(T_GE); }
            ++pos_;
            return finish(T_GT);
        case '+':
            if (n1 == '+') { pos_ += 2; return finish(T_INCR); }
            if (n1 == '=') { pos_ += 2; return finish(T_ADD_ASSIGN); }
            ++pos_;
            return finish(T_PLUS);
        case '-':
            if (n1 == '-') { pos_ += 2; return finish(T_DECR); }
            if (n1 == '=') { pos_ += 2; return finish(T_SUB_ASSIGN); }
            ++pos_;
            return finish(T_MINUS);
        case '*':
            if (n1 == '*') {
                if (n2 == '=') { pos_ += 3; return finish(T_POW_ASSIGN); }
                pos_ += 2;
                return finish(T_CARET);
            }
            if (n1 == '=') { pos_ += 2; return finish(T_MUL_ASSIGN); }
            ++pos_;
            return finish(T_STAR);
        case '/':
            if (n1 == '=') { pos_ += 2; return finish(T_DIV_ASSIGN); }
            ++pos_;
            return finish(T_SLASH);
        case '%':
            if (n1 == '=') { pos_ += 2; return finish(T_MOD_ASSIGN); }
            ++pos_;
            return finish(T_PERCENT);
        case '^':
            if (n1 == '=') { pos_ += 2; return finish(T_POW_ASSIGN); }
            ++pos_;
            return finish(T_CARET);
        case '&':
            if (n1 == '&') { pos_ += 2; return finish(T_AND); }
            break;
        case '|':
            if (n1 == '|') { pos_ += 2; return finish(T_OR); }
            ++pos_;
            return finish(T_PIPE);
        default:
            break;
    }

    throw AwkError{"unexpected character '" + std::string(1, c) + "' at line " +
                   std::to_string(line_)};
}

}  // namespace awk
