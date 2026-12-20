# Docker Shell

**Version:** 1.0.9  
**Build Date:** stamped automatically at compile time  
**Author:** Glenn Madine  
**Language:** Rust (1.83 or later)  
**Platforms:** Windows 10 or later, macOS, Linux  
**Minimum Recommended Docker Version:** 29.5.2 (build 79eb04c)

---

## Overview

Docker Shell is a cross-platform interactive command-line shell that wraps the Docker CLI with a familiar set of file-system built-ins. It provides an ergonomic terminal experience for managing Docker projects — including directory navigation, file operations, and project scaffolding — without leaving the shell.

Any command not recognised as a built-in is forwarded directly to the `docker` binary.

---

## Project Layout

```
docksh_rust/
├── Cargo.toml        package settings, dependencies, release profile
├── README.md
├── src/
│   ├── main.rs       the shell
│   └── build.rs      build script: stamps the build date
└── dedit/            the editor started by EDIT (its own Cargo.toml, README.md, src/)
```

`Cargo.toml` points to the build script with `build = "src/build.rs"`.

---

## Building

```
cargo build --release
```

This also builds **dedit**, the editor that `EDIT` starts: `Cargo.toml` makes this folder the root of a workspace whose other member is the `dedit` subfolder, and lists both in `default-members`. Both executables are written to `target\release\` (`docksh.exe` and `dedit.exe` on Windows, `docksh` and `dedit` on Linux and macOS); copy them into the same folder. Use `cargo build --release -p docksh` or `-p dedit` to build just one. The release profile and `Cargo.lock` here apply to both. The release profile in `Cargo.toml` enables link-time optimisation and strips debug symbols for a smaller binary.

The version number is set in one place, `version` in `Cargo.toml`, and the code reads it at compile time. The build date is stamped in automatically by `src/build.rs` (your local date, `YYYY-MM-DD`) and is shown in the banner and by `VER`. Cargo re-runs the build script whenever a file in the project changes, so each rebuild after an edit carries the current date.

### Building on Windows

- **Use native Windows Rust,** installed with `rustup-init.exe` from rustup.rs (MSVC toolchain), and build from a Command Prompt or PowerShell window. `rustc -vV` should show `host: x86_64-pc-windows-msvc`.
- **Don't build with Cygwin's Rust.** A Cygwin build (`host: x86_64-pc-cygwin`) treats the program as Unix: the prompt shows `/cygdrive/c/...` paths, `DO` uses `sh` instead of `cmd`, `NEW` can't open Explorer, and the Windows console handling doesn't run. If both are installed, remove Cygwin's `rust` package, or point Cargo at the native compiler with `setx RUSTC "%USERPROFILE%\.cargo\bin\rustc.exe"`.
- **After switching compilers, run `cargo clean`.** Libraries built by one compiler can't be used by another and cause `E0514` ("compiled by an incompatible version of rustc") errors.
- **Projects inside OneDrive:** OneDrive tries to sync the thousands of files in `target`, which slows builds and can lock files. Build elsewhere with `setx CARGO_TARGET_DIR "C:\rust-target"`, or keep the project outside OneDrive.

---

## Features

- Interactive REPL with a prompt showing the current working directory
- Pass-through to Docker for all unrecognised commands, with quote-aware argument parsing
- Ctrl+C stops the running Docker command without closing the shell
- Startup check that reports the Docker Engine version, or why Docker isn't available
- Docker project scaffolding (`NEW`) with a starter Dockerfile, `.dockerignore`, `.env` and `compose.yaml`
- File and directory built-ins, with confirmation before overwriting, recursive deletes or deleting several files
- `DEL` wildcards (`*` and `?`)
- Colour-coded output via the `colored` crate, turned off automatically when output is redirected
- Cross-platform: Windows, macOS, Linux
- UTF-8 and ANSI colour support on Windows 10+ via raw WinAPI FFI (no winapi crate required)

---

## Dependencies

| Crate      | Purpose                                                     |
|------------|-------------------------------------------------------------|
| `colored`  | Coloured terminal output                                    |
| `filetime` | Updating file modification timestamps (`TOUCH`)             |
| `ctrlc`    | Keeps the shell running when Ctrl+C (or Ctrl+Break on Windows) stops a command |
| `chrono`   | Local-time timestamps in `DIR` listings, and the build date (`build.rs`) |
| `same-file`| Detects when two paths are the same file, including hard links and symlinks (`COPY`, `REN`) |

---

## Built-in Commands

| Command                          | Description |
|----------------------------------|-------------|
| `HELP`                           | Display the help screen |
| `VER`                            | Print the shell version and build date |
| `CD [path]`                      | Change directory. With no path, or `~`, goes to your home folder |
| `D:` (any drive letter)          | Windows only: switch drive, as in `cmd`. Returns to the folder you were last in on that drive during this session, or that drive's current folder otherwise |
| `COPY [/Y] <source> <dest>`      | Copy a file. If `dest` is an existing directory, copies into it. A destination ending in `\` or `/` (e.g. `newdir\`) is treated as a folder and created if needed. Creates parent directories as needed. Refuses to copy a file onto itself, including via a hard link or symlink. Asks before overwriting an existing file unless `/Y` (or `-y`) is given |
| `CLEAR` / `CLS`                  | Clear the terminal screen |
| `DEL [/Y] <file or pattern>`     | Delete a file, or every file matching a wildcard pattern: `*` matches any run of characters, `?` exactly one (`DEL *.log`, `DEL build-??.txt`). Wildcards work in the file name, not in folder names. When several files match, they are listed and you're asked to confirm, unless `/Y` (or `/Q`) is given. Folders are never deleted — use `RMDIR`. Name matching ignores case on Windows and macOS |
| `DIR` / `LS [path]`              | List directory contents: directories first, then files, alphabetically, with size and local modified time. Symbolic links are followed |
| `DO <command>`                   | Run a command line through the system shell (`cmd` on Windows, `sh` elsewhere), so built-ins like `dir` and `type`, pipes and redirection all work. A command that only changes folder (`DO cd ..`, `DO pushd x`) isn't run; you're reminded to use `CD`, since the change wouldn't outlast the separate shell. Lines that do more, like `DO cd sub && make`, run normally |
| `EDIT [file] [options]`         | Open a file in **dedit**, the Docker-aware editor, in the same console window, and return to the prompt when it closes. `dedit.exe` (`dedit` on macOS/Linux) must be in the same folder as `docksh.exe`; Docker Shell looks for it there, not on `PATH`. With no file, dedit starts empty. Anything after `EDIT` is passed to dedit, so its own forms work, e.g. `EDIT web:/etc/nginx/nginx.conf --reload "nginx -s reload"` to edit a file inside a running container. An unquoted name with spaces is taken as one file if it exists |
| `MKDIR` / `MD <dir>`             | Create a directory, including missing parents (e.g. `a/b/c`) |
| `NEW <project>`                  | Scaffold a new Docker project (see below), open it in the file manager, and `CD` into it |
| `REN <old> <new>`                | Rename a file or directory. Refuses to replace an existing item, including a symlink or hard link to the item being renamed, but allows a letter-case-only change of the same name (`readme.txt` → `README.txt`) |
| `RMDIR` / `RD [-r] [/Y] <dir>`   | Remove a directory. Without `-r` it must be empty. With `-r` its contents are removed too, after a confirmation prompt unless `/Y` is given. The current directory, any folder containing it, and root directories are refused. If those checks can't be made (the path can't be resolved, as can happen on some network shares or unusual drives), a recursive delete is refused and nothing is removed |
| `TOUCH <file>`                   | Create an empty file, or update its modified time if it exists |
| `EXIT`                           | Quit Docker Shell |
| *(anything else)*                | Forwarded to `docker` as arguments |

Flags (`/Y`, `-y`, `-r`) are case-insensitive and may appear anywhere on the line.

> **Note:** Prefixing a command with `docker` (e.g. `docker ps`) works but is unnecessary. A reminder is shown the first time in each session.

### Paths and quoting

Arguments are split on whitespace, with quotes grouping text. This applies to Docker commands and to `COPY`, `REN` and `RMDIR`:

| Input | Argument received |
|-------|-------------------|
| `run -e "MSG=hello world" alpine` | `MSG=hello world` |
| `run -e MSG="hello world" alpine` | `MSG=hello world` |
| `ps --format "table {{.Names}}\t{{.Status}}"` | `table {{.Names}}\t{{.Status}}` |
| `exec web sh -c 'echo "hi"'` | `echo "hi"` (single quotes are literal) |
| `run -v C:\data:/data alpine` | `C:\data:/data` (backslashes are kept) |
| `COPY "my file.txt" backup` | `my file.txt`, `backup` |

Inside double quotes, `\"` is a literal quote, with one exception for Windows folder paths: a quoted path ending in a backslash, such as `COPY a.txt "C:\My Folder\"`, is read as `C:\My Folder\`. A `\"` is treated as *backslash + closing quote* when it is followed by a space or the end of the line and the rest of the line still has balanced quotes; otherwise it is an escaped quote, so `"say \"hi\" now"` still works. An unterminated quote is reported as an error and nothing is run. Names containing an apostrophe (`Glenn's.txt`) need double quotes in commands that take two paths.

