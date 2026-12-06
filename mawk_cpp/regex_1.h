// A regular-expression engine for gawk's dialect: POSIX ERE syntax and
// leftmost-longest matching, plus the GNU operators gawk understands
// (\y, \B, \<, \>, \w, \W, \s, \S, \` and \') and hex/octal escapes.
//
// Matching is a Pike VM (threaded NFA simulation), so it runs in time
// proportional to pattern * subject with no backtracking blow-up.
#pragma once

#include <string>
#include <vector>

namespace awk {

struct RegexMatch {
    size_t begin = 0;
    size_t end = 0;
    std::vector<long> caps;  // (start, end) per group; -1 when unset

    int groups() const { return (int)(caps.size() / 2) - 1; }
    bool matched(int g) const {
        return g >= 0 && (size_t)(2 * g + 1) < caps.size() && caps[(size_t)2 * g] >= 0;
    }
    std::string group(int g, const std::string& subject) const;
};

// Capture slots for one VM thread.  Patterns with up to three groups keep
// them inline, so copying a thread never touches the heap.
class CaptureSet {
public:
    static const int INLINE_SLOTS = 8;

    void reset(int slots) {
        n_ = slots;
        if (slots > INLINE_SLOTS) {
            big_.assign((size_t)slots, -1);
        } else {
            for (int i = 0; i < INLINE_SLOTS; ++i) small_[i] = -1;
        }
    }
    int size() const { return n_; }
    long get(int i) const { return i < INLINE_SLOTS ? small_[i] : big_[(size_t)i]; }
    void set(int i, long v) {
        if (i < INLINE_SLOTS)
            small_[i] = v;
        else
            big_[(size_t)i] = v;
    }

private:
    int n_ = 0;
    long small_[INLINE_SLOTS] = {0, 0, 0, 0, 0, 0, 0, 0};
    std::vector<long> big_;
};

struct RegexInst {
    enum Op { Char, Any, Class, Split, Jmp, Save, Assert, Match };
    Op op = Match;
    int a = 0;  // Split/Jmp: target; Save: slot; Assert: kind
    int b = 0;  // Split: second target
    int set = 0;  // Class: index into the byte sets
    unsigned char ch = 0;
};

struct RegexData {
    std::vector<RegexInst> code;
    std::vector<std::vector<char> > sets;  // 256-entry byte sets
    int groups = 0;
};

// Compiles `pattern'; throws std::runtime_error describing the problem.
RegexData compileRegexProgram(const std::string& pattern, bool icase);

class Regex {
public:
    Regex(const std::string& pattern, bool icase);

    // Leftmost-longest match starting at or after `from'.  Capture slots are
    // only tracked when `caps' is set, which keeps the common path (a test, a
    // field split) free of per-thread allocation.
    bool search(const std::string& subject, size_t from, RegexMatch& out,
                bool caps = false) const;

    int groups() const { return groups_; }

private:
    struct Thread {
        int pc;
        size_t start;           // where this thread's match began
        CaptureSet caps;        // unused unless captures are wanted
    };

    std::vector<RegexInst> prog_;
    std::vector<std::vector<char> > sets_;
    int groups_ = 0;
    bool icase_ = false;

    // A pending epsilon-closure step: the explicit stack that replaces
    // recursion, so long chains of optional items cannot overflow the
    // machine stack.
    struct Pending {
        int pc;
        CaptureSet caps;
    };

    void closure(std::vector<Thread>& list, std::vector<char>& seen, std::vector<Pending>& work,
                 int pc, size_t pos, size_t start, const CaptureSet& caps, const std::string& s,
                 bool wantCaps) const;
    static bool assertHolds(int kind, size_t pos, const std::string& s);
};

}  // namespace awk
