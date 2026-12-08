# AwkIDE

**AwkIDE** is a Windows integrated development environment for awk programs. You write a program in a syntax-highlighted editor, give it test input, press **F5**, and see its output and any errors side by side. It runs **mawk.exe**, and also works with **gawk.exe** or any other `awk.exe`.

It is a native Win32 application written in C++17. It needs no runtime, framework or installer: it is a single `AwkIDE.exe`.

Version 1.0.0 · Glenn Madine

---

## Contents

1. The window
2. Getting started
3. Building
4. Running programs
5. The editor
6. Keyboard shortcuts
7. Settings and files
8. How the code is organised

---

## 1. The window

```text
+------------------------------+----------------------+
| Program        (editor)      | Input                |
|  1  BEGIN { FS = "," }       |  alice,30,NY         |
|  2  { count[$3]++ }          |  bob,25,LA           |
|  3  END { for (c in count)   +----------------------+
|  4      print c, count[c] }  | Output               |
|                              |  NY 1                |
|                              |  LA 1                |
+------------------------------+----------------------+
| Messages   (run log; double-click an error to jump) |
+-----------------------------------------------------+
```

- **Program:** the awk program, with line numbers and syntax colouring. Keywords, patterns (`BEGIN`, `END`, …), built-in functions and variables, strings, regular expressions, numbers, comments and field references (`$1`, `$NF`) each have their own colour.
- **Input:** test data for the program. The Run Options can instead point the program at files, or give it no input at all; the pane turns grey when its text isn't being used.
- **Output:** what the program writes to standard output.
- **Messages:** the command that was run, everything the program or interpreter wrote to standard error, and the exit code and run time. Errors are in red; double-click one that names a line to go to that line.

Drag the bars between the panes to resize them; AwkIDE remembers the layout.

---

## 2. Getting started

1. Build `AwkIDE.exe` (see *Building*), or use a copy you already have.
2. Put `mawk.exe` in the same folder as `AwkIDE.exe`, or anywhere on the `PATH`. AwkIDE also finds `gawk.exe` or `awk.exe` on the `PATH`, and **Tools > Settings** lets you choose any interpreter.
3. Start AwkIDE. On the first run it opens a short sample program with sample input; press **F5** to run it.

You can also open a program from the command line: `AwkIDE.exe myscript.awk`.

---

## 3. Building

There are six `.cpp` files, three headers, and one resource script. There are no third-party libraries.

### Visual Studio

Open `AwkIDE.vcxproj`, choose **Release | x64**, and build. The project uses the C++17 standard, Unicode, a static C runtime (`/MT`, so no Visual C++ Redistributable is needed) and whole-program optimisation, and it links `comctl32`, `comdlg32`, `shell32`, `ole32` and `uuid`.

### Command line (release build)

From an "x64 Native Tools Command Prompt for VS", in the source folder:

```bat
build.cmd
```

`build.cmd` runs these two steps:

```bat
rc /nologo /fo build\AwkIDE.res AwkIDE.rc
cl /nologo /std:c++17 /EHsc /O2 /GL /Gy /DNDEBUG /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /MT /W4 ^
   /Fo:build\ AwkIDE.cpp Editor.cpp Runner.cpp Settings.cpp Util.cpp Reference.cpp build\AwkIDE.res ^
   /Fe:AwkIDE.exe /link /LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO /SUBSYSTEM:WINDOWS /MANIFEST:NO ^
   user32.lib gdi32.lib comctl32.lib comdlg32.lib shell32.lib ole32.lib uuid.lib
```

The manifest (visual styles, per-monitor DPI awareness, Windows 10 compatibility) is embedded by `AwkIDE.rc`, so the linker's own manifest is turned off (`/MANIFEST:NO`).

### MinGW-w64

