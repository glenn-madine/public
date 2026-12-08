#!/bin/sh
# regress.sh -- regression tests for the interpreter's bug fixes.
# Usage: sh regress.sh [path-to-interpreter]      (default: ./mawk)
# Runs under any POSIX shell: Linux, WSL, or Git Bash on Windows.  To test a
# Windows build from Linux, set RUNNER, e.g.  RUNNER=wine sh regress.sh mawk.exe
# Tests that depend on Unix commands (cat, sleep, a POSIX shell for system())
# are skipped when the interpreter is a Windows build.

AWK=${1:-./mawk}
pass=0
fail=0
skipped=0

# Runs the interpreter under test (through $RUNNER when set).
A() { ${RUNNER:+$RUNNER} "$AWK" "$@"; }

ON_WINDOWS=no
[ "$(A 'BEGIN { printf "%s", ENVIRON["OS"] }' 2>/dev/null)" = "Windows_NT" ] && ON_WINDOWS=yes
unix_only() {
    if [ "$ON_WINDOWS" = yes ]; then skipped=$((skipped + 1)); printf 'skip  %s\n' "$1"; return 1; fi
    return 0
}

# check NAME EXPECTED ACTUAL
check() {
    if [ "$2" = "$3" ]; then
        pass=$((pass + 1))
        printf 'ok    %s\n' "$1"
    else
        fail=$((fail + 1))
        printf 'FAIL  %s\n      expected: [%s]\n      got:      [%s]\n' "$1" "$2" "$3"
    fi
}

TMP=${TMPDIR:-/tmp}/awk_regress.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

# 1. Parenthesized argument lists for printf and print.
echo "== round 1"
check "printf with parens" "x-5" "$(echo x | A '{ printf("%s-%d\n", $1, 5) }' 2>&1)"
check "print with parens"  "a b" "$(A 'BEGIN { print("a", "b") }' 2>&1)"
check "printf parens + redirect" "7" \
    "$(A -v f="$TMP/p.txt" 'BEGIN { printf("%d\n", 7) > f; close(f); getline l < f; print l }' 2>&1)"
check "(i,j) in arr still works" "1" "$(A 'BEGIN { a[1,2]; print ((1,2) in a) }' 2>&1)"

# 2. -v, command-line assignments, ARGV and ENVIRON values are strnum.
check "-v compares numerically" "20" "$(printf '9\n20\n' | A -v n=10 '$1 > n' 2>&1)"
check "-v string stays string" "yes" "$(A -v s=abc 'BEGIN { print (s == "abc" ? "yes" : "no") }' 2>&1)"
printf '9\n20\n' > "$TMP/in.txt"
check "operand assignment numeric" "20" "$(A '$1 > n' n=10 "$TMP/in.txt" 2>&1)"
check "ARGV numeric" "1" "$(A 'BEGIN { print (ARGV[1] > 9) }' 10 2>&1)"
check "ENVIRON numeric" "1" "$(NUMVAR=10 A 'BEGIN { print (ENVIRON["NUMVAR"] > 9) }' 2>&1)"

# 3. Regex matching is leftmost-longest.
check "leftmost over shorter later" "1 4" "$(A 'BEGIN { match("abcd", /abcd|c/); print RSTART, RLENGTH }' 2>&1)"
check "longest at same start" "1 3" "$(A 'BEGIN { match("abc", /a|ab|abc/); print RSTART, RLENGTH }' 2>&1)"
check "gsub leftmost" "X" "$(A 'BEGIN { s = "abcd"; gsub(/abcd|c/, "X", s); print s }' 2>&1)"
check "plain search unchanged" "3 2" "$(A 'BEGIN { match("xxab", /ab/); print RSTART, RLENGTH }' 2>&1)"
check "regex FS" "a|b|c" "$(echo 'a::b:c' | A -F ':+' '{ print $1 "|" $2 "|" $3 }' 2>&1)"

# 4. substr() with a start below 1 or a negative length.  gawk 5.2.1 moves
#    the start up to 1 without shortening the length.
check "substr(s,0,2)"  "[he]"  "$(A 'BEGIN { print "[" substr("hello", 0, 2) "]" }' 2>&1)"
check "substr(s,-1,3)" "[hel]" "$(A 'BEGIN { print "[" substr("hello", -1, 3) "]" }' 2>&1)"
check "substr(s,2,-1)" "[]"    "$(A 'BEGIN { print "[" substr("hello", 2, -1) "]" }' 2>&1)"
check "substr(s,2)"    "[ello]" "$(A 'BEGIN { print "[" substr("hello", 2) "]" }' 2>&1)"
check "substr(s,2,99)" "[ello]" "$(A 'BEGIN { print "[" substr("hello", 2, 99) "]" }' 2>&1)"
check "substr(s,9)"    "[]"    "$(A 'BEGIN { print "[" substr("hello", 9) "]" }' 2>&1)"

