# mawk

**mawk** is an awk interpreter written in portable C++17. It aims to behave like **GNU awk (gawk)**: it supports the POSIX awk language plus most of gawk's everyday extensions. It is built primarily with Microsoft Visual C++ on Windows, and it also builds with GCC and Clang on Linux and macOS.

It is a single self-contained executable with no dependencies beyond the C++ standard library and the operating system. That includes its own regular-expression engine.

> **Name note:** the default program name is `mawk`, which is also the name of an unrelated, well-known awk implementation. To build under another name, define `AWK_PROGNAME` at compile time (see *Building*).

---

## Contents

1. Features
2. Quick start
3. Building
4. Usage
5. How the code is organised
6. Design notes
7. gawk compatibility
8. Testing
9. Exit status
10. Known limitations

---

## 1. Features

- **The complete awk language:**
  - patterns and actions, and range patterns (`/a/, /b/`)
  - `BEGIN` and `END`
  - user-defined functions, with arrays passed by reference
  - associative arrays and multi-dimensional subscripts (`a[i, j]`)
  - every form of `getline`
  - output redirection (`>`, `>>`, `|`)
  - `printf` with the full set of conversions
- **gawk extensions:**
  - `BEGINFILE` / `ENDFILE`, `nextfile`
  - `switch` / `case` / `default`
  - true arrays of arrays (`a[i][j]`)
  - `IGNORECASE`, `RT`, `ARGIND`, `ERRNO`
  - `FPAT`, `FIELDWIDTHS`, and regular expressions as `RS`
  - `gensub()`, `patsplit()`, `asort()` / `asorti()` (including the `@val_*` / `@ind_*` orders and user comparison functions)
  - `typeof()`, `isarray()`, the bitwise functions, `strtonum()`, `systime()`, `strftime()`, `mktime()`
  - the array argument of `match()` and the separators argument of `split()`
- **Its own regular-expression engine:** POSIX extended regular expressions with leftmost-longest matching, plus the GNU operators gawk supports (`\y \B \< \> \w \W \s \S` and the buffer anchors). Matching uses a Pike virtual machine, so its running time is always proportional to pattern size times input size: no pattern can make it backtrack exponentially.
- **Streaming input:** records are processed as soon as they arrive. Pipelines, `tail -f` and interactive input work, and memory use is set by the longest record, not by the size of the input.
- **Robustness:**
  - deep recursion ends in an error message rather than a crash
  - runtime errors and warnings name the program line they happened on (`mawk: line 12: division by zero`)
  - functions that delete the arrays they are working on are handled safely
  - NaN and infinity print the same way on every platform
- **Windows support:**
  - file names, arguments and environment variables containing non-ASCII characters work (UTF-8 internally, wide-character Windows APIs at the edges)
  - output uses LF line endings, so pipelines match Unix awks byte for byte
  - CRLF input files are handled
  - `/dev/stdout` and `/dev/stderr` work as they do on Unix

---

## 2. Quick start

**Windows, in an "x64 Native Tools Command Prompt for VS":**

```bat
cl /nologo /std:c++17 /EHsc /O2 /GL /Gy /DNDEBUG /MT /W3 /D_CRT_SECURE_NO_WARNINGS ^
   main.cpp lexer.cpp parser.cpp interp.cpp regex.cpp /Fe:mawk.exe ^
   /link /LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO

mawk "{ print $1 }" data.txt
```

**Linux or macOS:**

```sh
g++ -std=c++17 -O2 -DNDEBUG -pthread -o mawk main.cpp lexer.cpp parser.cpp interp.cpp regex.cpp
./mawk '{ print $1 }' data.txt
```

---

## 3. Building

The program is five source files and two headers, all in one folder. Building needs no generated files, configuration step or third-party libraries.

### Release builds (optimised, no debug symbols)

