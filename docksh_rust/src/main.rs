// Docker Shell — an interactive shell that wraps the Docker CLI.
// Author: Glenn Madine
// Docker Engine 29.5.2 (build 79eb04c) or later is recommended.

use colored::Colorize;
use std::collections::HashMap;
use std::env;
use std::fs;
use std::fs::OpenOptions;
use std::io::{self, IsTerminal, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, SystemTime};

/// Version comes from Cargo.toml so there is only one place to change it.
const VERSION: &str = env!("CARGO_PKG_VERSION");
/// Date the binary was built, stamped in by build.rs (local date, YYYY-MM-DD).
const BUILD_DATE: &str = env!("BUILD_DATE");

/// Minimum recommended Docker Engine version (major, minor, patch).
const MIN_DOCKER_VERSION: (u32, u32, u32) = (29, 5, 2);

/// How long the startup check waits for `docker version` before giving up.
const DOCKER_CHECK_TIMEOUT: Duration = Duration::from_secs(10);

/// Set by the Ctrl+C handler (on Windows also Ctrl+Break). Lets the shell tell
/// a Ctrl+C at the prompt apart from a real end of input, and skip the
/// "exited with status" message for a command the user interrupted.
static INTERRUPTED: AtomicBool = AtomicBool::new(false);

const HELP_TEXT: &str = r#"
╔══════════════════════════════════════════════════════════╗
║                   Docker Shell Help                      ║
╠══════════════════════════════════════════════════════════╣
║  Built-in Commands:                                      ║
║                                                          ║
║  HELP                     Show this help screen          ║
║  VER                      Show the Docker Shell version  ║
║                                                          ║
║  CD [path]                Change directory (no path or   ║
║                           ~ = your home folder)          ║
║  D:                       Switch drive (Windows), back   ║
║                           to the folder you left there   ║
║  COPY [/Y] <src> <dest>   Copy a file. Asks before       ║
║                           overwriting unless /Y is given ║
║                           A dest ending in \ or / is a   ║
║                           folder (created if needed)     ║
║  CLEAR/CLS                Clear the terminal screen      ║
║  DEL [/Y] <file>          Delete a file. Wildcards * and ║
║                           ? are allowed (DEL *.log); asks║
║                           before deleting several files  ║
║                           unless /Y is given             ║
║  DIR/LS [path]            List contents of a directory   ║
║  DO <command>             Run a command in the system    ║
║                           shell (cmd on Windows, sh      ║
║                           elsewhere); pipes work         ║
║  EDIT [file]              Open a file in dedit, the      ║
║                           Docker-aware editor (runs from ║
║                           Docker Shell's own folder)     ║
║  MKDIR/MD <dir>           Create a new directory         ║
║  NEW <project name>       Create new Docker project      ║
║                           folder with Dockerfile, .env,  ║
║                           .dockerignore & compose.yaml   ║
║  REN <oldname> <newname>  Rename a file or directory     ║
║  RMDIR/RD [-r] [/Y] <dir> Remove a directory. -r removes ║
║                           its contents too (asks first   ║
║                           unless /Y is given)            ║
║  TOUCH <file>             Create a new file, or update   ║
║                           its modified time              ║
║                                                          ║
║  Any other input is passed directly to Docker            ║
║  as parameters (e.g. "ps", "images", "run ...")          ║
║  Quote arguments that contain spaces:                    ║
║    run -e "MSG=hello world" alpine                       ║
║    ps --format "table {{.Names}}\t{{.Status}}"           ║
║    COPY "my file.txt" backup                             ║
║                                                          ║
║  Ctrl+C stops the running Docker command, not the shell. ║
║                                                          ║
║  EXIT                     Quit the Docker Shell          ║
║                                                          ║
╚══════════════════════════════════════════════════════════╝
"#;

/// Inner width of the startup banner box, in characters.
const BANNER_WIDTH: usize = 55;

fn main() {
    let exit_code = {
        // Console settings changed for the session; restored when this guard
        // is dropped at the end of the block, before the process exits.
        let _console = ConsoleGuard::setup();
        run()
    };
    std::process::exit(exit_code);
}

/// The interactive shell. Returns the process exit code:
/// 0 after EXIT or end of input, 1 if reading input failed.
fn run() -> i32 {
    // Ctrl+C goes to the foreground child (docker logs -f, run -it, stats...),
    // which stops as usual; the shell itself just records it and keeps running.
    // On Windows the handler also catches Ctrl+Break.
    if let Err(e) = ctrlc::set_handler(|| INTERRUPTED.store(true, Ordering::SeqCst)) {
        eprintln!("Warning: could not install Ctrl+C handler: {e}");
    }

    // When output is redirected (docksh > log.txt, or piped to another
    // program), leave out colours, the window title and screen clearing, so
    // the output is plain text. The NO_COLOR environment variable also turns
    // colours off.
    if !stdout_is_terminal() || !io::stderr().is_terminal() {
        colored::control::set_override(false);
    }
    if stdout_is_terminal() {
        print!("\x1B]0;Docker Shell {VERSION}\x07");
        io::stdout().flush().ok();
    }
    handle_clear();
    print_banner();
    check_docker();

    let mut docker_note_shown = false;
    // Last folder used on each drive, so `C:` after `D:` returns to where you
    // were on C:, as in cmd (Windows only).
    let mut drive_dirs: HashMap<char, PathBuf> = HashMap::new();

    loop {
        print!(
            "✨ {} ▶️ ",
            get_current_dir().unwrap_or_else(|_| "Unknown".into())
        );
        io::stdout().flush().expect("Failed to flush stdout");

        let mut input = String::new();
        INTERRUPTED.store(false, Ordering::SeqCst);
        match io::stdin().read_line(&mut input) {
            Ok(0) if INTERRUPTED.swap(false, Ordering::SeqCst) => {
                // Ctrl+C at the prompt (Windows can report it as an empty read):
                // start a fresh prompt instead of treating it as EOF.
                println!();
                continue;
            }
            Ok(0) => {
                // EOF (e.g. piped input ended)
                println!("\nEOF received. Exiting.");
                return 0;
            }
            Ok(_) => {}
            Err(e) => {
                eprintln!("Error reading input: {e}");
                return 1;
            }
        }
        // A Ctrl+C pressed while the prompt was idle (on Linux/macOS the read
        // simply carries on) must not hide errors from the command typed next.
        INTERRUPTED.store(false, Ordering::SeqCst);

        let input = input.trim();
        if input.is_empty() {
            continue;
        }

        // Split into command keyword and the rest
        let (keyword, rest) = match input.split_once(char::is_whitespace) {
            Some((k, r)) => (k, r.trim()),
            None => (input, ""),
        };

        match keyword.to_uppercase().as_str() {
            "EXIT" => {
                println!("Goodbye!");
                return 0;
            }

            "HELP" => println!("{HELP_TEXT}"),

            "VER" => println!("Docker Shell Version: {VERSION} (built {BUILD_DATE})"),

            "DOCKER" => {
                run_docker(rest);
                if !docker_note_shown {
                    println!(
                        "{} {}",
                        "ⓘ".bright_red(),
                        "Note: typing 'docker' first is not required.\n".bright_yellow()
                    );
                    docker_note_shown = true;
                }
            }

            // A bare drive letter ("D:") switches drive on Windows, as in cmd.
            k if cfg!(windows) && rest.is_empty() && drive_spec(k).is_some() => {
                if let Some(letter) = drive_spec(k) {
                    switch_drive(letter, &mut drive_dirs);
                }
            }

            "CLEAR" | "CLS" => handle_clear(),

            "CD" => {
                if rest.is_empty() {
                    match home_dir() {
                        Some(home) => {
                            if let Err(e) = env::set_current_dir(&home) {
                                eprintln!("Failed to change directory: {e}");
                            }
                        }
                        None => eprintln!("Could not determine your home folder."),
                    }
                } else if let Some(path) = required_path(rest, "CD [path]") {
                    if let Err(e) = env::set_current_dir(&path) {
                        eprintln!("Failed to change directory: {e}");
                    }
                }
            }

            "DIR" | "LS" => {
                let path = if rest.is_empty() {
                    Some(".".to_string())
                } else {
                    required_path(rest, "DIR [path]")
                };
                if let Some(path) = path {
                    if let Err(e) = list_directory(&path) {
                        eprintln!("Failed to list directory: {e}");
                    }
                }
            }

            "DEL" => handle_delete(rest),

            "MKDIR" | "MD" => {
                if let Some(path) = required_path(rest, "MKDIR <directory>") {
                    handle_mkdir(&path);
                }
            }

            "TOUCH" => {
                if let Some(path) = required_path(rest, "TOUCH <file>") {
                    handle_touch(&path);
                }
            }

            "NEW" => {
                if let Some(name) = required_path(rest, "NEW <project name>") {
                    handle_new_project(&name);
                }
            }

            "COPY" => handle_copy(rest),
            "REN" => handle_ren(rest),
            "RMDIR" | "RD" => handle_rmdir(rest),

            "DO" => {
                if rest.is_empty() {
                    eprintln!("Usage: DO <command> [args...]");
                } else {
                    run_shell_command(rest);
                }
            }

            "EDIT" => handle_edit(rest),

            // Anything else → forward to Docker
            _ => run_docker(input),
        }
    }
}

/// If `s` is a bare drive letter such as `D:` or `d:`, return the letter (upper case).
fn drive_spec(s: &str) -> Option<char> {
    let mut chars = s.chars();
    match (chars.next(), chars.next(), chars.next()) {
        (Some(letter), Some(':'), None) if letter.is_ascii_alphabetic() => {
            Some(letter.to_ascii_uppercase())
        }
        _ => None,
    }
}

/// The drive letter at the start of a path such as `C:\Users`, if any.
fn drive_of(path: &Path) -> Option<char> {
    let s = path.to_string_lossy();
    let s = s.strip_prefix(r"\\?\").unwrap_or(&s);
    drive_spec(s.get(..2)?)
}

/// Switch to another drive, returning to the folder last used on it in this
/// session (or that drive's current folder, as Windows knows it, otherwise).
fn switch_drive(letter: char, drive_dirs: &mut HashMap<char, PathBuf>) {
    // Remember where we are on the drive we're leaving.
    if let Ok(cwd) = env::current_dir() {
        if let Some(current) = drive_of(&cwd) {
            drive_dirs.insert(current, cwd);
        }
    }

    // Prefer the remembered folder; if it's gone, fall back to the drive itself.
    let fallback = PathBuf::from(format!("{letter}:"));
    let remembered = drive_dirs.get(&letter).cloned();
    let result = match remembered {
        Some(dir) => env::set_current_dir(&dir).or_else(|_| env::set_current_dir(&fallback)),
        None => env::set_current_dir(&fallback),
    };
    if let Err(e) = result {
        eprintln!("Can't switch to drive {letter}: ({e})");
    }
}

/// Print the startup banner. The version line is padded to the box width,
/// so it stays aligned whatever the version string's length.
fn print_banner() {
    let border = "═".repeat(BANNER_WIDTH);
    let title = "   Docker Shell | Type HELP for usage, EXIT to quit.";
    let version = format!("   Version: {VERSION}   Build Date: {BUILD_DATE}");
    println!();
    println!("╔{border}╗");
    println!("║{title:<BANNER_WIDTH$}║");
    println!("╠{border}╣");
    println!("║{version:<BANNER_WIDTH$}║");
    println!("╚{border}╝");
}

/// Gets current working directory
fn get_current_dir() -> Result<String, String> {
    env::current_dir()
        .map(|path| path.to_string_lossy().into_owned())
        .map_err(|e| e.to_string())
}

// ───────────────────────────── Argument helpers ─────────────────────────────

/// Split a command line into arguments, honouring quotes.
///
/// * Whitespace separates arguments outside quotes.
/// * `"..."` groups text; inside it, `\"` is a literal quote.
/// * Exception: a Windows folder path ending in a backslash, such as
///   `"C:\My Folder\"`, is read as the path `C:\My Folder\`. A `\"` counts as
///   backslash + closing quote when it is followed by whitespace or the end of
///   the line *and* the rest of the line has an even number of `"` (so it
///   still balances). Otherwise it is an escaped quote.
/// * `'...'` groups text literally (handy for Go templates).
/// * Quotes can sit inside an argument: `MSG="a b"` becomes `MSG=a b`.
/// * `""` produces an empty argument.
/// * Backslashes are otherwise kept as-is, so Windows paths such as
///   `-v C:\data:/data` pass through unchanged.
fn split_args(line: &str) -> Result<Vec<String>, String> {
    let mut args = Vec::new();
    let mut current = String::new();
    let mut in_arg = false; // true once the current argument has started (even if empty: "")
    let mut chars = line.char_indices().peekable();

    while let Some((_, c)) = chars.next() {
        match c {
            '"' => {
                in_arg = true;
                loop {
                    match chars.next() {
                        Some((i, '\\')) if chars.peek().map(|&(_, n)| n) == Some('"') => {
                            // '\\' and '"' are one byte each, so the text after
                            // the quote starts at i + 2.
                            let after = &line[i + 2..];
                            let ends_here = after.chars().next().is_none_or(char::is_whitespace)
                                && after.matches('"').count() % 2 == 0;
                            chars.next(); // consume the quote
                            if ends_here {
                                current.push('\\');
                                break; // that quote closed the argument
                            }
                            current.push('"');
                        }
                        Some((_, '"')) => break,
                        Some((_, ch)) => current.push(ch),
                        None => return Err("unterminated double quote (\")".into()),
                    }
                }
            }
            '\'' => {
                in_arg = true;
                loop {
                    match chars.next() {
                        Some((_, '\'')) => break,
                        Some((_, ch)) => current.push(ch),
                        None => return Err("unterminated single quote (')".into()),
                    }
                }
            }
            c if c.is_whitespace() => {
                if in_arg {
                    args.push(std::mem::take(&mut current));
                    in_arg = false;
                }
            }
            c => {
                in_arg = true;
                current.push(c);
            }
        }
    }
    if in_arg {
        args.push(current);
    }
    Ok(args)
}

/// Parse the arguments of a command that takes optional flags and one path.
/// Returns (flags present, lower-cased; the path), or prints the usage line
/// and returns None.
///
/// `"my file.txt"` and `'my file.txt'` work. For convenience an unquoted
/// path with spaces (`CD My Projects`) or an apostrophe (`DEL Glenn's.txt`)
/// is also taken as one path, as long as it contains no double quotes.
/// A leading `~` is expanded to the home folder.
fn path_with_flags(rest: &str, known: &[&str], usage: &str) -> Option<(Vec<String>, String)> {
    if rest.is_empty() {
        eprintln!("Usage: {usage}");
        return None;
    }
    match split_args(rest) {
        Ok(args) => {
            let (flags, paths) = take_flags(args, known);
            match paths.as_slice() {
                [p] => return Some((flags, expand_tilde(p))),
                [] => {
                    eprintln!("Usage: {usage}");
                    return None;
                }
                _ => {} // several words: maybe an unquoted path with spaces
            }
        }
        Err(e) if rest.contains('"') => {
            eprintln!("{} {e}", "Error:".bright_red());
            return None;
        }
        Err(_) => {} // e.g. an apostrophe in an unquoted name
    }

    if rest.contains('"') {
        eprintln!("Usage: {usage}  (quote paths that contain spaces)");
        return None;
    }

    // Unquoted path containing spaces or an apostrophe: the words that aren't
    // flags make up the path.
    let mut flags = Vec::new();
    let mut words = Vec::new();
    for w in rest.split_whitespace() {
        let lower = w.to_lowercase();
        if known.contains(&lower.as_str()) {
            flags.push(lower);
        } else {
            words.push(w);
        }
    }
    if words.is_empty() {
        eprintln!("Usage: {usage}");
        return None;
    }
    // With no flags, keep the path exactly as typed (including repeated spaces).
    let path = if flags.is_empty() {
        rest.to_string()
    } else {
        words.join(" ")
    };
    Some((flags, expand_tilde(&path)))
}

/// Parse the argument of a command that takes exactly one path and no flags,
/// printing the usage line if it is missing or malformed.
fn required_path(rest: &str, usage: &str) -> Option<String> {
    path_with_flags(rest, &[], usage).map(|(_, p)| p)
}

/// Split already-parsed arguments into (flags present, remaining args).
/// Flags are matched case-insensitively against `known`.
fn take_flags(args: Vec<String>, known: &[&str]) -> (Vec<String>, Vec<String>) {
    let mut flags = Vec::new();
    let mut rest = Vec::new();
    for a in args {
        let lower = a.to_lowercase();
        if known.contains(&lower.as_str()) {
            flags.push(lower);
        } else {
            rest.push(a);
        }
    }
    (flags, rest)
}

/// The user's home folder (USERPROFILE on Windows, HOME elsewhere).
fn home_dir() -> Option<PathBuf> {
    let var = if cfg!(windows) { "USERPROFILE" } else { "HOME" };
    env::var_os(var)
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
}

/// Expand a leading `~`, `~/` or `~\` to the home folder.
fn expand_tilde(p: &str) -> String {
    if p == "~" {
        if let Some(h) = home_dir() {
            return h.to_string_lossy().into_owned();
        }
    } else if let Some(tail) = p.strip_prefix("~/").or_else(|| p.strip_prefix("~\\")) {
        if let Some(h) = home_dir() {
            return h.join(tail).to_string_lossy().into_owned();
        }
    }
    p.to_string()
}

/// Ask a yes/no question on the console. Anything other than y/yes
/// (including end of input) counts as no.
fn confirm(question: &str) -> bool {
    print!("{} (Y/N) ", question);
    io::stdout().flush().ok();
    let mut answer = String::new();
    match io::stdin().read_line(&mut answer) {
        Ok(n) if n > 0 => matches!(answer.trim().to_lowercase().as_str(), "y" | "yes"),
        _ => false,
    }
}

/// True if both paths exist and refer to the same file or directory.
/// Compares the file system's own identity (device + inode on Unix, volume
/// serial + file index on Windows), so hard links, symlinks and different
/// spellings of the same path are all recognised.
fn points_to_same_file(a: &Path, b: &Path) -> bool {
    ::same_file::is_same_file(a, b).unwrap_or(false)
}

// ───────────────────────────── Running programs ─────────────────────────────

/// Report a failed exit status, unless the user stopped the command with Ctrl+C.
fn report_status(what: &str, status: std::process::ExitStatus) {
    if !status.success() && !INTERRUPTED.load(Ordering::SeqCst) {
        eprintln!("{what} exited with status: {status}\n");
    }
}

/// DO built-in: run a command line through the system shell, so shell
/// built-ins (dir, type, echo), pipes and redirection all work.
fn run_shell_command(cmd_line: &str) {
    if changes_directory(cmd_line) {
        println!(
            "{} {}",
            "ⓘ".bright_red(),
            "DO runs in a separate shell, so changing folders there doesn't affect \
             Docker Shell. Use CD instead (without DO)."
                .bright_yellow()
        );
        return;
    }

    #[cfg(windows)]
    let mut cmd = {
        use std::os::windows::process::CommandExt;
        let mut c = Command::new("cmd");
        // /S /C "line": cmd strips exactly the outer quotes and runs the rest as typed.
        c.args(["/S", "/C"]).raw_arg(format!("\"{cmd_line}\""));
        c
    };
    #[cfg(not(windows))]
    let mut cmd = {
        let mut c = Command::new("sh");
        c.arg("-c").arg(cmd_line);
        c
    };

    match cmd.status() {
        Ok(status) => report_status("Command", status),
        Err(e) => eprintln!("Failed to run command: {e}"),
    }
}

/// True if a DO command line is only a change of folder (cd, chdir, pushd,
/// popd, including cmd's `cd..` / `cd\` forms), which would have no lasting
/// effect. Lines that do more, like `cd sub && make`, still run.
fn changes_directory(cmd_line: &str) -> bool {
    let line = cmd_line.trim();
    if line.contains(['&', ';', '|']) {
        return false;
    }
    let first = line.split_whitespace().next().unwrap_or("").to_lowercase();
    matches!(first.as_str(), "cd" | "chdir" | "pushd" | "popd")
        || first.starts_with("cd.")
        || first.starts_with("cd\\")
        || first.starts_with("cd/")
}

/// File name of the editor started by EDIT. It is looked for in the folder
/// Docker Shell itself runs from, so the two programs are installed together.
#[cfg(windows)]
const EDITOR_EXE: &str = "dedit.exe";
#[cfg(not(windows))]
const EDITOR_EXE: &str = "dedit";

/// Full path of the editor: next to the running docksh executable.
fn editor_path() -> Result<PathBuf, String> {
    let exe = env::current_exe()
        .map_err(|e| format!("could not find Docker Shell's own folder: {e}"))?;
    let dir = exe
        .parent()
        .ok_or_else(|| "could not find Docker Shell's own folder".to_string())?;
    Ok(dir.join(EDITOR_EXE))
}

/// Arguments to pass to the editor for `EDIT <rest>`. Quoted arguments work as
/// usual, so dedit's own options can be given (`EDIT web:/etc/nginx/nginx.conf
/// --reload "nginx -s reload"`). For convenience an unquoted name with spaces
/// (`EDIT my notes.txt`) is taken as one file if that file exists, and an
/// unquoted name with an apostrophe (`EDIT Glenn's.txt`) is always one file.
/// A leading `~` is expanded in each argument.
fn edit_args(rest: &str) -> Result<Vec<String>, String> {
    if rest.is_empty() {
        return Ok(Vec::new());
    }
    match split_args(rest) {
        Ok(args) => {
            if args.len() > 1
                && !rest.contains(['"', '\''])
                && Path::new(&expand_tilde(rest)).is_file()
            {
                return Ok(vec![expand_tilde(rest)]);
            }
            Ok(args.iter().map(|a| expand_tilde(a)).collect())
        }
        Err(_) if !rest.contains('"') => Ok(vec![expand_tilde(rest)]),
        Err(e) => Err(e),
    }
}

/// EDIT built-in: run dedit from Docker Shell's folder in this console and
/// wait for it to close. With no file, dedit starts with an empty buffer.
fn handle_edit(rest: &str) {
    let editor = match editor_path() {
        Ok(p) => p,
        Err(e) => {
            eprintln!("{} {e}", "Error:".bright_red());
            return;
        }
    };
    if !editor.is_file() {
        let dir = editor
            .parent()
            .map(|d| d.display().to_string())
            .unwrap_or_default();
        eprintln!(
            "{} {EDITOR_EXE} not found. Put it in the same folder as Docker Shell ({dir}).",
            "Error:".bright_red()
        );
        return;
    }
    let args = match edit_args(rest) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("{} {e}", "Error:".bright_red());
            return;
        }
    };

    let result = Command::new(&editor).args(&args).status();
    // A full-screen editor may leave the console in its own mode; put Docker
    // Shell's settings (UTF-8, ANSI colours) back before the next prompt.
    ConsoleGuard::reapply();
    match result {
        Ok(status) => report_status("Editor", status),
        Err(e) => eprintln!("Failed to start {}: {e}", editor.display()),
    }
}