Commands that take a single path (`CD`, `DIR`, `DEL`, `MKDIR`, `TOUCH`, `NEW`) also accept an unquoted path with spaces or an apostrophe, e.g. `CD My Projects` or `DEL /Y Glenn's notes.txt`.

A leading `~` is expanded to your home folder (`USERPROFILE` on Windows, `HOME` elsewhere) in built-in commands. It is not expanded in Docker commands.

`DO` passes its command line to the system shell unchanged, so the shell's own quoting rules apply there.

### Colours and redirected output

When output goes to a file or another program (e.g. `docksh > session.log`), Docker Shell leaves out colours, the window title and screen clearing, so the output is plain text. Colours are also turned off if the `NO_COLOR` environment variable is set, or on an old Windows console that doesn't support ANSI colours.

### Ctrl+C

Ctrl+C stops the running command (`logs -f`, `stats`, `events`, `run -it`, …) and returns to the prompt. It does not close the shell, and no "exited with status" error is shown for a command you stopped. A Ctrl+C pressed at an idle prompt doesn't hide errors from the next command. On Windows, Ctrl+Break behaves the same way. At the prompt, Ctrl+C starts a fresh line. Use `EXIT` to quit.

### Startup check

On launch, Docker Shell runs `docker version` and reports one of:
- `✔ Docker Engine <version>` when the engine is reachable
- a warning if the engine is older than the recommended 29.5.2
- a warning if the engine is not reachable (e.g. Docker Desktop not running)
- a warning if Docker doesn't answer within 10 seconds (e.g. still starting)
- a warning if the `docker` CLI is not on `PATH`