| Toolchain | Command |
|---|---|
| **MSVC** | `cl /nologo /std:c++17 /EHsc /O2 /GL /Gy /DNDEBUG /MT /W3 /D_CRT_SECURE_NO_WARNINGS main.cpp lexer.cpp parser.cpp interp.cpp regex.cpp /Fe:mawk.exe /link /LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO` |
| **MinGW-w64** | `g++ -std=c++17 -O2 -DNDEBUG -flto -s -static -o mawk.exe main.cpp lexer.cpp parser.cpp interp.cpp regex.cpp -lshell32` |
| **Linux** | `g++ -std=c++17 -O2 -DNDEBUG -flto -s -pthread -o mawk main.cpp lexer.cpp parser.cpp interp.cpp regex.cpp` |
| **macOS** | `clang++ -std=c++17 -O2 -DNDEBUG -flto -o mawk main.cpp lexer.cpp parser.cpp interp.cpp regex.cpp && strip mawk` |

What the MSVC options do:

- `/O2`: optimises for speed.
- `/GL` with `/LTCG`: whole-program (link-time) optimisation.
- `/Gy` with `/OPT:REF /OPT:ICF`: removes unused functions and merges identical ones.
- `/MT`: builds the C runtime into the executable, so it runs without the Visual C++ Redistributable. Use `/MD` instead for a smaller executable that needs the redistributable.
- `shell32.lib` is linked automatically through a `#pragma` in `main.cpp`.

### Debug builds

For MSVC, replace the optimisation options with `/Od /Zi /MTd` and add `/DEBUG` after `/link`. For GCC or Clang, use `-O0 -g`.

### Build-time settings

These macros, defined in `awk.h`, can be overridden on the compiler command line:

| Macro | Default | Purpose |
|---|---|---|
| `AWK_PROGNAME` | `"mawk"` | Name shown by `--version` and `--help` and in error messages |
| `AWK_VERSION` | `"1.0.1"` | Version string |
| `AWK_AUTHOR` | `"Glenn Madine"` | Author shown by `--version` |

For example, with MSVC: `/DAWK_PROGNAME=\"gawk\"`; with GCC: `-DAWK_PROGNAME='"gawk"'`.

---

## 4. Usage

```text
mawk [-F fs] [-v var=value] 'program' [file ...]
mawk [-F fs] [-v var=value] -f programfile [file ...]
mawk (-h | --help)
mawk (-V | --version)
```

| Option | Meaning |
|---|---|
| `-F fs` | Sets the field separator `FS`. Escape sequences are processed, so `-F '\t'` means tab. |
| `-v var=value` | Assigns a variable before `BEGIN` runs. The value is processed for escape sequences, and it compares as a number when it looks like one. An invalid variable name is a fatal error. |
| `-f file` | Reads the program from a file. Can be given more than once; `-f -` reads the program from standard input. |
| `--` | Ends option processing. |
| `-h`, `--help` | Prints usage to standard output. |
| `-V`, `--version` | Prints the version, build date and author. |

The options can also be written attached to their values: `-F:`, `-vX=1`, `-fprog.awk`.

The operands after the program are input files, processed in order. An operand of the form `var=value` is an assignment that takes effect when the operand is reached. `-` or `/dev/stdin` means standard input. With no file operands, standard input is read.

### Examples

```sh
mawk '{ total += $3 } END { print total }' sales.txt
mawk -F, -v min=100 '$2 > min { print $1 }' data.csv
mawk 'BEGIN { FPAT = "([^,]*)|(\"[^\"]*\")" } { print $2 }' quoted.csv
mawk '{ n = split($0, w, /[^[:alpha:]]+/); for (i = 1; i <= n; i++) c[tolower(w[i])]++ }
      END { for (k in c) print c[k], k }' book.txt
tail -f app.log | mawk '/ERROR/ { print; fflush() }'
```

### Quoting on Windows

`cmd.exe` doesn't treat single quotes as quotes. Either put the program in double quotes, or (usually easier) put it in a file and run it with `-f`:

```bat
mawk "{ print $1 }" data.txt
mawk -f report.awk data.txt
```

### Special file names