# 5. A bare `exit' keeps the status already set.
echo x | A '{ exit 3 } END { exit }' >/dev/null 2>&1
check "bare exit in END keeps 3" "3" "$?"
echo x | A '{ exit 3 } END { exit 4 }' >/dev/null 2>&1
check "exit 4 in END overrides" "4" "$?"
A 'BEGIN { exit }' >/dev/null 2>&1
check "bare exit alone is 0" "0" "$?"

# 6. A ternary inside print keeps `>' as a redirection.
out=$(A -v f="$TMP/t.txt" 'BEGIN { x = 1; print x ? "a" : "b" > f }' 2>&1)
check "ternary: nothing on stdout" "" "$out"
check "ternary: written to file" "a" "$(cat "$TMP/t.txt" 2>/dev/null)"
check "comparison in parens" "1" "$(A 'BEGIN { print (2 > 1) }' 2>&1)"

# 7. Paragraph mode (RS="") on CRLF input.  [beyond gawk on Unix, which keeps
#    the CRs; matches gawk on Windows, which reads text mode]
check "paragraphs, CRLF" "2:a b|c" \
    "$(printf 'a\r\nb\r\n\r\nc\r\n' | A 'BEGIN { RS = "" } { n++; gsub(/\n/, " "); r = r (n > 1 ? "|" : "") $0 } END { print n ":" r }' 2>&1)"
check "paragraphs, LF" "2:a b|c" \
    "$(printf '\n\na\nb\n\n\nc\n\n' | A 'BEGIN { RS = "" } { n++; gsub(/\n/, " "); r = r (n > 1 ? "|" : "") $0 } END { print n ":" r }' 2>&1)"
check "paragraph mode, no CR left" "0" \
    "$(printf 'a\r\nb\r\n\r\nc\r\n' | A 'BEGIN { RS = "" } /\r/ { n++ } END { print n + 0 }' 2>&1)"

# Tests marked [beyond gawk] check behaviour where this interpreter is
# deliberately safer or more Windows-friendly than gawk 5.2.1, which crashes
# or treats CR as data there.  They are expected to fail when the script is
# pointed at gawk itself.
echo "== round 2: crashes [beyond gawk]"
check "fn deletes array holding its ref" "ok" \
    "$(A 'function f(x) { delete a; x[1] = 1; print "ok" } BEGIN { a[1][1] = 1; f(a[1]) }' 2>&1)"
check "fn split()s array holding its ref" "ok" \
    "$(A 'function f(x) { split("", a); x[2] = 5; print "ok" } BEGIN { a[1][1] = 1; f(a[1]) }' 2>&1)"
check "for-in over param, body deletes" "1 2" \
    "$(A 'function g(x,  k, s) { for (k in x) { delete a; s = s (s ? " " : "") k } print s } BEGIN { a[1][1]=1; a[1][2]=2; g(a[1]) }' 2>&1)"
check "subscript fn deletes the array" "5" "$(A 'function d() { delete a; return 1 } BEGIN { a[1][1] = 5; print a[1][d()] }' 2>&1)"
check "asort comparator deletes source" "2 1 3" \
    "$(A 'function c(i1,v1,i2,v2) { delete a; return v1 - v2 } BEGIN { a[1]=3; a[2]=1; n = asort(a, b, "c"); print n, b[1], b[2] }' 2>&1)"