/// Pass the input string as arguments to the `docker` binary.
fn run_docker(args_str: &str) {
    let args = match split_args(args_str) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("{} {e}", "Error:".bright_red());
            return;
        }
    };

    match Command::new("docker").args(&args).status() {
        Ok(status) => report_status("docker", status),
        Err(e) => eprintln!("Failed to run docker: {e}"),
    }
}

/// Startup check: confirm the docker CLI is on PATH and the engine is reachable,
/// and warn if the engine is older than the recommended version. Gives up after
/// DOCKER_CHECK_TIMEOUT so a slow-starting Docker Desktop can't stall the shell.
fn check_docker() {
    let child = Command::new("docker")
        .args(["version", "--format", "{{.Server.Version}}"])
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn();

    let warn = |msg: String| println!("{} {}\n", "⚠".bright_red(), msg.bright_yellow());

    let child = match child {
        Ok(c) => c,
        Err(e) if e.kind() == io::ErrorKind::NotFound => {
            warn("Docker CLI not found on PATH. Install Docker, or add it to PATH.".into());
            return;
        }
        Err(e) => {
            warn(format!("Could not run docker: {e}"));
            return;
        }
    };

    // Wait on a helper thread so we can time out. If it times out, the
    // `docker version` process is left to finish on its own.
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        let _ = tx.send(child.wait_with_output());
    });

    match rx.recv_timeout(DOCKER_CHECK_TIMEOUT) {
        Err(_) => warn(format!(
            "Docker did not respond within {} seconds. The engine may still be starting.",
            DOCKER_CHECK_TIMEOUT.as_secs()
        )),
        Ok(Err(e)) => warn(format!("Could not run docker: {e}")),
        Ok(Ok(out)) if !out.status.success() => warn(
            "Docker engine is not reachable. Is Docker Desktop / the Docker service running?"
                .into(),
        ),
        Ok(Ok(out)) => {
            let ver = String::from_utf8_lossy(&out.stdout).trim().to_string();
            match parse_version(&ver) {
                Some(v) if v < MIN_DOCKER_VERSION => {
                    let (a, b, c) = MIN_DOCKER_VERSION;
                    warn(format!(
                        "Docker Engine {ver} detected; {a}.{b}.{c} or later is recommended."
                    ));
                }
                _ => println!("{} Docker Engine {ver}\n", "✔".bright_green()),
            }
        }
    }
}