```sh
windres -O coff -o AwkIDE.res.o AwkIDE.rc
g++ -std=c++17 -O2 -DNDEBUG -s -municode -mwindows -o AwkIDE.exe AwkIDE.cpp Editor.cpp Runner.cpp \
    Settings.cpp Util.cpp Reference.cpp AwkIDE.res.o -static -lcomctl32 -lcomdlg32 -lgdi32 -lole32 -luuid -lshell32
```

### Requirements

Windows 10 or 11. AwkIDE uses the Windows 10 DPI functions, and the version of the rich edit control that ships with Windows 8 and later.

### Tests

`tests/lex_test.cpp` checks the parts that don't depend on Windows: the syntax colouring rules, the command-line quoting, and the recognition of line numbers in error messages from mawk, gawk and the one-true-awk. It builds with any C++17 compiler:

```sh
g++ -std=c++17 -o lex_test tests/lex_test.cpp && ./lex_test
```

---

## 4. Running programs

| Action | How |
|---|---|
| Run | **F5**, the **Run** toolbar button, or **Run > Run** |
| Stop | **Shift+F5**: ends the interpreter and anything it started (`system()`, pipes) |
| Run options | **F6**, or **Run > Run Options** |
| Interpreter version or help | **Run > Interpreter Version** / **Interpreter Help** |

The program that runs is always what is in the editor, saved or not. AwkIDE writes a copy to `AwkIDE_Storage\run\` (keeping the file's name), so the line numbers in error messages match the editor.

### Run Options (F6)

- **Field separator** is passed as `-F`. Escapes such as `\t` work.
- **Variables:** one `name=value` per line, each passed as `-v name=value`.
- **Extra interpreter options** are placed before the program, for example `--posix` for gawk.
- **Extra operands** are placed after the program, for example `n=5` to set a variable between files.
- **Input:**
  - *the Input pane:* its text is saved to `run\input.txt` and given to the program as its input file.
  - *these files:* a list of input files, one per line. **Add Files...** picks them.
  - *no input:* standard input is empty, which suits a program that is all `BEGIN`.
- **Working folder:** where the program runs. If left blank, it is the folder of the saved program, or `AwkIDE_Storage\run` for an unsaved one.

The full command line is shown in the Messages pane at the start of every run, for example:

```text
"C:\Tools\mawk.exe" -F , -v limit=10 -f "C:\Users\glenn\AwkIDE_Storage\run\report.awk" "C:\Users\glenn\AwkIDE_Storage\run\input.txt"
```

### What happens during a run

- **Output streaming:** output appears as the program produces it, so long-running programs show progress. The Output pane holds up to 8 million characters; beyond that, the rest is dropped and a note is added.
- **Standard input:** it is always empty or a file, so a program never sits waiting for keyboard input.
- **Errors:** each line from standard error goes to Messages.
  - Lines that name a program line are recognised in the forms mawk uses (`syntax error at line 3`), gawk uses (`prog.awk:3:`) and the one-true-awk uses (`source line number 3`).
  - After a failed run, AwkIDE jumps to the first such line (this can be turned off in Settings).
  - mawk also names the line in runtime errors and warnings (`mawk: line 12: division by zero`), so double-clicking those jumps to the line too. Messages about files rather than program text, such as an input file that can't be opened, have no line.
- **End of the run:** the exit code and time taken are shown in Messages, the Output header and the status bar.

---

## 5. The editor

- **Syntax colouring:** the visible lines are coloured shortly after each change or scroll, so even very long programs stay responsive. Colouring is not part of the undo history: **Ctrl+Z** undoes only your edits.
- **Line numbers:** click a number to select that line.
- **Auto-indent:** Enter keeps the current indentation and adds a level after `{`. Typing `}` on an otherwise empty line removes a level.
- **Block indent:** with several lines selected, **Tab** indents them all and **Shift+Tab** outdents them, as a single undo step.
- **Tabs or spaces:** by default **Tab** inserts spaces up to the next tab stop. You can change this and the tab width in Settings.
- **Toggle comment** (**Ctrl+/**) adds or removes `# ` on the selected lines.
- **Paste** always inserts plain text.
- **Insert menu:** ready-made blocks for `BEGIN`, `END`, rules, functions, loops, `switch`, `printf`, reading a file or a command with `getline`, `split`, summing a column, counting by key, and CSV fields with `FPAT`. Each block is inserted at the current indentation, with the cursor where you type next.
- **awk Reference** (**F1**): a searchable reference for every statement, built-in function and built-in variable that mawk supports. Pressing F1 in the editor opens it at the word under the cursor.
- **Find and replace:** **Ctrl+F**, **F3** and **Ctrl+H**. Replace All is a single undo step.
- **Go to line:** **Ctrl+G**.
- **Opening files by drag and drop:** dropping a file on the Input pane loads it as input; dropping it anywhere else opens it as the program.
- **Encoding:** files are read as UTF-8 (with or without a byte-order mark), as UTF-16 with a byte-order mark, or in the ANSI code page when they aren't valid UTF-8. They are saved as UTF-8, keeping the file's own line endings (CRLF or LF). The status bar shows which.