check "recursion depth 100000" "0" "$(A 'function f(n) { return n ? f(n-1) : 0 } BEGIN { print f(100000) }' 2>&1)"
out=$(A 'function f(n) { return f(n+1) } BEGIN { f(1) }' 2>&1); rc=$?
check "infinite recursion: message, not crash" "2:nested too deeply" "$rc:$(echo "$out" | grep -o 'nested too deeply')"
check "regex (a?){20000}b" "1" "$(A 'BEGIN { print ("b" ~ /(a?){20000}b/) }' 2>&1)"
deep=$(i=0; while [ $i -lt 2000 ]; do printf '('; i=$((i+1)); done; printf 'a'; i=0; while [ $i -lt 2000 ]; do printf ')'; i=$((i+1)); done)
check "2000 nested regex groups" "1" "$(A "BEGIN { print (\"a\" ~ /$deep/) }" 2>&1)"

echo "== round 2: evaluated once"
check "a[i++] += 5" "2 1=5" "$(A 'BEGIN { i=1; a[i++] += 5; printf "%d", i; for (k in a) printf " %s=%s", k, a[k]; print "" }' 2>&1)"
check "a[i++]++" "2 1=1" "$(A 'BEGIN { i=1; a[i++]++; printf "%d", i; for (k in a) printf " %s=%s", k, a[k]; print "" }' 2>&1)"
check "sub() on a[i++]" "2 Z y" "$(A 'BEGIN { i=1; a[1]="x"; a[2]="y"; sub(/./, "Z", a[i++]); print i, a[1], a[2] }' 2>&1)"
check '$(i++) += 1' "2 11 20 30" "$(echo '10 20 30' | A '{ i=1; $(i++) += 1; print i, $0 }' 2>&1)"
check "split(s, a[i++])" "2 2" "$(A 'BEGIN { i=1; split("x y", a[i++]); print i, length(a[1]) }' 2>&1)"

echo "== round 2: I/O"
check "cmd | getline leaves NR (as gawk)" "1 1 x" "$(echo a | A 'NR == 1 { "echo x" | getline; print NR, FNR, $0 }' 2>&1)"
check "system() exit status" "3" "$(A 'BEGIN { print system("exit 3") }' 2>&1)"
check 'system("") returns 0' "0" "$(A 'BEGIN { print system("") }' 2>&1)"
check "close() on input pipe: status" "0 4" "$(A 'BEGIN { r = ("exit 4" | getline); print r, close("exit 4") }' 2>&1)"
if unix_only "system() sees flushed file"; then
    check "system() sees flushed file" "data" \
        "$(A -v f="$TMP/sys.txt" 'BEGIN { print "data" > f; system("cat " f) }' 2>&1)"
fi
if unix_only "close() on output pipe: status"; then
    check "close() on output pipe: status" "3" \
        "$(A 'BEGIN { print "x" | "cat >/dev/null; exit 3"; print close("cat >/dev/null; exit 3") }' 2>&1)"
fi
if unix_only "input streams (tail -f style)"; then
    out=$( (echo first; sleep 3; echo second) | timeout 2 "$AWK" '{ print; fflush() }' 2>&1)
    check "input streams (tail -f style)" "first" "$out"
    check '"yes" | getline returns' "y" "$(timeout 5 "$AWK" 'BEGIN { "yes" | getline l; print l; close("yes") }' 2>&1)"
fi
: > "$TMP/empty.txt"
check '$0/NF in END after empty file' "[x y] 2" "$(echo 'x y' | A 'END { print "[" $0 "]", NF }' - "$TMP/empty.txt" 2>&1)"
mkdir -p "$TMP/dir"
check "directory operand skipped" "1" "$(echo z | A '{ n++ } END { print n }' "$TMP/dir" - 2>/dev/null)"
out=$(echo z | A '{ n++ } END { print "END ran" }' "$TMP/no-such-file" - 2>&1); rc=$?
check "missing file is fatal (as gawk)" "2:no END" "$rc:$(echo "$out" | grep -q 'END ran' && echo 'END ran' || echo 'no END')"
check 'getline < "-" reads stdin' "[hi]" "$(echo hi | A 'BEGIN { getline l < "-"; print "[" l "]" }' 2>&1)"
check 'print > "/dev/stderr"' "to-err" "$(A 'BEGIN { print "to-err" > "/dev/stderr"; print "to-out" }' 2>&1 >/dev/null)"
check "stdin with Ctrl-Z byte" "a$(printf '\032')b" "$(printf 'a\032b\n' | A '{ print }' 2>&1)"

echo "== round 2: fields and parsing"
check 'RS="" + FS="," splits on newline' "4" "$(printf 'a,b\nc,d\n' | A 'BEGIN { RS = ""; FS = "," } { print NF }' 2>&1)"
check 'RS="" + regex FS does not' "3" "$(printf 'a,b\nc,d\n' | A 'BEGIN { RS = ""; FS = ",+" } { print NF }' 2>&1)"
out=$(A 'function foo(x) { return x*2 } BEGIN { print foo (3) }' 2>&1); rc=$?
check "foo (3) with a space is an error" "1:called with space" "$rc:$(echo "$out" | grep -o 'called with space')"
check "regex /[[:alpha:]/]/" "1 1 1" "$(A 'BEGIN { print ("/" ~ /[[:alpha:]/]/), ("a" ~ /[]a]/), ("]" ~ /[]a]/) }' 2>&1)"
check "string backslash-newline" "abcd" "$(A 'BEGIN { print "ab\
cd" }' 2>&1)"
check "-v escape processing" "a|b" "$(A -v 'x=a\174b' 'BEGIN { print x }' 2>&1)"
check "-F '\\t' means tab" "b c" "$(printf 'a\tb c\n' | A -F '\t' '{ print $2 }' 2>&1)"
check "operand assignment escapes" "1|2" "$(echo x | A '{ print v }' 'v=1\1742' - 2>&1)"
check "--help on stdout" "yes" "$(A --help 2>/dev/null | grep -qi usage && echo yes || echo no)"
check "ARGV[0] is the program name" "$(basename "$AWK" .exe)" "$(A 'BEGIN { print ARGV[0] }' 2>&1)"
check "extra function args: warning" "1 warning" \
    "$(A 'function f(a) { return a } BEGIN { print f(1, 2) }' 2>&1 | tr '\n' ' ' | sed 's/.*\(warning\).*\n*/\1/;s/^/1 /' | cut -c1-9)"