/// Parse "29.5.2" (or "29.5.2-rc.1", "29.5") into (major, minor, patch).
fn parse_version(s: &str) -> Option<(u32, u32, u32)> {
    let core = s.split(['-', '+']).next()?;
    let mut parts = core.split('.').map(|p| p.parse::<u32>());
    let major = parts.next()?.ok()?;
    let minor = parts.next().unwrap_or(Ok(0)).ok()?;
    let patch = parts.next().unwrap_or(Ok(0)).ok()?;
    Some((major, minor, patch))
}

// ───────────────────────────── File-system built-ins ────────────────────────

/// Format a SystemTime as local "YYYY-MM-DD HH:MM:SS".
fn format_modified(time: SystemTime) -> String {
    let local: chrono::DateTime<chrono::Local> = time.into();
    local.format("%Y-%m-%d %H:%M:%S").to_string()
}

/// DIR / LS: list a directory, folders first, then files, both alphabetically.
/// Symbolic links are followed, so a link to a folder is shown as a folder.
/// An entry whose details can't be read is still listed instead of
/// stopping the whole listing.
fn list_directory(path: &str) -> Result<(), Box<dyn std::error::Error>> {
    let dir_path = Path::new(path);

    if !dir_path.exists() {
        return Err(format!("Path '{}' does not exist", path).into());
    }
    if !dir_path.is_dir() {
        return Err(format!("Path '{}' is not a directory", path).into());
    }

    println!("Contents of '{}':", path);
    println!("{}", "-".repeat(60));

    // Read each entry's metadata once: follow links first, and fall back to the
    // link itself if the target is missing (a broken link).
    let mut entries: Vec<(String, Option<fs::Metadata>)> = fs::read_dir(dir_path)?
        .filter_map(|entry| entry.ok())
        .map(|entry| {
            let name = entry.file_name().to_string_lossy().into_owned();
            let meta = fs::metadata(entry.path())
                .or_else(|_| entry.metadata())
                .ok();
            (name, meta)
        })
        .collect();

    entries.sort_by_cached_key(|(name, meta)| {
        let is_dir = meta.as_ref().map(|m| m.is_dir()).unwrap_or(false);
        (!is_dir, name.to_lowercase())
    });

    if entries.is_empty() {
        println!("  (empty directory)");
    } else {
        for (name, meta) in &entries {
            match meta {
                Some(m) => {
                    let modified = m
                        .modified()
                        .map(format_modified)
                        .unwrap_or_else(|_| "unknown".into());
                    if m.is_dir() {
                        println!("  📁 {}/  [modified: {}]", name, modified);
                    } else {
                        println!(
                            "  📄 {}  ({} bytes)  [modified: {}]",
                            name,
                            m.len(),
                            modified
                        );
                    }
                }
                None => println!("  ❔ {}  (details unavailable)", name),
            }
        }
    }

    println!("{}", "-".repeat(60));
    println!("Total: {} item(s)\n", entries.len());

    Ok(())
}

