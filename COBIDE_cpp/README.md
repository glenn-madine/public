# COB64 and COBIDE

A COBOL compiler for 64-bit Windows, and a Turbo Pascal style IDE to go with it.

| Program | Version | What it is |
|---|---|---|
| **COB64** | 1.4 | Command-line compiler. Turns a COBOL program into a 64-bit `.EXE` by way of Microsoft Assembly (MASM). |
| **COBIDE** | 1.1 | Editor and build environment. Runs COB64 for you and takes you to any errors. |

Author: Glenn Madine. Created January 2, 2027.

## Contents

1. [Quick start](#quick-start)
2. [What is in the folder](#what-is-in-the-folder)
3. [COB64, the compiler](#cob64-the-compiler)
4. [COBIDE, the IDE](#cobide-the-ide)
5. [COBOL language support](#cobol-language-support)
6. [Files on disk](#files-on-disk)
7. [Errors and exit codes](#errors-and-exit-codes)
8. [Known limits](#known-limits)
9. [How it works](#how-it-works)
10. [Troubleshooting](#troubleshooting)

## Quick start

You need 64-bit Windows and Visual Studio, or its Build Tools, with **Desktop development with C++**. That provides `cl`, `ml64` and `link`.

1. Open the **x64 Native Tools Command Prompt for VS**.
2. Run `BUILD.BAT`. It makes `COB64.exe` and `COBIDE.exe`. Keep them in the same folder.
3. Start `COBIDE.exe`, press **F3**, open `SAMPLES\HELLO.CBL` and press **Ctrl+F9** to run it.

Or from the command prompt:

```
COB64 -R SAMPLES\HELLO.CBL
```

To build by hand:

```
cl /nologo /EHsc /std:c++17 /O2 COB64.cpp
cl /nologo /EHsc /std:c++17 /O2 COBIDE.cpp
```

COB64 itself needs `ml64` and `link` on the PATH, as they are in that prompt. COBIDE finds Visual Studio by itself, so you can start it from Explorer.

## What is in the folder

| File | Purpose |
|---|---|
| `BUILD.BAT` | Builds both programs |
| `COB64.cpp` | The compiler, with its run-time library stored inside |
| `COBIDE.cpp` | The IDE |
| `COBRT.PAS` | Source of the run-time library, for reference. It is not needed for the build, and editing it changes nothing: `COB64.cpp` already holds the compiled result. |
| `SAMPLES\` | Example programs |

| Sample | Shows |
|---|---|
| `HELLO.CBL` | Ask for a name and greet it |
| `QUEENS.CBL` | Eight queens puzzle, in free format |
| `LOAN.CBL`, `PAYMENT.CBL` | A program that calls another one |
| `PAYROLL.CBL` | Text files, `SORT` and a report with department totals |
| `SALESRPT.CBL` | `REPORT SECTION` |
| `ENTRY.CBL` | `SCREEN SECTION`: a colour form |
| `ASSETS.CBL`, `PCREC.CPY` | Indexed (ISAM) file, and a copy file |
| `POINTERS.CBL` | Pointers, `ALLOCATE`, `FREE`, `PROCEDURE-POINTER` and `ALTER` |

## COB64, the compiler

```
COB64 [options] filename[.CBL]
```

If you leave the extension off, COB64 tries `.CBL` and then `.COB`.

| Option | Effect |
|---|---|
| *(none)* | Make the `.EXE`, then delete the `.ASM` and `.OBJ` files |
| `-S` | Keep the `.ASM` file |
| `-A` | Write the `.ASM` file only. Does not need `ml64` or `link`. |
| `-K` | Keep the `.OBJ` file |
| `-R` | Run the program after compiling |
| `-free` | The source is free format |
| `-fixed` | The source is fixed format, columns 8 to 72 |
| `-Idir` | Also look in `dir` for copy files and called programs. Can be repeated. |
| `-N` | Leave out the run-time checks on subscripts and reference modification |

What you see when a program compiles:

```
COB64 1.4  COBOL 64-bit Compiler
18 lines -> HELLO.exe
```

Options can also start with `/`, and capitals do not matter. If `ml64` or `link` fails, the `.ASM` file is left in place so you can look at it.

**Fixed or free format.** COB64 normally works this out from the first lines of the source. `>>SOURCE FORMAT IS FREE` also works. In fixed format:

| Columns | Use |
|---|---|
| 1-6 | Sequence number, ignored |
| 7 | `*` or `/` for a comment, `-` to continue a literal, `D` for a debugging line (treated as a comment) |
| 8-72 | Code |
| 73 on | Ignored |

**Called programs.** For `CALL "NAME"`, COB64 looks for `NAME` in the same source file, then for `NAME.CBL` or `NAME.COB` beside the program and in the `-I` folders. It compiles what it finds into the same `.EXE`, so there is nothing to link separately.

## COBIDE, the IDE

```
COBIDE [file ...]
```

You can also drop files onto the window. Started without a file, it reopens what you had open last time.

### Main keys

| Key | Action | Key | Action |
|---|---|---|---|
| F1 | Help contents | Ctrl+F1 | Help on the word at the cursor |
| F2 | Save | F3 | Open |
| F5 | Zoom window | F6 | Next window |
| F8 / Shift+F8 | Next / previous error | F9 | Make (only if something changed) |
| Alt+F9 | Compile | Ctrl+F9 | Run |
| Shift+F9 | View assembly | Ctrl+F2 | Stop the program |
| F10 | Menu | F11 | Outline |
| F12 | Go to definition | Alt+F3 | Close window |
| Ctrl+F / Ctrl+H | Find / replace | Ctrl+L | Search again |
| Ctrl+G | Go to line | Ctrl+/ | Comment lines in or out |
| Ctrl+Z / Ctrl+Shift+Z | Undo / redo | Alt+X | Exit |

**Help | Keyboard** lists the rest, including block commands and markers.

### Menus

| Menu | What is in it |
|---|---|
| File | New, New from template, Open, Save, Save as, Save all, Change dir, Command prompt, recent files, Exit |
| Edit | Undo, Redo, Cut, Copy, Paste, Clear, Select all, Comment in/out |
| Search | Find, Replace, Search again, Go to line, Outline, Go to definition, errors |
| Run | Run, Stop program, Parameters |
| Compile | Compile, Make, Primary file, View assembly, Information |
| Debug | User screen (the program's console), Compiler output |
| Tools | ASCII chart |
| Options | Compiler, Directories, Environment |
| Window | Tile, Cascade, Close all, Size/Move, Zoom, Next, Previous, Close, List |
| Help | Contents, Index, Topic search, Keyboard, About |

### Writing COBOL

- **Colouring** follows the format of the file. In fixed format a line marks column 73, and text past it is grey because the compiler ignores it.
- **Tab** goes to column 8, then 12, 16 and so on.
- **File | New from template** starts a simple program, a file copy, a screen form, a report, a called program or an empty one, in fixed or free format.
- **Outline (F11)** lists divisions, sections, records and paragraphs.
- **Go to definition (F12)** works on data items, paragraphs, files, `COPY` names and `CALL` names. It opens the copy file or called program if that is where the name is.

### Compiling and running

- Changed files are saved before every compile.
- All the compile errors are kept (COB64 reports up to 15). Step through them with F8.
- The program runs in its own console window. If it stops with a run-time error, the cursor goes to the line that failed, even in a called program.
- When the active window holds a copy file or a called program, the IDE compiles the program you compiled last. To choose one yourself, use **Compile | Primary file**.
- **View assembly (Shift+F9)** shows the assembly for the line at the cursor. It works without the Microsoft tools.

### Options

| Dialog | Settings |
|---|---|
| Compiler | Source format, run-time checks, keep the `.ASM` file |
| Directories | Folders for copy files and called programs, location of `COB64.exe`, location of `vcvars64.bat` |
| Environment | Auto-indent, pause when a program ends, reopen files at start, WordStar keys, tab size, font size |

**Run | Parameters** sets the command line for your program. Settings are stored in `%APPDATA%\COBIDE\COBIDE.INI`. Delete that file to go back to the defaults.

## COBOL language support

A small program, in fixed format:

```cobol
       IDENTIFICATION DIVISION.
       PROGRAM-ID. TOTALS.
       DATA DIVISION.
       WORKING-STORAGE SECTION.
       01  I                   PIC 99.
       01  TOTAL               PIC 9(5) VALUE 0.
       01  TOTAL-OUT           PIC ZZ,ZZ9.
       PROCEDURE DIVISION.
       MAIN-PARA.
           PERFORM VARYING I FROM 1 BY 1 UNTIL I > 10
               ADD I TO TOTAL
           END-PERFORM.
           MOVE TOTAL TO TOTAL-OUT.
           DISPLAY "The total is " TOTAL-OUT.
           STOP RUN.
```

### Statements

| Group | Statements |
|---|---|
| Arithmetic | `ADD` `SUBTRACT` `MULTIPLY` `DIVIDE` `COMPUTE` |
| Data | `MOVE` `INITIALIZE` `SET` `STRING` `UNSTRING` `INSPECT` `SEARCH` `SORT` (tables too) |
| Flow | `IF` `EVALUATE` `PERFORM` `GO TO` `ALTER` `CONTINUE` `NEXT SENTENCE` `EXIT` `STOP` |
| Programs | `CALL` `CANCEL` `GOBACK` `EXIT PROGRAM` |
| Keyboard and screen | `ACCEPT` `DISPLAY` |
| Files | `OPEN` `CLOSE` `READ` `WRITE` `REWRITE` `DELETE` `START` `SORT` `MERGE` `RELEASE` `RETURN` |
| Reports | `INITIATE` `GENERATE` `TERMINATE` `SUPPRESS` |
| Memory | `ALLOCATE` `FREE` |

### Data

- **Types:** `DISPLAY`, `COMP` / `BINARY` / `COMP-4`, `COMP-5`, `COMP-3` / `PACKED-DECIMAL`, `COMP-1`, `COMP-2`, `INDEX`, `POINTER`, `PROCEDURE-POINTER`.
- **Level numbers:** 01 to 49, 66 (`RENAMES`), 77, 78 (constants) and 88 (condition names).
- **Clauses:** `OCCURS` (including `DEPENDING ON` and `INDEXED BY`), `REDEFINES`, `JUSTIFIED`, `BLANK WHEN ZERO`, `SIGN`, `EXTERNAL`, `GLOBAL`, `BASED`.
- **Number size:** up to 38 digits, or 18 digits for binary items.
- **Source text:** `COPY` with `REPLACING`, and `REPLACE`.

### Functions

| Group | Functions |
|---|---|
| Math | `ABS` `ACOS` `ASIN` `ATAN` `COS` `E` `EXP` `EXP10` `FACTORIAL` `FRACTION-PART` `INTEGER` `INTEGER-PART` `LOG` `LOG10` `MOD` `PI` `RANDOM` `REM` `SIN` `SQRT` `TAN` |
| Lists and tables | `MAX` `MEAN` `MEDIAN` `MIN` `ORD-MAX` `ORD-MIN` `RANGE` `SUM` |
| Text | `BYTE-LENGTH` `CHAR` `CONCAT` `CONCATENATE` `LENGTH` `LOWER-CASE` `NUMVAL` `NUMVAL-C` `ORD` `REVERSE` `TRIM` `UPPER-CASE` |
| Dates | `CURRENT-DATE` `DATE-OF-INTEGER` `DAY-OF-INTEGER` `INTEGER-OF-DATE` `INTEGER-OF-DAY` |

### Screens

`SCREEN SECTION` describes a form with colours, input fields and attributes such as `REVERSE-VIDEO`, `SECURE` and `REQUIRED`. `ACCEPT screen-name` runs it. Name an item with `CRT STATUS IS` to see which key ended the form:

| Value | Key |
|---|---|
| 0 | Enter |
| 1001 to 1024 | F1 to F24 |
| 2001, 2002 | Page Up, Page Down |
| 2005 | Esc |

### Reports

`REPORT SECTION` supports page and report headings and footings, control headings and footings, detail lines, `SUM`, `GROUP INDICATE` and page breaks.

## Files on disk

| Organization | Layout |
|---|---|
| `LINE SEQUENTIAL` | Ordinary text, one record per line |
| `SEQUENTIAL` | Records one after another, with nothing between them |
| `RELATIVE` | One marker byte before each record: `*` if it is in use, a space if it is empty |
| `INDEXED` | Two files: `NAME.DAT` holds the records, `NAME.IDX` the index |

An indexed file can have up to 8 keys. If the `.IDX` file is missing, or a program was killed while using it, the index is rebuilt the next time the file is opened.

One program at a time can write to a file. Any other program that tries to open it gets file status 37.

### File status

| Code | Meaning | Code | Meaning |
|---|---|---|---|
| 00 | Success | 37 | Access denied, or in use |
| 02 | Done, and the key has a duplicate | 39 | Record size or keys do not match |
| 05 | Optional file is not there | 41 | Already open |
| 10 | End of file | 42 | Not open |
| 21 | Keys out of order, or key changed | 43 | No successful `READ` first |
| 22 | Duplicate key refused | 46 | `READ` after the end |
| 23 | Record not found | 47 | Not open for input |
| 24 | Record number below 1 | 48 | Not open for output |
| 30 | Disk or other error | 49 | Not open for `I-O` |
| 31 | No file name given | 35 | No such file |

If a file has no `FILE STATUS` item and nothing in the program handles the error, the program stops with a message.

## Errors and exit codes

A compile error shows the file, line and position:

```
BAD.CBL(8): Error: TOTALL is not defined.
           MOVE 1 TO TOTALL.
                     ^
```

A run-time error shows the line, and the file if it is not the main program:

```
COBOL run-time error at line 8 of LNSUB.CBL: subscript 9 is out of range (1 to 3)
```

| Exit code | From COB64 | From your program |
|---|---|---|
| 0 | Success | Normal end |
| 1 | Error in the source, or `ml64` or `link` failed | Stopped by a run-time error |
| 2 | Wrong or missing options | |
| other | With `-R`, the exit code of your program | The value of `RETURN-CODE` |

## Known limits

### Refused with an error

- `EXEC SQL`, XML, JSON and object-oriented COBOL
- `COMMUNICATION SECTION`, `ENTRY`, `UNLOCK`, `DELETE FILE`
- National items (`PIC N`)
- `BINARY-CHAR`, `BINARY-SHORT`, `BINARY-DOUBLE` and `COMP-6`
- `TYPEDEF` and `ANY LENGTH`
- `CURSOR IS` in `SPECIAL-NAMES`
- Reading environment variables with `ACCEPT`
- Functions not listed above, such as `WHEN-COMPILED`, `VARIANCE` and `SUBSTITUTE`
- `PROCEDURE DIVISION RETURNING`. Set `RETURN-CODE` in the called program instead; `CALL ... RETURNING item` picks it up.
- `OCCURS` in the `SCREEN SECTION`

### Accepted, but without the usual effect

COB64 gives **no warning** about these, so check old programs for them:

| Feature | What happens |
|---|---|
| `ROUNDED MODE IS ...` | The mode is ignored. Halves always round away from zero. |
| `BLANK WHEN ZERO` on a plain number, such as `PIC 99` | Ignored: zero shows as `00`. It works on edited pictures such as `ZZ9` or `9,999`. |
| `LOCAL-STORAGE SECTION` | Works like `WORKING-STORAGE`: values stay between calls |
| `RECURSIVE` | Ignored. Each program has one copy of its data. |
| `LINAGE` | Ignored. Use a `REPORT SECTION`, or `AFTER ADVANCING PAGE`. |
| `LOCK MODE`, `SHARING` | Ignored. There is no record locking. |
| `ALPHABET`, `COLLATING SEQUENCE` | Ignored. Text is compared and sorted in ASCII order. |
| `BINARY-LONG UNSIGNED` | Treated as signed: 3000000000 becomes -1294967296 |
| `SYNCHRONIZED` | Ignored. No filler bytes are added to a record. |
| `DISPLAY ... UPON PRINTER` | Goes to the screen |
| `RECORD IS VARYING` on a `SEQUENTIAL` file | Record lengths are not stored, so records of different lengths cannot be told apart when read back. `LINE SEQUENTIAL` is fine. |

### Worth knowing

- A result that is too big loses its high digits, unless you use `ON SIZE ERROR`. Dividing by zero leaves the old value.
- A `CALL` to a program COB64 cannot find still compiles. It stops when the call is reached, unless it has `ON EXCEPTION`. This includes `CALL "SYSTEM"`.
- `COMP` and `COMP-X` items are stored with the low byte first, as Intel processors do. IBM and many other compilers store the high byte first, so data files with binary fields cannot be swapped with them as they are.
- `CURRENT-DATE` gives the local date and time. The last five characters, the time zone, are always `00000`.
- `SORT` data and `RELATIVE` files are held in memory, so very large ones need a lot of it.
- COBIDE has no breakpoints or step-by-step debugger.
- COBIDE uses the Windows code page for text. Accented letters in a UTF-8 file will look wrong.

### Testing so far

COB64 was compared with GnuCOBOL, using test programs and randomly generated ones. COBIDE was driven by scripted tests and random keys and mouse actions. Both were tested under a Windows emulator with stand-ins for `ml64` and `link`, not with the Microsoft tools.

## How it works

```
PROGRAM.CBL --COB64--> PROGRAM.ASM --ml64--> PROGRAM.OBJ --link--> PROGRAM.EXE
```

1. **Read.** The source is split into words, and `COPY` and `REPLACE` are applied.
2. **Parse.** The data descriptions become a tree of items with sizes and offsets. The statements become a second tree.
3. **Generate.** Each statement is written as MASM, with its COBOL line as a comment above it.
4. **Add the run-time library.** Decimal arithmetic, editing, files, screens, reports and sorting live in a library of 264 routines. Only the ones a program needs are copied into its `.ASM` file.
5. **Assemble and link.** The program needs no run-time DLL of its own, only Windows' `kernel32.dll`.

The library was written in Pascal (`COBRT.PAS`) and compiled to assembly with TPC64, the Turbo Pascal compiler from the same project. You don't need TPC64 to build or use COB64.

COBIDE is a plain Win32 program that draws its own text-mode screen. It starts COB64 in the background, reads its messages, and runs your program through a second copy of itself in a console window.

## Troubleshooting

| Problem | What to do |
|---|---|
| `cl` is not recognized | Use the **x64 Native Tools Command Prompt for VS**, not an ordinary prompt |
| `The assembly step failed` from COB64 | The same: `ml64` is not on the PATH |
| COBIDE says `ml64.exe and link.exe were not found` | Install **Desktop development with C++**, or set `vcvars64.bat` in **Options \| Directories** |
| COBIDE says `COB64.exe was not found` | Put both programs in one folder, or set the location in **Options \| Directories** |
| `the literal has no closing quote` | The line probably goes past column 72. Split it, or use free format. |
| Correct code gives strange errors | The format may have been guessed wrong. Use `-fixed` or `-free`, or set it in **Options \| Compiler**. |
| A copy file is not found | Put it beside the program, or use `-I` or **Options \| Directories** |
| File status 39 | The program describes other record sizes or keys than the file on disk |
| `Runtime error 216` | A bad memory access, often a parameter the caller did not pass |