| Name | Meaning |
|---|---|
| `/dev/stdout`, `/dev/stderr` | Standard output and standard error, on every platform |
| `-`, `/dev/stdin` | Standard input, as an operand or with `getline <` |

---

## 5. How the code is organised

| File | Lines | Role |
|---|---:|---|
| `main.cpp` | ~315 | Command line, reading the program, running the interpreter on a large-stack thread |
| `awk.h` | ~610 | Shared declarations: values, cells, tokens, syntax tree, platform layer, the `Interp` class |
| `lexer.cpp` | ~410 | Tokenizer: string and regexp literals, numbers, keywords, operators |
| `parser.cpp` | ~1120 | Recursive-descent parser that builds the syntax tree |
| `interp.cpp` | ~3110 | Tree-walking interpreter, builtins, I/O, platform layer |
| `regex.h` / `regex.cpp` | ~110 / ~700 | Regular-expression parser, compiler and Pike VM |
| `regress.sh` | ~250 | Regression test script (POSIX shell) |

### From source text to output

1. **`main.cpp`** reads the options and program text. It then starts a thread with a 512 MB stack (64 MB on 32-bit builds) and runs everything else on it. The memory is reserved, not committed, until it is used.
2. **`lexer.cpp`** turns the source into tokens. The parser tells it whether an operand is expected at each point, which is how it knows whether `/` starts a regexp literal or means division.
3. **`parser.cpp`** builds `Rule`, `Function`, `Stmt` and `Expr` nodes. One function handles each precedence level, from assignment down to `^`. Along the way it:
   - records the parameter slot of each variable used inside a function
   - works out which function parameters are used as arrays
   - checks regexp constants
   - reports gawk's parse-time errors, such as a function name used as a variable, chained comparisons, a duplicate `case` or an assignment to something that can't be assigned
4. **`interp.cpp`** runs the program: `BEGIN`, then the main input loop (with `BEGINFILE` and `ENDFILE`), then `END`.
5. **`regex.cpp`** compiles each pattern to bytecode once; the interpreter caches compiled patterns.

---

## 6. Design notes

### Values

A `Value` can carry a number, a string, or both. Data read from input (fields, `getline`, `ARGV`, `ENVIRON`, `-v` values) is a **strnum**: a string that also has a numeric value when it looks like a number. That is what makes `$1 == 10` compare numerically while `"10" < "9"` compares as strings.

Converting a number to a string uses `CONVFMT` (or `OFMT` for `print`). Like gawk, any format is accepted, `%d` included, and integer values always print in full.

### Variables and arrays

Every variable is a `Cell`, which holds either a scalar or a map of child cells, so arrays nest to any depth. Cells are always held by `std::shared_ptr`. Code that is working on a cell (a function parameter, a `for (k in a)` loop, `asort()`) therefore keeps it alive even if the program deletes the array that contained it.

Variables are resolved once:

- A function parameter is found through its slot number, recorded by the parser.
- A global variable's cell is looked up on first use and then cached in the syntax tree.
- The built-in variables that have side effects (`NF`, `FS`, `FPAT`, `FIELDWIDTHS`) go through `getVar()` / `setVar()`.

### Control flow

Statements return a status (`Ctl::Normal`, `Break`, `Continue`, `Next`, `NextFile`, `Return`, `Exit`) instead of throwing exceptions, which keeps `return` and `next` as cheap as any other statement. Only when `next`, `nextfile` or `exit` happens inside a user function, in the middle of an expression, is it thrown as an exception to get back to the rule that is running.

Assignment targets are resolved once (`LRef`), so `a[i++] += 1` and `sub(/x/, "y", a[i++])` evaluate `i++` exactly once.

### Fields and records

How a record splits into fields is fixed when the record is read: whichever of `FS`, `FPAT` or `FIELDWIDTHS` was assigned last. Changing `FS` therefore affects the next record, as POSIX requires. Fields are split only when first used.

`RS` can be:

- a single character
- the empty string (paragraph mode, where newline also separates fields when `FS` is a single character)
- a regular expression