/// TOUCH: create an empty file if it doesn't exist, or update its modified time if it does.
fn handle_touch(filename: &str) {
    let path = Path::new(filename);

    if path.exists() {
        let now = filetime::FileTime::now();
        match filetime::set_file_mtime(path, now) {
            Ok(_) => println!("Touched: {}", filename),
            Err(e) => eprintln!("Error updating timestamp for '{}': {}", filename, e),
        }
    } else {
        match OpenOptions::new()
            .create(true)
            .truncate(false)
            .write(true)
            .open(path)
        {
            Ok(_) => println!("Created: {}", filename),
            Err(e) => eprintln!("Error creating '{}': {}", filename, e),
        }
    }
}

const DOCKERFILE_TEMPLATE: &str = r#"# syntax=docker/dockerfile:1
# Starter Dockerfile created by Docker Shell (NEW).
# Pin a specific base image version for production builds.
FROM alpine:latest

WORKDIR /app

# Copy the project into the image (.dockerignore controls what is excluded).
COPY . .

# Replace with your application's start command.
CMD ["sh"]
"#;

const DOCKERIGNORE_TEMPLATE: &str = r#"# Files excluded from the build context (and therefore from COPY . .)
# Keep secrets out of images:
.env
.git
.gitignore
*.log
compose.yaml
Dockerfile
.dockerignore
"#;

const ENV_TEMPLATE: &str = r#"# Environment variables, one KEY=value per line.
# compose.yaml passes these into the container (env_file),
# and Compose also uses them for ${VAR} substitution.
# With plain docker run, use:  run --env-file .env <image>
# This file is listed in .dockerignore so it is never baked into the image.
# EXAMPLE_KEY=example_value
"#;

const COMPOSE_TEMPLATE: &str = r#"# Starter Compose file created by Docker Shell (NEW).
# Build and start:  compose up --build
# Stop and remove:  compose down
services:
  app:
    build: .
    env_file: .env
    # ports:
    #   - "8080:80"
    # volumes:
    #   - ./data:/data
"#;

/// NEW: create a project folder with a starter Dockerfile, .dockerignore,
/// .env and compose.yaml, open it in the file manager, and CD into it.
/// If any starter file can't be written, the new folder is removed again.
fn handle_new_project(name: &str) {
    let project_path = Path::new(name);
    if let Err(msg) = scaffold_project(project_path) {
        eprintln!("{msg}");
        return;
    }
    open_folder_in_explorer(&project_path.to_string_lossy());

    match env::set_current_dir(project_path) {
        Ok(_) => println!("Changed directory to: {}", name),
        Err(e) => eprintln!("Error changing directory to '{}': {}", name, e),
    }
}

/// The starter files NEW writes into a project folder.
const STARTER_FILES: [(&str, &str); 4] = [
    ("Dockerfile", DOCKERFILE_TEMPLATE),
    (".dockerignore", DOCKERIGNORE_TEMPLATE),
    (".env", ENV_TEMPLATE),
    ("compose.yaml", COMPOSE_TEMPLATE),
];

/// Create the project folder and its starter files, reporting each one.
/// The folder must not already exist. If any file can't be written, the new
/// folder is removed again and an error message is returned.
fn scaffold_project(project_path: &Path) -> Result<(), String> {
    let name = project_path.display();
    if project_path.exists() {
        return Err(format!("Error: '{}' already exists.", name));
    }
    fs::create_dir_all(project_path)
        .map_err(|e| format!("Error creating project folder '{}': {}", name, e))?;
    println!("Created project folder: {}", name);

    for (file_name, contents) in STARTER_FILES {
        let result = OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(project_path.join(file_name))
            .and_then(|mut f| f.write_all(contents.as_bytes()));
        match result {
            Ok(_) => println!("Created: {}/{}", name, file_name),
            Err(e) => {
                // We created this folder moments ago, so it's safe to roll back.
                let cleanup = match fs::remove_dir_all(project_path) {
                    Ok(_) => format!("Removed incomplete project folder '{}'.", name),
                    Err(e2) => format!("Could not remove incomplete folder '{}': {}", name, e2),
                };
                return Err(format!("Error creating {}: {}\n{}", file_name, e, cleanup));
            }
        }
    }
    Ok(())
}

/// Open a folder in the native file manager: `explorer` on Windows,
/// `open` on macOS, `xdg-open` on Linux and other Unix-like systems.
fn open_folder_in_explorer(path: &str) {
    let program = if cfg!(target_os = "windows") {
        "explorer"
    } else if cfg!(target_os = "macos") {
        "open"
    } else {
        "xdg-open"
    };

    // Explorer doesn't reliably accept forward slashes (e.g. NEW proj/sub).
    let path = if cfg!(target_os = "windows") {
        path.replace('/', "\\")
    } else {
        path.to_string()
    };

    match Command::new(program).arg(&path).spawn() {
        Ok(mut child) => {
            println!("Opened folder: {}", path);
            // Reap the process when it exits so it doesn't linger as a zombie.
            thread::spawn(move || {
                let _ = child.wait();
            });
        }
        Err(e) => eprintln!("Failed to open folder '{}': {}", path, e),
    }
}