echo "== round 2: builtins"
check "match() third argument" "ab12 ab 12 3 2" \
    "$(A 'BEGIN { match("ab12", /([a-z]+)([0-9]+)/, m); print m[0], m[1], m[2], m[2, "start"], m[2, "length"] }' 2>&1)"
check "match() clears the array" "0" "$(A 'BEGIN { m[9] = 1; match("x", /y/, m); print length(m) }' 2>&1)"
check "split() fourth argument" "3 - --" "$(A 'BEGIN { n = split("a-b--c", p, /-+/, s); print n, s[1], s[2] }' 2>&1)"
check "split() seps, default FS" "2 [  ][ ][  ]" "$(A 'BEGIN { n = split("  a b  ", p, " ", s); print n, "[" s[0] "][" s[1] "][" s[2] "]" }' 2>&1)"
check "printf %5%" "[%]" "$(A 'BEGIN { printf "[%5%]\n" }' 2>&1)"
check "printf %d 1e20" "100000000000000000000" "$(A 'BEGIN { printf "%d\n", 1e20 }' 2>&1)"
check "printf %d NaN/Inf" "-nan|+inf|-inf" "$(A 'BEGIN { printf "%d|%5d|%x\n", log(-1), -log(0), log(0) }' 2>/dev/null)"
check "printf %x %u of -1" "ffffffffffffffff 18446744073709551615" "$(A 'BEGIN { printf "%x %u\n", -1, -1 }' 2>&1)"
out=$(A 'BEGIN { printf "%s|%d\n", "a" }' 2>&1); rc=$?
check "printf: too few args is fatal" "2:not enough arguments" "$rc:$(echo "$out" | grep -o 'not enough arguments')"
check "printf %s keeps NUL bytes" "3" "$(A 'BEGIN { printf "%s", "a\0b" }' | wc -c | tr -d ' ')"
check "printf widths and *" "ab   |   xy|   7|1  |" "$(A 'BEGIN { printf "%-5s|%5.2s|%*d|%-*d|\n", "ab", "xyz", 4, 7, 3, 1 }' 2>&1)"
check "printf %'d (grouping flag)" "1234567" "$(A "BEGIN { printf \"%'d\\n\", 1234567 }" 2>&1)"
check "printf %c" "Ah  z|" "$(A 'BEGIN { printf "%c%c%3c|\n", 65, "hello", "z" }' 2>&1)"
check "CONVFMT = 5 does not hang" "5" "$(A 'BEGIN { CONVFMT = 5; x = 0.5; print (x "") }' 2>&1)"
out=$(echo x | A '{ print $(1e20) }' 2>&1); rc=$?
check '$(1e20) is an error' "2" "$rc"

echo "== round 3: differences found against gawk 5.2.1"
check "-0 prints as 0" "0 0 0" "$(A 'BEGIN { print -0, int(-0.5), (-0.0 "") }' 2>&1)"
check "infinity is signed" "+inf -inf" "$(A 'BEGIN { print -log(0), log(0) }' 2>&1)"
check "log(-1) warns" "1" "$(A 'BEGIN { x = log(-1) }' 2>&1 | grep -c 'negative argument')"
out=$(A 'BEGIN { x = 1 < 2 < 3 }' 2>&1); rc=$?
check "chained comparison is a syntax error" "1" "$rc"
check "(a < b) < c still works" "1" "$(A 'BEGIN { print ((1 < 2) < 3) }' 2>&1)"
check "regex {,n} means {0,n}" "1 1 1" "$(A 'BEGIN { print ("ab" ~ /a{,2}b/), ("b" ~ /^a{,2}b$/), ("a{,}" ~ /a{,}/) }' 2>&1)"
check '$3 = "c" before any input' "3 [  c]" "$(A 'BEGIN { $3 = "c"; print NF, "[" $0 "]" }' 2>&1)"
out=$(A 'BEGIN { print ("a" ~ /a(/) }' 2>&1); rc=$?
check "bad regexp constant: syntax error" "1" "$rc"
out=$(A 'BEGIN { r = "a("; print ("a" ~ r) }' 2>&1); rc=$?
check "bad dynamic regexp: runtime error" "2" "$rc"
check "CONVFMT/OFMT accept %d" "3|3.70%|  003|  003" \
    "$(A 'BEGIN { x = 3.7; CONVFMT = "%d"; a = x ""; CONVFMT = "%.2f%%"; b = x ""; CONVFMT = "%5.3d"; c = x ""; OFMT = "%d"; print a "|" b "|" c "|" x }' 2>&1)"