`RT` holds the text that ended each record.

### Input

Each input source is a `Reader` that reads chunks as they become available. A record is returned as soon as its terminator arrives. When `RS` is a regular expression, a match that touches the end of the buffered data waits for more input, because the match might continue.

A trailing CR is removed from records, so CRLF files behave the same on every platform. Standard input is read in binary mode when it is redirected, and in text mode when it is a console, so Ctrl-Z still ends typed input.

### Output

Output files and pipes are C `FILE*` streams opened through the platform layer. Output to a pipe is flushed after every write, so the command sees each line as it is printed.

`system()` and opening a pipe first flush all pending output, so a command always sees what was written before it. At exit, files and pipes are closed before standard output is flushed for the last time, which matches gawk's ordering.

### Regular expressions

`regex.cpp` parses a pattern into a tree, compiles it to bytecode instructions, and runs it on a Pike VM: a simulation of all possible match paths in parallel.

- **Leftmost-longest matching:** threads are kept in order of start position; earlier starts take priority, and longer ends replace shorter ones.
- **No recursion:** the epsilon-closure step uses an explicit stack, so long chains of optional items cannot overflow the machine stack.
- **Captures only when needed:** capture groups are tracked only when the caller needs them (`gensub`, `match` with an array), and patterns with up to three groups store them without heap allocation.
- **Bounded cache:** compiled patterns are cached per (pattern, `IGNORECASE`) pair, and the cache is cleared when it reaches 500 entries. A program that builds patterns from its input therefore can't grow memory without limit.

### Stack safety

`stackInit()` records the base of the interpreter thread's stack, and `stackCheck()` runs at every level of recursion: expression and statement evaluation, function calls, the parser, and the regex compiler. When the budget is used up it raises an ordinary error ("function calls or expressions nested too deeply"). Unbounded recursion therefore ends with a message and exit status 2, not a crash. Even an unoptimised build handles 100,000 levels of awk function recursion.

### Platform layer

All operating-system access goes through a small set of functions near the top of `interp.cpp`: `openFile`, `openReadFd`, `readFd`, `openPipe`, `closePipe`, `runSystem` and `environmentStrings`.

- **On Windows** these convert between UTF-8 and UTF-16 and call the wide-character APIs (`_wfopen`, `_wopen`, `_wpopen`, `_wsystem`, `GetEnvironmentStringsW`). Command-line arguments are read with `CommandLineToArgvW`.
- **On POSIX systems** they call the standard functions, and convert the status from `system()` / `pclose()` into awk's exit status: the exit code, or 256 plus the signal number.

---

## 7. gawk compatibility

The interpreter has been compared program by program with **gawk 5.2.1**: several hundred test programs, checking both output and exit status. Apart from the deliberate differences below, all of them produce identical results.

### Supported built-in variables

`ARGC` `ARGIND` `ARGV` `CONVFMT` `ENVIRON` `ERRNO` `FIELDWIDTHS` `FILENAME` `FNR` `FPAT` `FS` `IGNORECASE` `NF` `NR` `OFMT` `OFS` `ORS` `RLENGTH` `RS` `RSTART` `RT` `SUBSEP`

### Supported built-in functions

| Kind | Functions |
|---|---|
| String | `length` `substr` `index` `split` `patsplit` `sprintf` `sub` `gsub` `gensub` `match` `tolower` `toupper` `strtonum` |
| Arithmetic | `sin` `cos` `atan2` `exp` `log` `sqrt` `int` `rand` `srand` |
| Bitwise | `and` `or` `xor` `compl` `lshift` `rshift` |
| Arrays and types | `asort` `asorti` `isarray` `typeof` |
| Time | `systime` `strftime` `mktime` |
| I/O | `close` `fflush` `system` |

### Deliberate differences from gawk