/// MKDIR / MD: create a directory, including any missing parents (a/b/c).
fn handle_mkdir(dirname: &str) {
    let path = Path::new(dirname);

    if path.exists() {
        eprintln!("Already exists: '{}'", dirname);
        return;
    }

    match fs::create_dir_all(path) {
        Ok(_) => println!("Created directory: {}", dirname),
        Err(e) => eprintln!("Error creating '{}': {}", dirname, e),
    }
}

/// RMDIR / RD [-r] [/Y] <dir>: remove a directory.
/// Without -r only an empty directory is removed. With -r its contents are
/// removed too, after a confirmation prompt unless /Y is given. The current
/// directory, any folder containing it, and drive/file-system roots are refused.
fn handle_rmdir(rest: &str) {
    const USAGE: &str = "Usage: RMDIR [-r] [/Y] <directory>";
    let args = match split_args(rest) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("{} {e}", "Error:".bright_red());
            return;
        }
    };
    let (flags, paths) = take_flags(args, &["-r", "--recursive", "/y", "-y", "--yes"]);
    let recursive = flags.iter().any(|f| f == "-r" || f == "--recursive");
    let yes = flags.iter().any(|f| f == "/y" || f == "-y" || f == "--yes");

    let dirname = match paths.as_slice() {
        [d] => expand_tilde(d),
        _ => {
            eprintln!("{USAGE}  (quote paths that contain spaces)");
            return;
        }
    };
    let path = Path::new(&dirname);

    if !path.exists() {
        eprintln!("Not found: '{}'", dirname);
        return;
    }
    if !path.is_dir() {
        eprintln!("Not a directory: '{}'", dirname);
        return;
    }

    // Safety checks on the fully resolved paths. If either path can't be
    // resolved (possible on some network shares, RAM disks or unusual drives),
    // a recursive delete is refused rather than done unchecked. A plain RMDIR
    // can only remove an empty folder, so it may go ahead.
    let resolved = fs::canonicalize(path).and_then(|target| {
        env::current_dir()
            .and_then(fs::canonicalize)
            .map(|cwd| (target, cwd))
    });
    match resolved {
        Ok((target, cwd)) => {
            if target.parent().is_none() {
                eprintln!(
                    "Error: refusing to remove a root directory ('{}').",
                    dirname
                );
                return;
            }
            if cwd.starts_with(&target) {
                eprintln!(
                    "Error: '{}' is the current directory or contains it. CD somewhere else first.",
                    dirname
                );
                return;
            }
        }
        Err(e) if recursive => {
            eprintln!(
                "Error: can't safely check '{}' before a recursive delete ({}). Nothing was removed.",
                dirname, e
            );
            return;
        }
        Err(_) => {} // non-recursive: remove_dir fails on its own unless the folder is empty
    }

    if recursive && !yes && !confirm(&format!("Remove '{}' and ALL of its contents?", dirname)) {
        println!("Cancelled.");
        return;
    }

    let result = if recursive {
        fs::remove_dir_all(path)
    } else {
        fs::remove_dir(path)
    };

    match result {
        Ok(_) => println!("Removed directory: {}", dirname),
        Err(e) if e.kind() == io::ErrorKind::DirectoryNotEmpty => {
            eprintln!(
                "Error: '{}' is not empty. Use RMDIR -r to remove recursively.",
                dirname
            );
        }
        Err(e) => eprintln!("Error removing '{}': {}", dirname, e),
    }
}

/// COPY [/Y] <source> <destination>: copy a file. If the destination is an
/// existing directory, the file is copied into it under the same name.
/// Missing parent directories are created. Copying a file onto itself is
/// refused, and an existing destination is only overwritten after a
/// confirmation prompt, or when /Y is given.
fn handle_copy(rest: &str) {
    const USAGE: &str =
        "Usage: COPY [/Y] <source> <destination>  (quote paths that contain spaces)";
    let args = match split_args(rest) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("{} {e}", "Error:".bright_red());
            return;
        }
    };
    let (flags, paths) = take_flags(args, &["/y", "-y", "--yes"]);
    let yes = !flags.is_empty();

    let (src_str, dst_str) = match paths.as_slice() {
        [s, d] => (expand_tilde(s), expand_tilde(d)),
        _ => {
            eprintln!("{USAGE}");
            return;
        }
    };
    let src = Path::new(&src_str);
    let dst = Path::new(&dst_str);

    if !src.exists() {
        eprintln!("Source not found: '{}'", src_str);
        return;
    }
    if src.is_dir() {
        eprintln!(
            "Error: '{}' is a directory. COPY only supports files.",
            src_str
        );
        return;
    }

    // A destination ending in a path separator ("newdir/", or "newdir\" on
    // Windows) means "copy into this folder", so create it if needed.
    let wants_dir = dst_str.ends_with(std::path::is_separator);
    let mut created_dir = false;
    if wants_dir && !dst.is_dir() {
        if let Err(e) = fs::create_dir_all(dst) {
            eprintln!("Error creating directory '{}': {}", dst_str, e);
            return;
        }
        println!("Created directory: {}", dst_str);
        created_dir = true;
    }

    // If destination is a directory, copy file into it with the same name
    let resolved_dst = if dst.is_dir() {
        match src.file_name() {
            Some(name) => dst.join(name),
            None => {
                eprintln!("Error: cannot determine the file name of '{}'.", src_str);
                return;
            }
        }
    } else {
        dst.to_path_buf()
    };

    if resolved_dst.exists() {
        if points_to_same_file(src, &resolved_dst) {
            eprintln!("Error: source and destination are the same file. Nothing copied.");
            return;
        }
        if resolved_dst.is_dir() {
            eprintln!(
                "Error: '{}' is a directory and can't be overwritten by a file.",
                resolved_dst.display()
            );
            return;
        }
        if !yes && !confirm(&format!("Overwrite '{}'?", resolved_dst.display())) {
            println!("Cancelled.");
            return;
        }
    }

    // Create parent directories of the destination if they don't exist
    if let Some(parent) = resolved_dst.parent() {
        if !parent.as_os_str().is_empty() {
            if let Err(e) = fs::create_dir_all(parent) {
                eprintln!("Error creating destination directory: {}", e);
                return;
            }
        }
    }

    let dst_existed = fs::symlink_metadata(&resolved_dst).is_ok();

    match fs::copy(src, &resolved_dst) {
        Ok(bytes) => println!(
            "Copied '{}' -> '{}' ({} bytes)",
            src_str,
            resolved_dst.display(),
            bytes
        ),
        Err(e) => {
            eprintln!(
                "Error copying '{}' to '{}': {}",
                src_str,
                resolved_dst.display(),
                e
            );
            // A failed copy can leave a partial file behind. Remove it if this
            // copy created it (never a file that was there before).
            if !dst_existed && fs::remove_file(&resolved_dst).is_ok() {
                eprintln!("Removed the incomplete file '{}'.", resolved_dst.display());
            }
            // Likewise the folder we created for this copy.
            // (remove_dir only succeeds if it is empty.)
            if created_dir && fs::remove_dir(dst).is_ok() {
                eprintln!("Removed the empty folder '{}'.", dst_str);
            }
        }
    }
}

/// File-name comparisons ignore letter case on Windows and macOS, whose
/// default file systems are case-insensitive.
const CASE_INSENSITIVE_FS: bool = cfg!(any(windows, target_os = "macos"));

/// Match a file name against a pattern where `*` is any run of characters
/// (including none) and `?` is exactly one character.
fn wildcard_match(pattern: &str, name: &str, ignore_case: bool) -> bool {
    let prep = |s: &str| -> Vec<char> {
        if ignore_case {
            s.to_lowercase().chars().collect()
        } else {
            s.chars().collect()
        }
    };
    let (p, n) = (prep(pattern), prep(name));
    let (mut pi, mut ni) = (0, 0);
    let mut backtrack: Option<(usize, usize)> = None; // (pattern pos after '*', name pos)

    while ni < n.len() {
        if pi < p.len() && (p[pi] == '?' || p[pi] == n[ni]) {
            pi += 1;
            ni += 1;
        } else if pi < p.len() && p[pi] == '*' {
            backtrack = Some((pi + 1, ni));
            pi += 1;
        } else if let Some((star_p, star_n)) = backtrack {
            // Let the last '*' absorb one more character and try again.
            pi = star_p;
            ni = star_n + 1;
            backtrack = Some((star_p, ni));
        } else {
            return false;
        }
    }
    p[pi..].iter().all(|&c| c == '*')
}