---

## 6. Keyboard shortcuts

| Keys | Action |
|---|---|
| Ctrl+N / Ctrl+O / Ctrl+S | New / Open / Save |
| Ctrl+Shift+S | Save As |
| F5 / Shift+F5 | Run / Stop |
| F6 | Run Options |
| F1 | awk Reference (for the word under the cursor) |
| Ctrl+F / F3 / Ctrl+H | Find / Find Next / Replace |
| Ctrl+G | Go To Line |
| Ctrl+/ | Toggle comment |
| Tab / Shift+Tab | Indent / outdent (the selected lines) |
| Ctrl+Z / Ctrl+Y | Undo / Redo |
| Ctrl+1 / Ctrl+2 / Ctrl+3 | Go to the Program / Input / Output pane |

---

## 7. Settings and files

**Tools > Settings** chooses:

- the interpreter: a full path, or a name such as `gawk.exe` to find on the `PATH`. Leave it blank to use `mawk.exe` beside AwkIDE or on the `PATH`.
- the editor font (any fixed-pitch font) and the tab width
- spaces or tab characters
- whether to clear the output before each run
- whether to save before each run
- whether to jump to the first error

Everything AwkIDE keeps is in **`%USERPROFILE%\AwkIDE_Storage`**. **Tools > Open Settings Folder** opens it.

| File | Contents |
|---|---|
| `AwkIDE.ini` | Window size and position, pane sizes, editor settings, interpreter, run options, recent files, the last program opened |
| `input.txt` | The Input pane's text, restored at the next start |
| `run\` | The copies of the program and input given to the interpreter on the last run |

---

## 8. How the code is organised

| File | Role |
|---|---|
| `AwkIDE.cpp` | Main window: layout and splitters, menus, toolbar and status bar, files and recent files, running and collecting output, the Messages pane, dialogs, find and replace |
| `Editor.cpp` | The program editor (rich edit control): syntax colouring of the visible lines, line-number gutter, auto-indent, block indent, comments, snippets, search; and the plain Input and Output panes |
| `AwkLex.h` | awk token rules for colouring, command-line quoting, and line-number recognition in error messages. Portable C++, unit-tested by `tests/lex_test.cpp` |
| `Runner.cpp` | Starts the interpreter with its output connected to pipes, in a job object (so Stop ends everything it started). Reader threads collect stdout and stderr; a worker thread reports the exit code |
| `Reference.cpp` | The awk Reference window and its entries |
| `Settings.cpp` | Loading and saving `AwkIDE.ini` |
| `Util.cpp` | Text encoding, files and paths |
| `AwkIDE.rc`, `resource.h` | Menus, shortcuts, dialogs, icon, manifest, version information |
| `AwkIDE.manifest` | Visual styles, per-monitor DPI awareness, Windows 10/11 compatibility |
| `AwkIDE.ico` | Application icon (16 to 256 pixels) |
| `build.cmd`, `AwkIDE.vcxproj` | Command-line and Visual Studio builds |