out=$(A -v 1bad=2 'BEGIN { print "ran" }' 2>&1); rc=$?
check "-v with an invalid name is fatal" "2" "$rc"
check "NaN/Inf ignore printf width" "[+inf][-inf][      +inf]" "$(A 'BEGIN { printf "[%5d][%-6f][%10s]\n", -log(0), log(0), -log(0) }' 2>&1)"
out=$(A 'BEGIN { gsub(/a/, "-", s = "aAa") }' 2>&1); rc=$?
check "gsub() target must be assignable" "1" "$rc"
if unix_only "pipe output precedes buffered stdout"; then
    check "pipe output precedes buffered stdout" "a b after" \
        "$(A 'BEGIN { print "b\na" | "sort"; print "after" }' 2>&1 | tr '\n' ' ' | sed 's/ $//')"
fi

# 4. Runtime errors and warnings name the source line ("mawk: line N: ...").
echo "== round 4"
# msg PROGRAM [ARGS...]: stderr with the "<progname>: " prefix removed.
msg() { A "$@" 2>&1 >/dev/null </dev/null | sed 's/^[^ ]*: //'; }
NL='
'
check "runtime error names its line" "line 3: division by zero" \
    "$(msg "BEGIN {${NL}    x = 0${NL}    y = 1 / x${NL}}")"
out=$(A "BEGIN {${NL}  y = 1 / 0${NL}}" 2>/dev/null); rc=$?
check "runtime error still exits 2" "2" "$rc"
check "error inside a function: the function's line" "line 2: division by zero" \
    "$(msg "function f(a) {${NL}    return a / 0${NL}}${NL}BEGIN {${NL}    f(1)${NL}}")"
check "after a call returns: the caller's line" "line 4: division by zero" \
    "$(msg "function g() { return 0 }${NL}BEGIN {${NL}    x = g()${NL}    y = 1 / g()${NL}}")"
check "while condition after the body ran" "line 2: division by zero" \
    "$(msg "BEGIN {${NL}    while (1 / (2 - k)) {${NL}        k++${NL}    }${NL}}")"
check "for increment after the body ran" "line 2: division by zero" \
    "$(msg "BEGIN {${NL}    for (i = 0; i < 3; i += 1 / (1 - i)) {${NL}        n++${NL}    }${NL}}")"
check "error in END names its line" "line 4: division by zero in \`%'" \
    "$(msg "BEGIN { }${NL}END {${NL}    a = 1${NL}    b = a % 0${NL}}")"
echo x > "$TMP/one.txt"
check "error in a rule pattern: the rule's line" "line 2: invalid regexp: unbalanced (: /(/" \
    "$(A "BEGIN { r = \"(\" }${NL}\$0 ~ r { print }" "$TMP/one.txt" 2>&1 >/dev/null | sed 's/^[^ ]*: //')"
check "warning names its line" "line 2: warning: log: received negative argument -1" \
    "$(msg "BEGIN {${NL}    x = log(-1)${NL}}")"
check "warning in a function call: the function's line" \
    "line 3: warning: function \`f' called with more arguments than declared" \
    "$(msg "function f(a) { return a }${NL}BEGIN {${NL}    f(1, 2)${NL}}")"
check "file errors outside the program have no line" \
    "cannot open file \`$TMP/missing' for reading: No such file or directory" \
    "$(A '{ print }' "$TMP/missing" 2>&1 >/dev/null | sed 's/^[^ ]*: //')"
check "-f program file: same line numbers" "line 2: division by zero" \
    "$(printf 'BEGIN {\n  y = 1 %% 1 / 0\n}\n' > "$TMP/p.awk"; A -f "$TMP/p.awk" 2>&1 >/dev/null </dev/null | sed 's/^[^ ]*: //')"

echo
echo "$pass passed, $fail failed, $skipped skipped"
[ "$fail" -eq 0 ]