/// DEL [/Y] <file or pattern>: delete a file, or every file matching a
/// wildcard pattern such as `*.log` or `build-??.txt`. Wildcards are allowed
/// in the file name only, not in folder names. Folders are never deleted
/// (use RMDIR). When a pattern matches more than one file, the list is shown
/// and confirmed first, unless /Y is given.
fn handle_delete(rest: &str) {
    const USAGE: &str = "DEL [/Y] <file or pattern>  (wildcards: * and ?)";
    let Some((flags, target)) = path_with_flags(rest, &["/y", "-y", "--yes", "/q"], USAGE) else {
        return;
    };
    let yes = !flags.is_empty();

    let path = Path::new(&target);
    let file_part = path
        .file_name()
        .map(|f| f.to_string_lossy().into_owned())
        .unwrap_or_default();
    let parent = path.parent().filter(|p| !p.as_os_str().is_empty());

    if parent.is_some_and(|p| p.to_string_lossy().contains(['*', '?'])) {
        eprintln!("Error: wildcards are only supported in the file name, not in folder names.");
        return;
    }
    if file_part.contains(['*', '?']) {
        delete_matching(parent.unwrap_or(Path::new(".")), &file_part, &target, yes);
    } else {
        delete_one(&target);
    }
}

/// Delete every file in `dir` whose name matches `pattern`.
fn delete_matching(dir: &Path, pattern: &str, shown_pattern: &str, yes: bool) {
    let entries = match fs::read_dir(dir) {
        Ok(e) => e,
        Err(e) => {
            eprintln!("Error reading folder '{}': {}", dir.display(), e);
            return;
        }
    };

    // Files only: anything that is (or links to) a folder is skipped.
    let mut matches: Vec<PathBuf> = entries
        .filter_map(|e| e.ok())
        .filter(|e| {
            wildcard_match(
                pattern,
                &e.file_name().to_string_lossy(),
                CASE_INSENSITIVE_FS,
            )
        })
        .map(|e| e.path())
        .filter(|p| !fs::metadata(p).map(|m| m.is_dir()).unwrap_or(false))
        .collect();
    matches.sort();

    if matches.is_empty() {
        eprintln!("No files match '{}'.", shown_pattern);
        return;
    }

    if matches.len() > 1 && !yes {
        const SHOW: usize = 10;
        println!("{} files match '{}':", matches.len(), shown_pattern);
        for m in matches.iter().take(SHOW) {
            println!("  {}", m.display());
        }
        if matches.len() > SHOW {
            println!("  ... and {} more", matches.len() - SHOW);
        }
        if !confirm(&format!("Delete these {} files?", matches.len())) {
            println!("Cancelled.");
            return;
        }
    }

    let mut deleted = 0;
    for m in &matches {
        match fs::remove_file(m) {
            Ok(_) => {
                println!("Deleted: {}", m.display());
                deleted += 1;
            }
            Err(e) => eprintln!("Error deleting '{}': {}", m.display(), e),
        }
    }
    if matches.len() > 1 {
        println!("Deleted {} of {} file(s).", deleted, matches.len());
    }
}

/// Delete a single file. Folders are refused (use RMDIR).
fn delete_one(filename: &str) {
    let path = Path::new(filename);

    // symlink_metadata so a broken link can still be deleted.
    if fs::symlink_metadata(path).is_err() {
        eprintln!("Not found: '{}'", filename);
        return;
    }
    if path.is_dir() {
        eprintln!(
            "Error: '{}' is a directory. Use RMDIR to remove directories.",
            filename
        );
        return;
    }

    match fs::remove_file(path) {
        Ok(_) => println!("Deleted: {}", filename),
        Err(e) => eprintln!("Error deleting '{}': {}", filename, e),
    }
}

/// CLEAR / CLS: clear the screen with the ANSI sequence
/// "erase display" + "cursor home" (works on Windows 10+ once VT mode is on).
fn handle_clear() {
    if !stdout_is_terminal() {
        return; // nothing to clear when output goes to a file or pipe
    }
    print!("\x1B[2J\x1B[H");
    io::stdout().flush().ok();
}

/// True when standard output is an interactive terminal (not a file or pipe).
fn stdout_is_terminal() -> bool {
    io::stdout().is_terminal()
}

/// REN <oldname> <newname>: rename a file or directory. Refuses to replace an
/// existing item, except for a change of letter case only (readme → README)
/// on case-insensitive file systems such as Windows and macOS.
fn handle_ren(rest: &str) {
    const USAGE: &str = "Usage: REN <oldname> <newname>  (quote names that contain spaces)";
    let args = match split_args(rest) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("{} {e}", "Error:".bright_red());
            return;
        }
    };
    let (old_str, new_str) = match args.as_slice() {
        [o, n] => (expand_tilde(o), expand_tilde(n)),
        _ => {
            eprintln!("{USAGE}");
            return;
        }
    };
    let old_path = Path::new(&old_str);
    let new_path = Path::new(&new_str);

    if !old_path.exists() {
        eprintln!("Not found: '{}'", old_str);
        return;
    }

    // Allow replacing an "existing" item only for a letter-case change of the
    // same name on a case-insensitive file system (readme.txt → README.txt).
    // A different name that merely points at the same file (a symlink or hard
    // link) is still refused.
    let case_only_change = old_str != new_str
        && old_str.to_lowercase() == new_str.to_lowercase()
        && points_to_same_file(old_path, new_path);
    if new_path.exists() && !case_only_change {
        eprintln!("Error: '{}' already exists.", new_str);
        return;
    }

    match fs::rename(old_path, new_path) {
        Ok(_) => println!("Renamed '{}' -> '{}'", old_str, new_str),
        Err(e) => eprintln!("Error renaming '{}': {}", old_str, e),
    }
}

// ───────────────────────────── Console setup ────────────────────────────────

/// Raw Win32 console API (kernel32), so no winapi crate is needed.
#[cfg(windows)]
mod win {
    pub type Handle = *mut std::ffi::c_void;

    extern "system" {
        pub fn GetConsoleOutputCP() -> u32;
        pub fn SetConsoleOutputCP(code_page: u32) -> i32;
        pub fn GetStdHandle(std_handle: u32) -> Handle;
        pub fn GetConsoleMode(handle: Handle, mode: *mut u32) -> i32;
        pub fn SetConsoleMode(handle: Handle, mode: u32) -> i32;
    }

    pub const STD_OUTPUT_HANDLE: u32 = 0xFFFF_FFF5; // (DWORD)-11
    pub const ENABLE_VIRTUAL_TERMINAL_PROCESSING: u32 = 0x0004;
    pub const CP_UTF8: u32 = 65001;

    /// The console's output handle, or None if there isn't a usable one.
    pub fn stdout_handle() -> Option<Handle> {
        let h = unsafe { GetStdHandle(STD_OUTPUT_HANDLE) };
        // NULL = no console; -1 = INVALID_HANDLE_VALUE
        if h.is_null() || h as isize == -1 {
            None
        } else {
            Some(h)
        }
    }
}

/// Console settings changed for the session, put back when dropped.
///
/// On Windows: switches output to UTF-8 (code page 65001) and turns on ANSI/VT
/// processing for colours, remembering the previous code page and console mode
/// so the window you started Docker Shell from is left exactly as it was.
/// Linux/macOS terminals are UTF-8 with ANSI support already, so nothing changes.
struct ConsoleGuard {
    #[cfg(windows)]
    original_code_page: u32,
    #[cfg(windows)]
    original_mode: Option<u32>,
}

impl ConsoleGuard {
    #[cfg(windows)]
    fn setup() -> Self {
        unsafe {
            // GetConsoleOutputCP returns 0 when there is no console.
            let original_code_page = win::GetConsoleOutputCP();
            if original_code_page != 0 {
                win::SetConsoleOutputCP(win::CP_UTF8);
            }

            let mut original_mode = None;
            if let Some(handle) = win::stdout_handle() {
                let mut mode: u32 = 0;
                if win::GetConsoleMode(handle, &mut mode) != 0 {
                    original_mode = Some(mode);
                    let vt_on =
                        win::SetConsoleMode(handle, mode | win::ENABLE_VIRTUAL_TERMINAL_PROCESSING)
                            != 0;
                    if !vt_on {
                        // Older consoles without ANSI support would show the
                        // colour codes as text, so turn colours off.
                        colored::control::set_override(false);
                    }
                }
            }

            ConsoleGuard {
                original_code_page,
                original_mode,
            }
        }
    }