The shell starts in every case.

### NEW project scaffolding

`NEW <project>` creates the folder and these starter files (it never overwrites anything):

| File | Contents |
|------|----------|
| `Dockerfile` | Commented starter: Alpine base, `WORKDIR /app`, `COPY . .`, `CMD ["sh"]` |
| `.dockerignore` | Excludes `.env`, `.git`, logs and the Docker files, so secrets stay out of images |
| `.env` | Commented, with notes on how Compose and `run --env-file` use it |
| `compose.yaml` | One `app` service that builds from `.` and loads `.env` |

If any file can't be written, the new folder is removed again so no half-made project is left behind.

---

## Architecture

### Entry point — `main()`

`main()` creates a `ConsoleGuard` (UTF-8 + ANSI on Windows), calls `run()`, lets the guard restore the console, and exits with the code `run()` returned.

`run()`:
1. Installs the Ctrl+C handler.
2. Sets the window title, clears the screen, prints the banner and runs `check_docker()`.
3. Enters a **REPL loop**:
   - Prints the prompt `✨ <current_dir> ▶️`
   - Reads a line; treats Ctrl+C at the prompt as a new line, and EOF as exit (code 0).
   - Splits input into a `keyword` and `rest` on the first whitespace.
   - Dispatches on `keyword.to_uppercase()`; anything unrecognised goes to `run_docker()`.

---

