# TPC64 and TPIDE

A Turbo Pascal compiler for 64-bit Windows, and a Turbo Pascal style IDE to go with it.

| Program | Version | What it is |
|---|---|---|
| **TPC64** | | Command-line compiler. Turns a Turbo Pascal program into a 64-bit `.EXE` by way of Microsoft Assembly (MASM). |
| **TPIDE** | 1.2 | Editor and build environment. Runs TPC64 for you and takes you to any error. |

Author: Glenn Madine. Created January 1, 2027.

## Contents

1. [Quick start](#quick-start)
2. [What is in the folder](#what-is-in-the-folder)
3. [TPC64, the compiler](#tpc64-the-compiler)
4. [TPIDE, the IDE](#tpide-the-ide)
5. [Pascal language support](#pascal-language-support)
6. [Differences from Turbo Pascal 7](#differences-from-turbo-pascal-7)
7. [Errors and exit codes](#errors-and-exit-codes)
8. [How it works](#how-it-works)
9. [Troubleshooting](#troubleshooting)

## Quick start

You need 64-bit Windows and Visual Studio, or its Build Tools, with **Desktop development with C++**. That provides `cl`, `ml64` and `link`.

1. Open the **x64 Native Tools Command Prompt for VS**.
2. Run `BUILD.BAT`. It makes `TPC64.exe` and `TPIDE.exe`. Keep them in the same folder.
3. Start `TPIDE.exe`, press **F3**, open `SAMPLES\HELLO.PAS` and press **Ctrl+F9** to run it.

Or from the command prompt:

```
TPC64 -R SAMPLES\HELLO.PAS
```

To build by hand:

```
cl /nologo /EHsc /std:c++17 /O2 /W4 TPC64.cpp
cl /nologo /EHsc /std:c++17 /O2 /W4 TPIDE.cpp
```

TPC64 itself needs `ml64` and `link` on the PATH, as they are in that prompt. TPIDE finds Visual Studio by itself, so you can start it from Explorer.

## What is in the folder

| File | Purpose |
|---|---|
| `BUILD.BAT` | Builds both programs |
| `TPC64.cpp` | The compiler, with its run-time library and the `Crt` and `Dos` units inside |
| `TPIDE.cpp` | The IDE |
| `SAMPLES\` | Example programs |

| Sample | Shows |
|---|---|
| `HELLO.PAS` | Ask for a name and greet it |
| `PRIMES.PAS` | Sieve of Eratosthenes up to 5,000,000 |
| `CALC.PAS` | A calculator: nested functions, sets and reals |
| `SNAKE.PAS` | A game with the `Crt` unit |
| `BOUNCE.PAS`, `SPRITES.PAS` | A program and its unit: objects and virtual methods |
| `ASMDEMO.PAS` | Inline 64-bit assembly |

## TPC64, the compiler

```
TPC64 [options] filename[.PAS]
```

| Option | Effect |
|---|---|
| *(none)* | Make the `.EXE`, then delete the `.ASM` and `.OBJ` files |
| `-S` | Keep the `.ASM` file |
| `-A` | Write the `.ASM` file only. Does not need `ml64` or `link`. |
| `-K` | Keep the `.OBJ` file |
| `-R` | Run the program after compiling |
| `-Udir` | Also look for units in `dir`. Can be repeated. |
| `-Dname` | Define a symbol for `{$IFDEF}` |
| `-$R+` | Turn a compiler switch on or off for every file. Works for `R`, `I`, `Q` and `V`, and several can be joined: `-$R+Q+` |

What you see when a program compiles:

```
TPC64  Turbo Pascal 64-bit Compiler
HELLO.PAS(8)
8 lines -> HELLO.exe
```

Options can also start with `/`, and capitals do not matter. If `ml64` or `link` fails, the `.ASM` file is left in place so you can look at it.

**Units.** TPC64 looks for a unit as `NAME.PAS` beside the file that uses it, then in the `-U` folders. It also tries the first 8 letters of the name, as Turbo Pascal did. Units are compiled together with the program each time. There are no `.TPU` files.

## TPIDE, the IDE

```
TPIDE [file ...]
```

You can also drop files onto the window. Started without a file, it reopens what you had open last time.

### Main keys

| Key | Action | Key | Action |
|---|---|---|---|
| F1 | Help contents | Ctrl+F1 | Help on the word at the cursor |
| F2 | Save | F3 | Open |
| F5 | Zoom window | F6 | Next window |
| F9 | Make (only if something changed) | Alt+F9 | Compile |
| Ctrl+F9 | Run | Ctrl+F2 | Stop the program |
| Shift+F9 | View assembly | Alt+F5 | User screen |
| F10 | Menu | Alt+F3 | Close window |
| Ctrl+F / Ctrl+H | Find / replace | Ctrl+L | Search again |
| Ctrl+G | Go to line | Ctrl+Q [ | Matching bracket |
| Ctrl+Z / Ctrl+Shift+Z | Undo / redo | Alt+X | Exit |

**Help | Keyboard** lists the rest, including block commands and markers.

### Menus

| Menu | What is in it |
|---|---|
| File | New, Open, Save, Save as, Save all, Change dir, Command prompt, recent files, Exit |
| Edit | Undo, Redo, Cut, Copy, Paste, Clear, Select all |
| Search | Find, Replace, Search again, Go to line, Procedures, Show last error |
| Run | Run, Stop program, Parameters |
| Compile | Compile, Make, Primary file, View assembly, Information |
| Debug | User screen (the program's console), Compiler output |
| Tools | ASCII chart |
| Options | Compiler, Directories, Environment |
| Window | Tile, Cascade, Close all, Size/Move, Zoom, Next, Previous, Close, List |
| Help | Contents, Index, Topic search, Keyboard, About |

### Compiling and running

- Changed files are saved before every compile.
- A compile error puts the cursor on the mistake, in a unit as well as in the main program.
- The program runs in its own console window. If it stops with a runtime error, the cursor goes to the line that caused it.
- When the active window holds a unit, the IDE compiles the program you compiled last. To choose one yourself, use **Compile | Primary file**.
- **View assembly (Shift+F9)** shows the assembly for the line at the cursor. It works without the Microsoft tools.

### Options

| Dialog | Settings |
|---|---|
| Compiler | Range, overflow and I/O checking, strict var-strings, keep the `.ASM` file, conditional defines |
| Directories | Folders for units, location of `TPC64.exe`, location of `vcvars64.bat` |
| Environment | Auto-indent, pause when a program ends, reopen files at start, WordStar keys, tab size, font size |

**Run | Parameters** sets the command line for your program. Settings are stored in `%APPDATA%\TPIDE\TPIDE.INI`. Delete that file to go back to the defaults.

## Pascal language support

A small program:

```pascal
program Totals;
type
  PShape = ^TShape;
  TShape = object
    constructor Init;
    destructor Done; virtual;
    function Area: Real; virtual;
  end;
  TSquare = object(TShape)
    Side: Real;
    constructor Init(S: Real);
    function Area: Real; virtual;
  end;

constructor TShape.Init; begin end;
destructor TShape.Done; begin end;
function TShape.Area: Real; begin Area := 0 end;
constructor TSquare.Init(S: Real); begin inherited Init; Side := S end;
function TSquare.Area: Real; begin Area := Sqr(Side) end;

var
  Square: TSquare;
  Shape: PShape;
begin
  Square.Init(2.5);
  Shape := @Square;
  WriteLn('Area: ', Shape^.Area:0:2);
  Square.Done;
end.
```

### What is supported

- **Structure:** programs, units, nested procedures and functions, `forward`, `label` and `goto`.
- **Statements:** `if`, `case` with ranges and `else`, `for`, `while`, `repeat`, `with`, `Break`, `Continue`, `Exit`.
- **Types:** enumerations, subranges, arrays, records (also with variant parts), sets of up to 256 elements, pointers, procedure types, `string` and `string[N]`.
- **Typed constants**, including arrays and records.
- **Parameters:** by value, `var`, `const`, and `var` without a type.
- **Objects:** inheritance, virtual methods, constructors, destructors, `inherited`, `private` and `public`, `Fail`, and `New` and `Dispose` with a constructor or destructor.
- **Inline assembly:** `asm` blocks and `assembler` routines, in 64-bit MASM syntax. Use Pascal variables by name.
- **DLLs:** `external 'user32.dll'`, with an optional `name`. The matching import library is linked for you.

### Sizes of the simple types

| Type | Bytes | Type | Bytes |
|---|---|---|---|
| `Byte`, `ShortInt`, `Char`, `Boolean` | 1 | `Single` | 4 |
| `Integer`, `Word` | 2 | `Real`, `Double`, `Extended` | 8 |
| `LongInt` | 4 | pointers, procedure types | 8 |
| `Int64` | 8 | `string` | 256 |

Every set takes 32 bytes.

### Procedures and functions

| Group | Names |
|---|---|
| Math | `Abs` `ArcTan` `Cos` `Exp` `Frac` `Int` `Ln` `Odd` `Pi` `Random` `Randomize` `Round` `Sin` `Sqr` `Sqrt` `Trunc` |
| Ordinals | `Chr` `Dec` `High` `Inc` `Low` `Ord` `Pred` `Succ` |
| Strings | `Concat` `Copy` `Delete` `Insert` `Length` `Pos` `Str` `UpCase` `Val` |
| Sets | `Include` `Exclude` |
| Text files | `Append` `Assign` `Close` `Eof` `Eoln` `Erase` `Flush` `IOResult` `Read` `ReadLn` `Rename` `Reset` `Rewrite` `SeekEof` `SeekEoln` `Write` `WriteLn` |
| Memory | `Addr` `Assigned` `Dispose` `FillChar` `FreeMem` `GetMem` `Hi` `Lo` `Move` `New` `SizeOf` `Swap` `TypeOf` |
| Program | `Halt` `ParamCount` `ParamStr` `RunError`, and the variables `ExitProc` and `ExitCode` |

### Units

| Unit | What it has |
|---|---|
| `Crt` | `ClrEol` `ClrScr` `Delay` `GotoXY` `HighVideo` `KeyPressed` `LowVideo` `NormVideo` `ReadKey` `TextBackground` `TextColor` `TextMode` `WhereX` `WhereY`, the colour names and `TextAttr`. `Sound` and `NoSound` are accepted but silent. |
| `Dos` | `GetDate` and `GetTime` only |

### Compiler directives

| Directive | Default | Effect |
|---|---|---|
| `{$R+}` | off | Check array indexes, subranges and that objects were constructed |
| `{$Q+}` | off | Check integer arithmetic for overflow |
| `{$I+}` | on | Stop on a file error. With `{$I-}`, test `IOResult`. |
| `{$V+}` | on | A `var` string parameter must have exactly the same string type |
| `{$I FileName}` | | Include a source file |
| `{$DEFINE}` `{$UNDEF}` `{$IFDEF}` `{$IFNDEF}` `{$IFOPT}` `{$ELSE}` `{$ENDIF}` | | Conditional compilation |

`VER70`, `TPC64`, `CPU64` and `WIN64` are defined. `MSDOS` is not.

## Differences from Turbo Pascal 7

### Refused with an error

- Typed and untyped files (`file of T`, `file`), and with them `Seek`, `FilePos`, `FileSize`, `BlockRead`, `BlockWrite` and `Truncate`. Only `Text` files work.
- Folder routines: `MkDir`, `RmDir`, `ChDir`, `GetDir`. Also `SetTextBuf`.
- The units `Graph`, `Printer`, `Strings`, `WinDos` and `Overlay`
- `Window`, `InsLine`, `DelLine` and `AssignCrt` from `Crt`
- Everything in `Dos` except the date and time, such as `FindFirst`, `Exec` and `GetEnv`
- `absolute` variables, and open array parameters
- The contents of a plain `Pointer`, as in `FillChar(P^, 10, 0)`. Use a typed pointer instead: with `type PByte = ^Byte`, write `FillChar(PByte(P)^, 10, 0)`.
- The types `Comp`, `PChar`, `ByteBool` and `WordBool`
- DOS memory and hardware: `Mem`, `Port`, `Seg`, `Ofs`, `Ptr`, `Mark`, `Release`, `inline`, `interrupt`
- Linking an `.OBJ` file into the program

Delphi features such as `class`, `try`, `Result` and dynamic arrays are not part of Turbo Pascal 7, and are not supported.

### Accepted, but different

TPC64 gives **no warning** about these:

| Feature | What happens |
|---|---|
| `{$B+}` | Ignored. `and` and `or` always stop as soon as the result is known, so a function on the right may not be called. |
| `{$M ...}`, `{$S}`, `{$N}`, `{$E}` and the other switches | Ignored. The stack is always 8 MB. |
| `{$L FILE.OBJ}` | The directive is ignored. Declaring a routine as plain `external` is an error. |
| `far`, `near` | Ignored. All addresses are 64-bit. |
| `Real` | 8 bytes instead of 6, so it is more precise |
| `Extended` | 8 bytes instead of 10, so it is less precise |
| `MemAvail`, `MaxAvail` | Always 2147483647 |

### Extras

- `Int64`
- `//` comments
- Variables larger than 64 KB

### Worth knowing

- `Integer` is still 16-bit, as in Turbo Pascal: 32767 + 1 gives -32768 unless `{$Q+}` is on. Use `LongInt` for larger numbers.
- Inline assembly from a DOS program has to be rewritten for 64-bit. So does anything that calls `Int 21h`.
- TPC64 stops at the first error.
- `KeyPressed` is meant for a console. If a program's input is piped from another program that has sent nothing yet, it waits instead of returning `False`.
- TPIDE has no breakpoints or step-by-step debugger.
- The console and the IDE use the DOS character set (code page 437), so line-drawing characters look right. Accented letters typed in a Windows editor may not.

### Testing so far

TPC64 was compared with Free Pascal in its Turbo Pascal mode, using test programs and randomly generated ones. TPIDE was driven by scripted tests and random keys and mouse actions. Both were tested under a Windows emulator with stand-ins for `ml64` and `link`, not with the Microsoft tools.

## Errors and exit codes

A compile error shows the file, the line, Turbo Pascal's error number and the position:

```
D1.PAS(1): Error 85: ";" expected.
program d; begin writeln(1) writeln(2) end.
                            ^
```

Error 999 means the feature is not supported.

A runtime error shows the line when it is known, and the unit if it is not the main program:

```
Runtime error 201 at line 18.
```

| Code | Meaning | Code | Meaning |
|---|---|---|---|
| 2 | File not found | 200 | Division by zero |
| 3 | Path not found | 201 | Range check error |
| 4 | Too many open files | 202 | Stack overflow |
| 5 | File access denied | 203 | Heap overflow |
| 100 | Disk read error | 204 | Invalid pointer operation |
| 101 | Disk write error | 205 | Floating point overflow |
| 102 | File not assigned | 207 | Invalid floating point operation |
| 103 | File not open | 210 | Object not initialized |
| 104 | File not open for input | 215 | Arithmetic overflow |
| 105 | File not open for output | 216 | Bad memory access, such as a `nil` pointer |
| 106 | Invalid numeric format | | |

| Exit code | From TPC64 | From your program |
|---|---|---|
| 0 | Success | Normal end |
| 1 | Error in the source, or `ml64` or `link` failed | |
| 2 | Wrong or missing options | |
| other | With `-R`, the exit code of your program | The value given to `Halt`, or the runtime error number |

## How it works

```
PROGRAM.PAS --TPC64--> PROGRAM.ASM --ml64--> PROGRAM.OBJ --link--> PROGRAM.EXE
```

1. **Read.** The source is split into words. Directives and include files are handled here.
2. **Parse.** The program and its units become one tree, with the type of every expression checked.
3. **Generate.** Each statement is written as MASM, with its Pascal line as a comment above it.
4. **Add the run-time library.** It is written in Pascal too, and is compiled along with your program. Only the routines the program uses end up in the `.ASM` file.
5. **Assemble and link.** The program needs no run-time DLL of its own, only Windows' `kernel32.dll` and any DLLs you name.

TPIDE is a plain Win32 program that draws its own text-mode screen. It starts TPC64 in the background, reads its messages, and runs your program through a second copy of itself in a console window.

## Troubleshooting

| Problem | What to do |
|---|---|
| `cl` is not recognized | Use the **x64 Native Tools Command Prompt for VS**, not an ordinary prompt |
| `The assembly step failed` from TPC64 | The same: `ml64` is not on the PATH. If it is, look for a mistake in an `asm` block. |
| TPIDE says `ml64.exe and link.exe were not found` | Install **Desktop development with C++**, or set `vcvars64.bat` in **Options \| Directories** |
| TPIDE says `TPC64.exe was not found` | Put both programs in one folder, or set the location in **Options \| Directories** |
| TPIDE says TPC64 `is an older version` | Run `BUILD.BAT` again, so that both come from the same zip |
| `Error 15: File not found (NAME.PAS)` | A unit is missing. Put it beside the program, or use `-U` or **Options \| Directories**. |
| `this is a unit; compile the program that uses it` | Compile the main program. In TPIDE, set **Compile \| Primary file**. |
| Wrong results with large numbers | `Integer` may have overflowed. Turn on overflow checking, or use `LongInt`. |