    #[cfg(not(windows))]
    fn setup() -> Self {
        ConsoleGuard {}
    }

    /// Turn UTF-8 output and ANSI processing back on after a full-screen
    /// program (EDIT) that may have changed them. The originals saved by
    /// setup() are untouched, so exit still restores the starting console.
    #[cfg(windows)]
    fn reapply() {
        unsafe {
            if win::GetConsoleOutputCP() != 0 {
                win::SetConsoleOutputCP(win::CP_UTF8);
            }
            if let Some(handle) = win::stdout_handle() {
                let mut mode: u32 = 0;
                if win::GetConsoleMode(handle, &mut mode) != 0 {
                    win::SetConsoleMode(handle, mode | win::ENABLE_VIRTUAL_TERMINAL_PROCESSING);
                }
            }
        }
    }

    #[cfg(not(windows))]
    fn reapply() {}
}

#[cfg(windows)]
impl Drop for ConsoleGuard {
    fn drop(&mut self) {
        io::stdout().flush().ok();
        unsafe {
            if self.original_code_page != 0 {
                win::SetConsoleOutputCP(self.original_code_page);
            }
            if let (Some(mode), Some(handle)) = (self.original_mode, win::stdout_handle()) {
                win::SetConsoleMode(handle, mode);
            }
        }
    }
}

// ───────────────────────────── Tests ────────────────────────────────────────

#[cfg(test)]
mod tests {
    use super::*;

    fn s(v: &[&str]) -> Vec<String> {
        v.iter().map(|x| x.to_string()).collect()
    }

    #[test]
    fn split_basic() {
        assert_eq!(split_args("ps -a").unwrap(), s(&["ps", "-a"]));
        assert_eq!(split_args("   ps    -a  ").unwrap(), s(&["ps", "-a"]));
        assert_eq!(split_args("").unwrap(), Vec::<String>::new());
    }