## Function Reference

### Startup and REPL

- **`main()`** / **`run()`**: entry point and REPL, described above.
- **`print_banner()`**: prints the startup box. The version line is padded to the box width, so it stays aligned whatever the version's length.
- **`ConsoleGuard`**: on Windows, saves the console's output code page and mode, switches to UTF-8 (code page 65001) and turns on ANSI processing via raw FFI (`GetConsoleOutputCP`, `SetConsoleOutputCP`, `GetStdHandle`, `GetConsoleMode`, `SetConsoleMode`), and restores the originals when dropped, so the `cmd` or PowerShell window you started from is left as it was. On macOS and Linux it does nothing. `ConsoleGuard::reapply()` turns UTF-8 and ANSI back on after `EDIT`, without touching the saved originals.
- **`get_current_dir()`**: returns the working directory as a `String` for the prompt.
- **`drive_spec(s)`** / **`drive_of(path)`**: recognise a bare drive letter (`D:`) and find the drive of a path.
- **`switch_drive(letter, drive_dirs)`**: the Windows `D:` command. Remembers the folder in use on each drive so switching back returns there.
- **`check_docker()`**: runs `docker version --format {{.Server.Version}}` on a helper thread with a 10-second timeout and reports the result.
- **`parse_version(s)`**: parses `29.5.2`, `29.5` or `30.0.0-rc.1` into `(major, minor, patch)`.

### Running programs