| Situation | gawk 5.2.1 | mawk |
|---|---|---|
| A function deletes or `split()`s the array that holds a subarray it was passed | Crashes (segmentation fault) | Works correctly |
| Unbounded recursion | Runs out of memory and is killed | Error message, exit status 2 |
| Very long chains of optional regex items, e.g. `(a?){20000}` | Crashes | Works |
| CRLF input in paragraph mode (`RS = ""`) on Unix | CRs are kept as data | CRs are removed, as on Windows |

### Not supported

- `PROCINFO`. In particular, `PROCINFO["sorted_in"]` is ignored, so `for (k in a)` visits keys in string order (`1`, `10`, `2`, …). awk leaves this order unspecified.
- `@include`, `@load`, `@namespace` and indirect function calls (`@f()`).
- Two-way pipes (`|&`) and network special files (`/inet/...`).
- `printf` positional arguments (`%1$s`) and `close(cmd, "to")`.
- Long options other than `--help` and `--version` (`--posix`, `--lint`, …), and the `-e`, `-i` and `-l` options.
- Arbitrary-precision arithmetic (`-M`): all numbers are IEEE doubles, as in gawk's default mode.
- Locale-aware character handling: strings are bytes, and character classes follow the C locale.

---

## 8. Testing

`regress.sh` is a POSIX shell script with 109 regression tests, one or more for every fix made to the interpreter. It covers:

- parsing and the lexer
- field splitting and record reading
- `printf`
- regular expressions
- `getline` and pipes
- memory safety and deep recursion
- the behaviours verified against gawk
- the line numbers in runtime errors and warnings

```sh
sh regress.sh ./mawk            # Linux / macOS
sh regress.sh ./mawk.exe        # Windows, from Git Bash
RUNNER=wine sh regress.sh mawk.exe   # a Windows build tested from Linux
```

When the interpreter under test is a Windows build, the tests that depend on Unix commands (`cat`, `sleep`, a POSIX shell for `system()`) are skipped automatically.

Tests marked **[beyond gawk]** check the deliberate differences listed above. When the script is pointed at gawk itself, those seven tests are expected to fail, and so are the twelve line-number tests, because gawk writes `prog.awk:12:` rather than `line 12:`. All the others pass.

---

## 9. Exit status

| Status | Meaning |
|---|---|
| `0` | Normal completion (or the value given to `exit`) |
| `n` | The value given to `exit n`; a bare `exit` keeps any status set earlier |
| `1` | Syntax error in the program (nothing has run yet) |
| `2` | Fatal runtime error, for example an input file that cannot be opened, a bad dynamic regular expression, or `printf` running out of arguments |

### Error messages

Every message goes to standard error and starts with the program name. Messages about the program say which line of the program text they concern:

```text
mawk: syntax error at line 3: expected ')' (at })           # exit status 1, nothing ran
mawk: line 7: division by zero                              # exit status 2
mawk: line 2: warning: log: received negative argument -1   # the program carries on
mawk: cannot open file `data.txt' for reading: No such file or directory
```

The parser records the line each statement and each rule starts on. While the program runs, the interpreter keeps track of the statement being executed, so a runtime error or warning names:

- the line of the statement that failed. A statement split over several lines is reported by its first line.
- inside a function, the line within the function, not the line of the call.
- for a failing pattern (`$0 ~ r` with a bad expression in `r`), the line of the rule.
- for a `while` or `for` loop, the loop's own line when the condition or the increment fails, even after the body has run.

Messages about input files and other things outside the program text, such as the last example, have no line. Line numbers match gawk's in every case compared, and AwkIDE recognises this form and jumps to the line.

---

## 10. Known limitations

- **Performance:** the interpreter walks the syntax tree directly. In measurements on Linux it is roughly 3 times slower than gawk on loops and function calls, and about 5 times slower on field splitting. Compiling to bytecode and splitting fields on demand would close most of that gap.
- **Byte strings:** `length()`, `substr()` and `index()` count bytes, not characters, so UTF-8 text with non-ASCII characters is measured in bytes.
- **Console output on Windows:** non-ASCII text is written as UTF-8 bytes. A console shows it correctly only when its code page is UTF-8 (`chcp 65001`).