    #[test]
    fn split_quotes() {
        assert_eq!(
            split_args(r#"run -e "MSG=hello world" alpine"#).unwrap(),
            s(&["run", "-e", "MSG=hello world", "alpine"])
        );
        assert_eq!(
            split_args(r#"run -e MSG="hello world" alpine"#).unwrap(),
            s(&["run", "-e", "MSG=hello world", "alpine"])
        );
        assert_eq!(
            split_args(r#"ps --format "table {{.Names}}\t{{.Status}}""#).unwrap(),
            s(&["ps", "--format", r"table {{.Names}}\t{{.Status}}"])
        );
        assert_eq!(
            split_args(r#"exec web sh -c 'echo "hi there"'"#).unwrap(),
            s(&["exec", "web", "sh", "-c", r#"echo "hi there""#])
        );
        assert_eq!(
            split_args(r#"x "say \"hi\"""#).unwrap(),
            s(&["x", r#"say "hi""#])
        );
        assert_eq!(split_args(r#"a "" b"#).unwrap(), s(&["a", "", "b"]));
    }

    #[test]
    fn split_windows_paths() {
        assert_eq!(
            split_args(r"run -v C:\data:/data alpine").unwrap(),
            s(&["run", "-v", r"C:\data:/data", "alpine"])
        );
        assert_eq!(
            split_args(r#"run -v "C:\Program Files\x:/x" alpine"#).unwrap(),
            s(&["run", "-v", r"C:\Program Files\x:/x", "alpine"])
        );
    }

    #[test]
    fn split_trailing_backslash() {
        // A folder path ending in a backslash, at the end of the line or before another arg
        assert_eq!(
            split_args(r#"COPY a.txt "C:\My Folder\""#).unwrap(),
            s(&["COPY", "a.txt", r"C:\My Folder\"])
        );
        assert_eq!(
            split_args(r#"COPY "C:\A\" "D:\B\""#).unwrap(),
            s(&["COPY", r"C:\A\", r"D:\B\"])
        );
        // Escaped quotes that are followed by a space still work when the
        // rest of the line needs them to balance.
        assert_eq!(
            split_args(r#"x "say \"hi\" now""#).unwrap(),
            s(&["x", r#"say "hi" now"#])
        );
        assert_eq!(
            split_args(r#"run -e "A=\"x y\"" img"#).unwrap(),
            s(&["run", "-e", r#"A="x y""#, "img"])
        );
    }

    #[test]
    fn same_file_detects_links() {
        let dir = env::temp_dir().join(format!("docksh-test-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let a = dir.join("a.txt");
        let b = dir.join("b.txt");
        let hard = dir.join("hard.txt");
        fs::write(&a, "x").unwrap();
        fs::write(&b, "x").unwrap();
        let _ = fs::remove_file(&hard);
        fs::hard_link(&a, &hard).unwrap();
        assert!(points_to_same_file(&a, &a));
        assert!(points_to_same_file(&a, &hard)); // hard link: different path, same file
        assert!(!points_to_same_file(&a, &b));
        assert!(!points_to_same_file(&a, &dir.join("missing.txt")));
        fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn split_unterminated() {
        assert!(split_args(r#"run -e "oops"#).is_err());
        assert!(split_args("run 'oops").is_err());
    }

    #[test]
    fn single_path_parsing() {
        assert_eq!(required_path("My Projects", "x").unwrap(), "My Projects");
        assert_eq!(
            required_path(r#""My Projects""#, "x").unwrap(),
            "My Projects"
        );
        assert_eq!(
            required_path("Glenn's notes.txt", "x").unwrap(),
            "Glenn's notes.txt"
        );
        assert!(required_path(r#""a" "b""#, "x").is_none());
        assert!(required_path("", "x").is_none());
    }

    #[test]
    fn path_and_flags_parsing() {
        let known = &["/y", "-y"];
        let pf = |r: &str| path_with_flags(r, known, "x");
        assert_eq!(pf("/Y a.txt"), Some((s(&["/y"]), "a.txt".to_string())));
        assert_eq!(pf("a.txt -y"), Some((s(&["-y"]), "a.txt".to_string())));
        assert_eq!(
            pf(r#"/Y "my file.txt""#),
            Some((s(&["/y"]), "my file.txt".to_string()))
        );
        // Unquoted names with spaces or an apostrophe, with and without a flag
        assert_eq!(pf("my file.txt"), Some((vec![], "my file.txt".to_string())));
        assert_eq!(
            pf("/Y my file.txt"),
            Some((s(&["/y"]), "my file.txt".to_string()))
        );
        assert_eq!(
            pf("/Y Glenn's.txt"),
            Some((s(&["/y"]), "Glenn's.txt".to_string()))
        );
        assert_eq!(pf("/Y"), None); // flag but no path
        assert_eq!(pf(r#""unterminated"#), None);
    }

    #[test]
    fn drive_letters() {
        assert_eq!(drive_spec("D:"), Some('D'));
        assert_eq!(drive_spec("d:"), Some('D'));
        for not_drive in ["D", "D:\\", "DD:", "1:", ":", "ps", "é:"] {
            assert_eq!(drive_spec(not_drive), None, "{not_drive}");
        }
        assert_eq!(drive_of(Path::new(r"C:\Users\Glenn")), Some('C'));
        assert_eq!(drive_of(Path::new(r"\\?\d:\x")), Some('D'));
        assert_eq!(drive_of(Path::new("/home/glenn")), None);
        assert_eq!(drive_of(Path::new(r"\\server\share")), None);
    }

    #[test]
    fn wildcards() {
        assert!(wildcard_match("*.log", "app.log", false));
        assert!(wildcard_match("*.log", ".log", false));
        assert!(!wildcard_match("*.log", "app.log.txt", false));
        assert!(wildcard_match("x?.txt", "x1.txt", false));
        assert!(!wildcard_match("x?.txt", "x10.txt", false));
        assert!(wildcard_match("*", "anything", false));
        assert!(wildcard_match("a*b*c", "aXXbYYc", false));
        assert!(!wildcard_match("a*b*c", "aXXbYY", false));
        assert!(wildcard_match("*.*", "a.b", false));
        assert!(!wildcard_match("*.LOG", "app.log", false));
        assert!(wildcard_match("*.LOG", "app.log", true));
        assert!(wildcard_match("résumé-*.txt", "résumé-2026.txt", false));
    }

    #[test]
    fn do_cd_detection() {
        for line in [
            "cd",
            "cd ..",
            "CD C:\\temp",
            "cd..",
            "cd\\",
            "chdir x",
            "pushd x",
            "popd",
        ] {
            assert!(changes_directory(line), "{line}");
        }
        for line in [
            "dir",
            "cd sub && make",
            "cd x; ls",
            "echo cd",
            "cdrom",
            "type cd.txt",
        ] {
            assert!(!changes_directory(line), "{line}");
        }
    }

    // ── File-operation tests, each in its own temporary folder ──

    /// A fresh, empty temporary folder for one test, removed afterwards.
    struct TempDir(PathBuf);

    impl TempDir {
        fn new(name: &str) -> Self {
            let p = env::temp_dir().join(format!("docksh-{}-{}", name, std::process::id()));
            let _ = fs::remove_dir_all(&p);
            fs::create_dir_all(&p).unwrap();
            TempDir(p)
        }
        fn path(&self, rel: &str) -> PathBuf {
            self.0.join(rel)
        }
        /// The path in double quotes, ready to put on a command line.
        fn q(&self, rel: &str) -> String {
            format!("\"{}\"", self.path(rel).display())
        }
        fn write(&self, rel: &str, text: &str) {
            fs::write(self.path(rel), text).unwrap();
        }
        fn read(&self, rel: &str) -> String {
            fs::read_to_string(self.path(rel)).unwrap()
        }
        fn exists(&self, rel: &str) -> bool {
            fs::symlink_metadata(self.path(rel)).is_ok()
        }
    }

    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn copy_file_and_into_folder() {
        let t = TempDir::new("copy-basic");
        t.write("a.txt", "hello");
        handle_copy(&format!("{} {}", t.q("a.txt"), t.q("b.txt")));
        assert_eq!(t.read("b.txt"), "hello");

        fs::create_dir(t.path("sub")).unwrap();
        handle_copy(&format!("{} {}", t.q("a.txt"), t.q("sub")));
        assert_eq!(t.read("sub/a.txt"), "hello");
    }

    #[test]
    fn copy_never_empties_the_source() {
        let t = TempDir::new("copy-same");
        t.write("a.txt", "keep me");
        fs::hard_link(t.path("a.txt"), t.path("hard.txt")).unwrap();
        handle_copy(&format!("{} {}", t.q("a.txt"), t.q("a.txt")));
        handle_copy(&format!("/Y {} {}", t.q("a.txt"), t.q("hard.txt")));
        assert_eq!(t.read("a.txt"), "keep me");
    }

    #[test]
    fn copy_overwrites_only_with_y() {
        let t = TempDir::new("copy-overwrite");
        t.write("a.txt", "new");
        t.write("b.txt", "old");
        handle_copy(&format!("/Y {} {}", t.q("a.txt"), t.q("b.txt")));
        assert_eq!(t.read("b.txt"), "new");
    }

    #[test]
    fn copy_to_trailing_separator_creates_folder() {
        let t = TempDir::new("copy-trailing");
        t.write("a.txt", "hello");
        // On Windows this is "...\newdir\" — also exercising the backslash-quote rule.
        let dst = format!(
            "\"{}{}\"",
            t.path("newdir").display(),
            std::path::MAIN_SEPARATOR
        );
        handle_copy(&format!("{} {}", t.q("a.txt"), dst));
        assert_eq!(t.read("newdir/a.txt"), "hello");
    }

    #[test]
    fn ren_rules() {
        let t = TempDir::new("ren");
        t.write("a.txt", "A");
        t.write("b.txt", "B");
        handle_ren(&format!("{} {}", t.q("a.txt"), t.q("c.txt")));
        assert!(!t.exists("a.txt"));
        assert_eq!(t.read("c.txt"), "A");

        // Refuses to replace an existing file
        handle_ren(&format!("{} {}", t.q("c.txt"), t.q("b.txt")));
        assert_eq!(t.read("b.txt"), "B");
        assert_eq!(t.read("c.txt"), "A");
    }

    #[cfg(unix)]
    #[test]
    fn ren_refuses_to_replace_a_link_to_itself() {
        let t = TempDir::new("ren-link");
        t.write("a.txt", "A");
        std::os::unix::fs::symlink(t.path("a.txt"), t.path("alink")).unwrap();
        handle_ren(&format!("{} {}", t.q("a.txt"), t.q("alink")));
        assert!(t.exists("a.txt"));
        assert!(fs::symlink_metadata(t.path("alink"))
            .unwrap()
            .file_type()
            .is_symlink());
    }

    #[test]
    fn rmdir_rules() {
        let t = TempDir::new("rmdir");
        fs::create_dir(t.path("empty")).unwrap();
        handle_rmdir(&t.q("empty"));
        assert!(!t.exists("empty"));

        fs::create_dir(t.path("full")).unwrap();
        t.write("full/x.txt", "x");
        handle_rmdir(&t.q("full")); // not empty, no -r: kept
        assert!(t.exists("full/x.txt"));
        handle_rmdir(&format!("-r /Y {}", t.q("full")));
        assert!(!t.exists("full"));
    }

    #[test]
    fn del_single_and_wildcards() {
        let t = TempDir::new("del");
        for f in [
            "a.log", "b.log", "c.txt", "x1.txt", "x2.txt", "x10.txt", "only.tmp",
        ] {
            t.write(f, "x");
        }
        fs::create_dir(t.path("dir.log")).unwrap();

        delete_one(&t.path("c.txt").to_string_lossy());
        assert!(!t.exists("c.txt"));

        handle_delete(&format!("/Y {}", t.q("*.log")));
        assert!(!t.exists("a.log") && !t.exists("b.log"));
        assert!(t.exists("dir.log"), "folders are never deleted by DEL");

        handle_delete(&format!("/Y {}", t.q("x?.txt")));
        assert!(!t.exists("x1.txt") && !t.exists("x2.txt"));
        assert!(t.exists("x10.txt"));

        // A pattern that matches one file deletes it without asking
        handle_delete(&t.q("*.tmp"));
        assert!(!t.exists("only.tmp"));

        handle_delete(&t.q("*.nothing")); // no match: just a message
    }

    #[test]
    fn new_project_files() {
        let t = TempDir::new("new");
        let proj = t.path("My Proj");
        scaffold_project(&proj).unwrap();
        for (name, _) in STARTER_FILES {
            assert!(proj.join(name).is_file(), "{name}");
        }
        assert!(t.read("My Proj/Dockerfile").contains("FROM "));
        assert!(t.read("My Proj/.dockerignore").contains(".env"));
        assert!(
            scaffold_project(&proj).is_err(),
            "existing folder is refused"
        );
    }

    #[test]
    fn flags() {
        let (f, r) = take_flags(s(&["-r", "dir", "/Y"]), &["-r", "/y"]);
        assert_eq!(f, s(&["-r", "/y"]));
        assert_eq!(r, s(&["dir"]));
    }

    #[test]
    fn versions() {
        assert_eq!(parse_version("29.5.2"), Some((29, 5, 2)));
        assert_eq!(parse_version("29.5"), Some((29, 5, 0)));
        assert_eq!(parse_version("30.0.0-rc.1"), Some((30, 0, 0)));
        assert_eq!(parse_version("garbage"), None);
        assert!(parse_version("29.4.9").unwrap() < MIN_DOCKER_VERSION);
        assert!(parse_version("29.10.0").unwrap() > MIN_DOCKER_VERSION);
    }

    #[test]
    fn edit_arguments() {
        assert_eq!(edit_args("").unwrap(), Vec::<String>::new());
        assert_eq!(edit_args("Dockerfile").unwrap(), s(&["Dockerfile"]));
        assert_eq!(
            edit_args(r#"web:/etc/nginx/nginx.conf --reload "nginx -s reload""#).unwrap(),
            s(&["web:/etc/nginx/nginx.conf", "--reload", "nginx -s reload"])
        );
        assert_eq!(edit_args(r#""my file.txt""#).unwrap(), s(&["my file.txt"]));
        assert_eq!(edit_args("Glenn's.txt").unwrap(), s(&["Glenn's.txt"]));
        assert!(edit_args(r#""unterminated"#).is_err());
        assert_eq!(EDITOR_EXE.trim_end_matches(".exe"), "dedit");
    }
}