- **`run_docker(args_str)`**: splits the line with `split_args()` and runs `docker <args>`.
- **`run_shell_command(cmd_line)`**: runs a `DO` line via `cmd /S /C "<line>"` on Windows (passed raw, so cmd sees it exactly as typed) or `sh -c "<line>"` elsewhere.
- **`handle_edit(rest)`**: `EDIT`. Finds the editor with `editor_path()`, builds its arguments with `edit_args()`, runs it in the same console and waits, then calls `ConsoleGuard::reapply()` so a full-screen editor can't leave the console without UTF-8 or ANSI colours.
- **`editor_path()`**: `EDITOR_EXE` (`dedit.exe` / `dedit`) in the folder of the running executable (`std::env::current_exe()`).
- **`edit_args(rest)`**: splits the `EDIT` line with `split_args()` and expands `~`; an unquoted name with spaces that exists as a file, or one with an apostrophe, is kept as one argument.
- **`changes_directory(cmd_line)`**: true if a `DO` line only changes folder (`cd`, `chdir`, `pushd`, `popd`, cmd's `cd..` form), so `DO` can point you to `CD` instead.
- **`report_status(what, status)`**: prints a non-zero exit status, except when the user pressed Ctrl+C.

### Argument helpers

- **`split_args(line)`**: the quote-aware tokenizer described under *Paths and quoting*.
- **`path_with_flags(rest, known, usage)`**: parses optional flags plus one path, accepting quoted or unquoted paths (with spaces or apostrophes) and expanding `~`.
- **`required_path(rest, usage)`**: the same for commands with no flags.
- **`take_flags(args, known)`**: separates recognised flags from the other arguments, case-insensitively.
- **`home_dir()`** / **`expand_tilde(p)`**: home-folder lookup and `~` expansion.
- **`confirm(question)`**: asks a Y/N question. Only `y` or `yes` counts as yes; end of input counts as no.
- **`points_to_same_file(a, b)`**: true if two paths are the same file according to the file system (device + inode on Unix, volume serial + file index on Windows), so hard links and symlinks are recognised. Uses the `same-file` crate.

### File-system built-ins

- **`list_directory(path)`**: `DIR`/`LS`. Reads each entry's metadata once, following symlinks (falling back to the link itself if it's broken), sorts folders first, and lists entries it can't read as `❔ name (details unavailable)` instead of stopping.
- **`format_modified(time)`**: formats a timestamp as local `YYYY-MM-DD HH:MM:SS` using `chrono`.
- **`handle_touch(file)`**: `TOUCH`.
- **`handle_new_project(name)`**: `NEW`. Calls `scaffold_project()`, then opens the folder and changes into it.
- **`scaffold_project(path)`**: creates the project folder and the starter files in `STARTER_FILES`, removing the folder again if any file fails.
- **`open_folder_in_explorer(path)`**: opens a folder with `explorer` (Windows, with `/` converted to `\`), `open` (macOS) or `xdg-open` (Linux and other Unix systems). The process is waited on in the background, so it doesn't linger as a zombie.
- **`handle_mkdir(dir)`**: `MKDIR`/`MD`.
- **`handle_rmdir(rest)`**: `RMDIR`/`RD`, with the `-r` confirmation and safety checks. A recursive delete is refused if the paths can't be resolved for checking. "Directory not empty" is detected with `io::ErrorKind::DirectoryNotEmpty`, so it works the same on every platform.
- **`handle_copy(rest)`**: `COPY`, with the trailing-separator folder rule, the same-file check and overwrite confirmation. If a copy fails, it removes the partial file and any folder it created for that copy, but never a file that was there before.
- **`handle_delete(rest)`**: `DEL`. Sends wildcard patterns to `delete_matching()` and plain names to `delete_one()`.
- **`delete_matching(dir, pattern, …)`**: deletes the files in a folder that match a pattern, listing and confirming first when there are several.
- **`delete_one(file)`**: deletes one file (or a broken link); refuses folders.
- **`wildcard_match(pattern, name, ignore_case)`**: `*` / `?` matching on file names.
- **`handle_clear()`**: clears the screen with the ANSI sequence `\x1B[2J\x1B[H` (only when output is a terminal).
- **`stdout_is_terminal()`**: true when output goes to a terminal rather than a file or pipe.
- **`handle_ren(rest)`**: `REN`, including letter-case-only renames of the same name.

---

## Error Handling

All functions report errors to stderr via `eprintln!`, and the REPL continues after non-fatal errors. The process exits with code 0 after `EXIT` or end of input, and 1 if reading input fails. Docker and shell commands that exit with a non-zero status are reported, unless the user stopped them with Ctrl+C, and never close the shell.

---

## Platform Notes

| Platform | File manager | `DO` runs via | Console init   |
|----------|--------------|---------------|----------------|
| Windows  | `explorer`   | `cmd /S /C`   | WinAPI FFI, restored on exit |
| macOS    | `open`       | `sh -c`       | None (default) |
| Linux    | `xdg-open`   | `sh -c`       | None (default) |

Other Unix-like systems (e.g. the BSDs) use `xdg-open` and `sh`.

---

## Tests

```
cargo test
```

The tests cover:

- **Parsing:** the argument tokenizer (quotes, Windows paths, paths ending in a backslash, unterminated quotes), paths with flags, `EDIT` arguments, wildcard matching, drive letters, `DO cd` detection and version parsing.
- **File operations**, each run in its own temporary folder that is removed afterwards:
  - `COPY`: plain copy, copy into a folder, a destination ending in a separator, overwrite with `/Y`, and never emptying the source (same file or hard link).
  - `REN`: plain rename, refusing to replace an existing file or a symlink to itself.
  - `RMDIR`: empty folder, non-empty without `-r`, and `-r /Y`.
  - `DEL`: single file, `*` and `?` patterns, a single match deleted without asking, folders left alone.
  - `NEW`: all four starter files are written, and an existing folder is refused.
- **Same-file detection,** including hard links.

Tests never ask questions on the console: anything that would prompt uses `/Y`.

---

## Known Limitations

- **Window title:** the title is set to "Docker Shell <version>" and not restored on exit. `cmd` puts its own title back, but PowerShell and Windows Terminal tabs may keep it.
- **Read-only files:** `DEL`, and `COPY` onto a read-only file, fail with Windows' "Access is denied". There is no `/F` (force) option.
- **Prompt symbols:** the prompt's ✨ and ▶️ can appear as boxes in the classic Windows console with a font that lacks them. Windows Terminal displays them correctly.
- **Wildcards** are supported by `DEL` only, and only in the file name.
- **Quoting:** names containing an apostrophe need double quotes in commands that take two paths (`COPY`, `REN`).
- **`~` expansion** applies to built-in commands only, not to arguments passed to Docker.
