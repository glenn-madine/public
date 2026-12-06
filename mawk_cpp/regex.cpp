// Regex engine: parser + compiler + Pike VM.  See regex.h for the dialect.
#include "regex.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace awk {

namespace {

typedef std::vector<char> ByteSet;

const int ASS_BOL = 0, ASS_EOL = 1, ASS_WORDB = 2, ASS_NWORDB = 3, ASS_WSTART = 4, ASS_WEND = 5;

bool isWordByte(unsigned char c) { return std::isalnum(c) != 0 || c == '_'; }
bool isSpaceByte(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

ByteSet blankSet() { return ByteSet(256, 0); }

void addByte(ByteSet& set, unsigned char c, bool icase) {
    set[c] = 1;
    if (icase) {
        set[(unsigned char)std::tolower(c)] = 1;
        set[(unsigned char)std::toupper(c)] = 1;
    }
}

// ------------------------------------------------------------------ AST

struct Node;
typedef std::unique_ptr<Node> NodePtr;

struct Node {
    enum Kind { Char, Any, Set, Cat, Alt, Rep, Group, Assertion };
    Kind kind = Char;
    unsigned char ch = 0;
    ByteSet bytes;
    int min = 0;        // Rep
    int max = 0;        // Rep: negative means unbounded
    int assertion = 0;
    int group = 0;      // Group
    std::vector<NodePtr> kids;
};

NodePtr newNode(Node::Kind kind) {
    NodePtr n(new Node);
    n->kind = kind;
    return n;
}

NodePtr charNode(unsigned char c) {
    NodePtr n = newNode(Node::Char);
    n->ch = c;
    return n;
}

NodePtr assertNode(int what) {
    NodePtr n = newNode(Node::Assertion);
    n->assertion = what;
    return n;
}

NodePtr setNode(ByteSet bytes) {
    NodePtr n = newNode(Node::Set);
    n->bytes = std::move(bytes);
    return n;
}

// ------------------------------------------------------------- the parser

class ReParser {
public:
    ReParser(const std::string& pat, bool icase) : pat_(pat), icase_(icase) {}

    NodePtr parse() { return parseAlt(); }
    int groups() const { return groups_; }

private:
    const std::string& pat_;
    size_t i_ = 0;
    bool icase_ = false;
    int groups_ = 0;
    int depth_ = 0;

    bool eof() const { return i_ >= pat_.size(); }
    char peek(size_t off = 0) const { return i_ + off < pat_.size() ? pat_[i_ + off] : '\0'; }
    void advance() { ++i_; }

    [[noreturn]] void fail(const std::string& msg) const { throw std::runtime_error(msg); }

    NodePtr parseAlt() {
        std::vector<NodePtr> branches;
        branches.push_back(parseCat());
        while (!eof() && peek() == '|') {
            advance();
            branches.push_back(parseCat());
        }
        if (branches.size() == 1) return std::move(branches[0]);
        NodePtr n = newNode(Node::Alt);
        n->kids = std::move(branches);
        return n;
    }

    NodePtr parseCat() {
        std::vector<NodePtr> kids;
        while (!eof() && peek() != '|' && !(peek() == ')' && depth_ > 0)) {
            NodePtr a = parseRepeat();
            if (a) kids.push_back(std::move(a));
        }
        if (kids.size() == 1) return std::move(kids[0]);
        NodePtr n = newNode(Node::Cat);
        n->kids = std::move(kids);
        return n;
    }

    NodePtr parseRepeat() {
        NodePtr n = parseAtom();
        if (!n) return n;
        for (;;) {
            if (eof()) break;
            char c = peek();
            if (c == '*') {
                advance();
                n = repNode(std::move(n), 0, -1);
            } else if (c == '+') {
                advance();
                n = repNode(std::move(n), 1, -1);
            } else if (c == '?') {
                advance();
                n = repNode(std::move(n), 0, 1);
            } else {
                int mn = 0, mx = 0;
                if (c != '{' || !parseInterval(mn, mx)) break;
                n = repNode(std::move(n), mn, mx);
            }
        }
        return n;
    }

    NodePtr repNode(NodePtr kid, int mn, int mx) {
        NodePtr n = newNode(Node::Rep);
        n->min = mn;
        n->max = mx;
        n->kids.push_back(std::move(kid));
        return n;
    }

    // Reads "{n}", "{n,}" or "{n,m}" at i_.  A brace group that is not one of
    // those is a literal '{', as in gawk.
    bool parseInterval(int& mn, int& mx) {
        size_t j = i_ + 1;
        size_t d0 = j;
        while (j < pat_.size() && std::isdigit((unsigned char)pat_[j])) ++j;
        if (j == d0) return false;
        long n = std::atol(pat_.substr(d0, j - d0).c_str());
        long m = 0;
        if (j < pat_.size() && pat_[j] == '}') {
            m = n;
        } else if (j < pat_.size() && pat_[j] == ',') {
            ++j;
            size_t e0 = j;
            while (j < pat_.size() && std::isdigit((unsigned char)pat_[j])) ++j;
            if (j >= pat_.size() || pat_[j] != '}') return false;
            m = (j == e0) ? -1 : std::atol(pat_.substr(e0, j - e0).c_str());
        } else {
            return false;
        }
        if (n > 32767 || m > 32767) fail("invalid contents of {}");
        if (m >= 0 && m < n) fail("invalid contents of {}");
        i_ = j + 1;
        mn = (int)n;
        mx = (int)m;
        return true;
    }

    NodePtr parseAtom() {
        char c = peek();
        switch (c) {
            case '(': {
                advance();
                // Parsing recurses once per open group; cap it so a hostile
                // pattern cannot exhaust the stack.
                if (depth_ >= 1000) fail("regular expression nested too deeply");
                int g = ++groups_;
                ++depth_;
                NodePtr inner = parseAlt();
                --depth_;
                if (eof() || peek() != ')') fail("unbalanced (");
                advance();
                NodePtr n = newNode(Node::Group);
                n->group = g;
                n->kids.push_back(std::move(inner));
                return n;
            }
            case '[':
                return parseBracket();
            case '.':
                advance();
                return newNode(Node::Any);
            case '^':
                advance();
                return assertNode(ASS_BOL);
            case '$':
                advance();
                return assertNode(ASS_EOL);
            case '\\':
                return parseEscape();
            case '*':
            case '+':
            case '?':
                fail("? * + or {interval} not preceded by valid subpattern");
            case '{': {
                int mn = 0, mx = 0;
                if (parseInterval(mn, mx)) fail("? * + or {interval} not preceded by valid subpattern");
                advance();
                return charNode('{');
            }
            default:
                advance();
                return charNode((unsigned char)c);
        }
    }

    NodePtr parseEscape() {
        advance();  // the backslash
        if (eof()) fail("invalid trailing backslash");
        char e = peek();
        switch (e) {
            case 'y': advance(); return assertNode(ASS_WORDB);
            case 'B': advance(); return assertNode(ASS_NWORDB);
            case '<': advance(); return assertNode(ASS_WSTART);
            case '>': advance(); return assertNode(ASS_WEND);
            case '`': advance(); return assertNode(ASS_BOL);
            case '\'': advance(); return assertNode(ASS_EOL);
            case 'w':
            case 'W': {
                advance();
                ByteSet set = blankSet();
                for (int v = 0; v < 256; ++v) {
                    bool in = isWordByte((unsigned char)v);
                    if ((e == 'w') == in) addByte(set, (unsigned char)v, icase_);
                }
                return setNode(std::move(set));
            }
            case 's':
            case 'S': {
                advance();
                ByteSet set = blankSet();
                for (int v = 0; v < 256; ++v) {
                    bool in = isSpaceByte((unsigned char)v);
                    if ((e == 's') == in) addByte(set, (unsigned char)v, icase_);
                }
                return setNode(std::move(set));
            }
            default:
                return charNode(decodeEscape());
        }
    }

    // Decodes the escape whose letter is at i_, advancing past it.
    unsigned char decodeEscape() {
        char c = peek();
        advance();
        switch (c) {
            case 'a': return 7;
            case 'b': return 8;   // backspace, not a word boundary
            case 'f': return 12;
            case 'n': return 10;
            case 'r': return 13;
            case 't': return 9;
            case 'v': return 11;
            case 'x': {
                int v = 0, n = 0;
                while (n < 2 && !eof() && std::isxdigit((unsigned char)peek())) {
                    char h = peek();
                    advance();
                    v = v * 16 + (h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
                    ++n;
                }
                return n == 0 ? (unsigned char)'x' : (unsigned char)v;
            }
            default:
                if (c >= '0' && c <= '7') {
                    int v = c - '0', n = 1;
                    while (n < 3 && !eof() && peek() >= '0' && peek() <= '7') {
                        v = v * 8 + (peek() - '0');
                        advance();
                        ++n;
                    }
                    return (unsigned char)v;
                }
                return (unsigned char)c;
        }
    }

    void addNamedClass(ByteSet& set, const std::string& name) {
        bool casePair = (name == "upper" || name == "lower");
        for (int v = 0; v < 256; ++v) {
            unsigned char c = (unsigned char)v;
            bool in;
            if (name == "alpha") in = std::isalpha(c) != 0;
            else if (name == "digit") in = std::isdigit(c) != 0;
            else if (name == "alnum") in = std::isalnum(c) != 0;
            else if (name == "space") in = std::isspace(c) != 0;
            else if (name == "blank") in = (c == ' ' || c == '\t');
            else if (name == "upper") in = std::isupper(c) != 0;
            else if (name == "lower") in = std::islower(c) != 0;
            else if (name == "punct") in = std::ispunct(c) != 0;
            else if (name == "print") in = std::isprint(c) != 0;
            else if (name == "graph") in = std::isgraph(c) != 0;
            else if (name == "cntrl") in = std::iscntrl(c) != 0;
            else if (name == "xdigit") in = std::isxdigit(c) != 0;
            else fail("invalid character class");
            // IGNORECASE makes [[:upper:]] and [[:lower:]] match either case.
            if (in && icase_ && casePair) in = std::isalpha(c) != 0;
            if (in) addByte(set, c, icase_);
        }
    }

    NodePtr parseBracket() {
        advance();  // '['
        bool negate = false;
        if (!eof() && peek() == '^') {
            negate = true;
            advance();
        }
        ByteSet set = blankSet();
        bool first = true;
        bool closed = false;
        while (!eof()) {
            char c = peek();
            if (c == ']' && !first) {
                advance();
                closed = true;
                break;
            }
            first = false;
            if (c == '[' && (peek(1) == ':' || peek(1) == '.' || peek(1) == '=')) {
                char kind = peek(1);
                size_t j = i_ + 2;
                while (j + 1 < pat_.size() && !(pat_[j] == kind && pat_[j + 1] == ']')) ++j;
                if (j + 1 >= pat_.size()) fail("unbalanced [");
                std::string name = pat_.substr(i_ + 2, j - (i_ + 2));
                i_ = j + 2;
                if (kind == ':') {
                    addNamedClass(set, name);
                } else {
                    if (name.size() != 1) fail("invalid collating element");
                    addByte(set, (unsigned char)name[0], icase_);
                }
                continue;
            }
            unsigned char lo;
            if (c == '\\') {
                advance();
                if (eof()) fail("invalid trailing backslash");
                lo = decodeEscape();
            } else {
                lo = (unsigned char)c;
                advance();
            }
            if (!eof() && peek() == '-' && i_ + 1 < pat_.size() && peek(1) != ']') {
                advance();  // '-'
                unsigned char hi;
                if (peek() == '\\') {
                    advance();
                    if (eof()) fail("invalid trailing backslash");
                    hi = decodeEscape();
                } else {
                    hi = (unsigned char)peek();
                    advance();
                }
                if (lo > hi) fail("invalid range endpoint");
                for (int v = lo; v <= hi; ++v) addByte(set, (unsigned char)v, icase_);
            } else {
                addByte(set, lo, icase_);
            }
        }
        if (!closed) fail("unbalanced [");
        if (negate)
            for (size_t v = 0; v < set.size(); ++v) set[v] = set[v] ? 0 : 1;
        return setNode(std::move(set));
    }
};

// ----------------------------------------------------------- the compiler

class ReCompiler {
public:
    explicit ReCompiler(RegexData& data) : data_(data) {}

    void emitRegex(const Node* root) {
        data_.code.clear();
        data_.sets.clear();
        emitSave(0);
        emitNode(root);
        emitSave(1);
        RegexInst m;
        m.op = RegexInst::Match;
        data_.code.push_back(m);
    }

private:
    RegexData& data_;

    int emit(RegexInst in) {
        data_.code.push_back(in);
        return (int)data_.code.size() - 1;
    }

    void emitSave(int slot) {
        RegexInst in;
        in.op = RegexInst::Save;
        in.a = slot;
        emit(in);
    }

    void emitNode(const Node* n) {
        switch (n->kind) {
            case Node::Char: {
                RegexInst in;
                in.op = RegexInst::Char;
                in.ch = n->ch;
                emit(in);
                return;
            }
            case Node::Any: {
                RegexInst in;
                in.op = RegexInst::Any;
                emit(in);
                return;
            }
            case Node::Set: {
                RegexInst in;
                in.op = RegexInst::Class;
                in.set = (int)data_.sets.size();
                data_.sets.push_back(n->bytes);
                emit(in);
                return;
            }
            case Node::Cat:
                for (size_t i = 0; i < n->kids.size(); ++i) emitNode(n->kids[i].get());
                return;
            case Node::Alt:
                emitAlt(n, 0);
                return;
            case Node::Group:
                emitSave(2 * n->group);
                emitNode(n->kids[0].get());
                emitSave(2 * n->group + 1);
                return;
            case Node::Assertion: {
                RegexInst in;
                in.op = RegexInst::Assert;
                in.a = n->assertion;
                emit(in);
                return;
            }
            case Node::Rep:
                emitRep(n);
                return;
        }
    }

    void emitAlt(const Node* n, size_t from) {
        if (from + 1 == n->kids.size()) {
            emitNode(n->kids[from].get());
            return;
        }
        RegexInst sp;
        sp.op = RegexInst::Split;
        int splitAt = emit(sp);
        emitNode(n->kids[from].get());
        RegexInst jp;
        jp.op = RegexInst::Jmp;
        int jmpAt = emit(jp);
        int second = (int)data_.code.size();
        emitAlt(n, from + 1);
        int after = (int)data_.code.size();
        data_.code[(size_t)splitAt].a = splitAt + 1;
        data_.code[(size_t)splitAt].b = second;
        data_.code[(size_t)jmpAt].a = after;
    }

    void emitRep(const Node* n) {
        const Node* kid = n->kids[0].get();
        const int mn = n->min;
        const int mx = n->max;
        if (mx < 0) {
            for (int i = 0; i < mn; ++i) emitNode(kid);
            RegexInst sp;
            sp.op = RegexInst::Split;
            int splitAt = emit(sp);
            emitNode(kid);
            RegexInst jp;
            jp.op = RegexInst::Jmp;
            jp.a = splitAt;
            emit(jp);
            data_.code[(size_t)splitAt].a = splitAt + 1;
            data_.code[(size_t)splitAt].b = (int)data_.code.size();
            return;
        }
        if (mx == 0) return;  // x{0}
        for (int i = 0; i < mn; ++i) emitNode(kid);
        std::vector<int> patches;
        for (int i = mn; i < mx; ++i) {
            RegexInst sp;
            sp.op = RegexInst::Split;
            patches.push_back(emit(sp));
            emitNode(kid);
        }
        int after = (int)data_.code.size();
        for (size_t i = 0; i < patches.size(); ++i) {
            data_.code[(size_t)patches[i]].a = patches[i] + 1;
            data_.code[(size_t)patches[i]].b = after;
        }
    }
};

}  // namespace

RegexData compileRegexProgram(const std::string& pattern, bool icase) {
    ReParser parser(pattern, icase);
    NodePtr root = parser.parse();
    RegexData data;
    ReCompiler compiler(data);
    compiler.emitRegex(root.get());
    data.groups = parser.groups();
    return data;
}

std::string RegexMatch::group(int g, const std::string& subject) const {
    if (!matched(g)) return std::string();
    size_t b = (size_t)caps[(size_t)2 * g];
    size_t e = (size_t)caps[(size_t)2 * g + 1];
    return subject.substr(b, e - b);
}

// --------------------------------------------------------------- matching

Regex::Regex(const std::string& pattern, bool icase) : icase_(icase) {
    RegexData data = compileRegexProgram(pattern, icase);
    prog_ = std::move(data.code);
    sets_ = std::move(data.sets);
    groups_ = data.groups;
}

bool Regex::assertHolds(int kind, size_t pos, const std::string& s) {
    const bool left = pos > 0 && isWordByte((unsigned char)s[pos - 1]);
    const bool right = pos < s.size() && isWordByte((unsigned char)s[pos]);
    switch (kind) {
        case ASS_BOL: return pos == 0;
        case ASS_EOL: return pos == s.size();
        case ASS_WORDB: return left != right;
        case ASS_NWORDB: return left == right;
        case ASS_WSTART: return right && !left;
        case ASS_WEND: return left && !right;
    }
    return false;
}

// Follows every epsilon transition from `pc', adding the threads that stop
// at a consuming instruction (or Match) to `list'.  This is a depth-first
// walk done with an explicit stack: pushing a Split's second branch before
// its first makes the first branch (and everything it reaches) come out
// first, which is the same priority order the recursive form produced.
void Regex::closure(std::vector<Thread>& list, std::vector<char>& seen, std::vector<Pending>& work,
                    int pc, size_t pos, size_t start, const CaptureSet& caps, const std::string& s,
                    bool wantCaps) const {
    work.clear();
    work.push_back(Pending{pc, caps});
    while (!work.empty()) {
        Pending cur = std::move(work.back());
        work.pop_back();
        if (seen[(size_t)cur.pc]) continue;
        seen[(size_t)cur.pc] = 1;
        const RegexInst& in = prog_[(size_t)cur.pc];
        switch (in.op) {
            case RegexInst::Jmp:
                work.push_back(Pending{in.a, std::move(cur.caps)});
                break;
            case RegexInst::Split:
                work.push_back(Pending{in.b, cur.caps});
                work.push_back(Pending{in.a, std::move(cur.caps)});
                break;
            case RegexInst::Save:
                if (wantCaps && in.a >= 0 && in.a < cur.caps.size()) cur.caps.set(in.a, (long)pos);
                work.push_back(Pending{cur.pc + 1, std::move(cur.caps)});
                break;
            case RegexInst::Assert:
                if (assertHolds(in.a, pos, s)) work.push_back(Pending{cur.pc + 1, std::move(cur.caps)});
                break;
            default:
                list.push_back(Thread{cur.pc, start, std::move(cur.caps)});
        }
    }
}

bool Regex::search(const std::string& s, size_t from, RegexMatch& out, bool caps) const {
    if (from > s.size()) return false;
    const bool wantCaps = caps && groups_ > 0;
    std::vector<Thread> cur, next;
    std::vector<Pending> work;
    std::vector<char> seen(prog_.size(), 0);
    CaptureSet none;
    none.reset(wantCaps ? 2 * (groups_ + 1) : 0);
    bool matched = false;
    CaptureSet bestCaps;
    size_t bestBegin = 0;
    size_t bestEnd = 0;

    for (size_t pos = from;; ++pos) {
        std::fill(seen.begin(), seen.end(), 0);
        cur.clear();
        for (size_t k = 0; k < next.size(); ++k)
            closure(cur, seen, work, next[k].pc, pos, next[k].start, next[k].caps, s, wantCaps);
        if (!matched) closure(cur, seen, work, 0, pos, pos, none, s, wantCaps);
        if (cur.empty()) {
            // Nothing can match here; move the start position along.  (An
            // assertion that fails leaves no threads behind either.)
            if (matched || pos >= s.size()) break;
            next.clear();
            continue;
        }

        // The list is ordered by start position (earlier starts first) and,
        // within one start, by priority.  So the first Match here comes from
        // the earliest start that matches at this position.  A thread that
        // began earlier than the current best may still be running and match
        // later; when it does it replaces the best, because it is further left.
        // A later end from the same start replaces it too, which gives
        // leftmost-longest matching overall.
        for (size_t k = 0; k < cur.size(); ++k) {
            if (prog_[(size_t)cur[k].pc].op != RegexInst::Match) continue;
            if (matched && cur[k].start > bestBegin) continue;
            matched = true;
            bestBegin = cur[k].start;
            bestEnd = pos;
            bestCaps = cur[k].caps;
            break;
        }

        if (pos >= s.size()) break;
        const unsigned char ch = (unsigned char)s[pos];
        next.clear();
        for (size_t k = 0; k < cur.size(); ++k) {
            // Threads that started after the best match can never beat it;
            // threads that started at or before it are kept.
            if (matched && cur[k].start > bestBegin) continue;
            const RegexInst& in = prog_[(size_t)cur[k].pc];
            bool ok = false;
            switch (in.op) {
                case RegexInst::Char:
                    ok = icase_ ? std::tolower((unsigned char)in.ch) == std::tolower(ch)
                                : in.ch == ch;
                    break;
                case RegexInst::Any: ok = true; break;
                case RegexInst::Class: ok = sets_[(size_t)in.set][ch] != 0; break;
                default: continue;
            }
            if (ok) next.push_back(Thread{cur[k].pc + 1, cur[k].start, cur[k].caps});
        }
        if (next.empty() && matched) break;
    }

    if (!matched) return false;
    if (wantCaps) {
        out.caps.assign((size_t)bestCaps.size(), -1);
        for (int i = 0; i < bestCaps.size(); ++i) out.caps[(size_t)i] = bestCaps.get(i);
    } else {
        // Group 0 is always available, even when groups are not tracked.
        out.caps.assign(2, -1);
        out.caps[0] = (long)bestBegin;
        out.caps[1] = (long)bestEnd;
    }
    out.begin = bestBegin;
    out.end = bestEnd;
    return true;
}

}  // namespace awk
