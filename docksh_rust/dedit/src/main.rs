//! dedit — a Docker-aware text editor (companion to Docker Shell).

mod buildlog;
mod compose;
mod diag;
mod docker;
mod dockerfile;
mod editor;
mod envfile;
mod highlight;
mod kind;
mod textio;

use crossterm::event::{DisableBracketedPaste, DisableMouseCapture, EnableBracketedPaste, EnableMouseCapture};
use crossterm::terminal::{self, EnterAlternateScreen, LeaveAlternateScreen};
use crossterm::{cursor, execute};
use editor::{ContainerTarget, Editor};
use kind::FileKind;
use std::io::{self, Write};
use std::path::PathBuf;
use std::process::ExitCode;

const USAGE: &str = "\
dedit — Docker-aware editor (companion to Docker Shell)

USAGE:
    dedit [OPTIONS] [FILE | CONTAINER:/path/in/container]

With no FILE, opens the first of Dockerfile, compose.yaml, compose.yml,
docker-compose.yaml, docker-compose.yml in the current folder (or a new Dockerfile).

OPTIONS:
    --lint            Print problems and exit (exit code 1 if there are errors)
    --kind <KIND>     Force the file type: dockerfile | compose | env | dockerignore | shell | yaml | plain
    --line <N>        Start at line N  (also FILE:N for local files)
    --reload <CMD>    Container files: run CMD inside the container after each save
                      e.g. --reload \"nginx -s reload\"
    --no-mouse        Don't capture the mouse (keeps the terminal's own selection)
    -h, --help        Show this help
    -V, --version     Show the version

Inside the editor press F1 for keys.";

struct Args {
    target: Option<String>,
    lint: bool,
    kind: Option<FileKind>,
    line: Option<usize>,
    reload: Option<String>,
    mouse: bool,
}

fn parse_args() -> Result<Args, String> {
    let mut a = Args { target: None, lint: false, kind: None, line: None, reload: None, mouse: true };
    let mut it = std::env::args().skip(1);
    while let Some(arg) = it.next() {
        match arg.as_str() {
            "-h" | "--help" | "/?" => {
                println!("{USAGE}");
                std::process::exit(0);
            }
            "-V" | "--version" => {
                println!("dedit {}", env!("CARGO_PKG_VERSION"));
                std::process::exit(0);
            }
            "--lint" => a.lint = true,
            "--no-mouse" => a.mouse = false,
            "--kind" => {
                let v = it.next().ok_or("--kind needs a value")?;
                a.kind = Some(FileKind::from_flag(&v).ok_or_else(|| format!("unknown kind `{v}`"))?);
            }
            "--line" => {
                let v = it.next().ok_or("--line needs a value")?;
                a.line = Some(v.parse().map_err(|_| format!("bad line number `{v}`"))?);
            }
            "--reload" => a.reload = Some(it.next().ok_or("--reload needs a command")?),
            s if s.starts_with("--") => return Err(format!("unknown option `{s}`")),
            _ => {
                if a.target.is_some() {
                    return Err("only one file can be opened".into());
                }
                a.target = Some(arg);
            }
        }
    }
    Ok(a)
}

/// `name:/abs/path` → container target. A single-letter prefix is a Windows drive.
fn container_spec(s: &str) -> Option<(String, String)> {
    let (c, p) = s.split_once(':')?;
    if c.len() < 2 || !p.starts_with('/') || c.contains(['/', '\\']) {
        return None;
    }
    Some((c.to_string(), p.to_string()))
}

fn default_file() -> String {
    for f in ["Dockerfile", "compose.yaml", "compose.yml", "docker-compose.yaml", "docker-compose.yml"] {
        if std::path::Path::new(f).exists() {
            return f.to_string();
        }
    }
    "Dockerfile".to_string()
}

fn main() -> ExitCode {
    let args = match parse_args() {
        Ok(a) => a,
        Err(e) => {
            eprintln!("dedit: {e}\n\n{USAGE}");
            return ExitCode::from(2);
        }
    };
    let target = args.target.clone().unwrap_or_else(default_file);
    let mut line = args.line;

    // Load the file (from disk or from a container).
    let mut encoding = textio::Encoding::Utf8;
    let mut note: Option<String> = None;
    let (path, display, text, container) = if let Some((cname, cpath)) = container_spec(&target) {
        let base = cpath.rsplit('/').next().unwrap_or("file").to_string();
        let temp = std::env::temp_dir().join(format!("dedit-{}-{}", std::process::id(), base));
        // A symlink (e.g. nginx sites-enabled/*) is edited through to its target,
        // and saves go to the target so the link itself is left alone.
        let real = docker::resolve_path(&cname, &cpath).unwrap_or_else(|| cpath.clone());
        if real != cpath {
            note = Some(format!("{cpath} is a link — editing {real}"));
        }
        let text = match docker::cp_follow(&format!("{cname}:{real}"), &temp.to_string_lossy()) {
            Ok(()) => match std::fs::read(&temp) {
                Ok(b) => {
                    let (t, enc) = textio::decode(&b);
                    encoding = enc;
                    Some(t)
                }
                Err(e) => {
                    eprintln!("dedit: {e}");
                    return ExitCode::from(1);
                }
            },
            Err(e) if e.contains("Could not find the file") || e.contains("No such file") => None,
            Err(e) => {
                eprintln!("dedit: {e}");
                return ExitCode::from(1);
            }
        };
        if text.is_some() && std::fs::metadata(&temp).map(|m| m.is_dir()).unwrap_or(false) {
            eprintln!("dedit: {cpath} is a directory");
            return ExitCode::from(1);
        }
        let ct = ContainerTarget { container: cname, path: real, reload: args.reload.clone(), temp: temp.clone() };
        (Some(temp), base, text, Some(ct))
    } else {
        // FILE:N
        let mut t = target.clone();
        if let Some((f, n)) = target.rsplit_once(':') {
            if let Ok(n) = n.parse::<usize>() {
                if f.len() > 1 {
                    t = f.to_string();
                    line = line.or(Some(n));
                }
            }
        }
        let p = PathBuf::from(&t);
        if p.is_dir() {
            eprintln!("dedit: {t} is a directory");
            return ExitCode::from(1);
        }
        let text = match std::fs::read(&p) {
            Ok(b) => {
                let (t, enc) = textio::decode(&b);
                encoding = enc;
                Some(t)
            }
            Err(e) if e.kind() == io::ErrorKind::NotFound => None,
            Err(e) => {
                eprintln!("dedit: {t}: {e}");
                return ExitCode::from(1);
            }
        };
        (Some(p), t, text, None)
    };

    if args.lint {
        let Some(text) = text else {
            eprintln!("dedit: {target}: not found");
            return ExitCode::from(1);
        };
        let lines: Vec<String> = text.lines().map(String::from).collect();
        let k = args.kind.unwrap_or_else(|| kind::sniff(&display, &lines));
        let lint_path = if container.is_some() { None } else { path.as_deref() };
        let diags = match k {
            FileKind::Dockerfile => dockerfile::lint(&lines, lint_path),
            FileKind::Compose => compose::lint(&lines, lint_path),
            FileKind::Env => envfile::lint(&lines),
            _ => Vec::new(),
        };
        if let Some(c) = &container {
            let _ = std::fs::remove_file(&c.temp);
        }
        for d in &diags {
            println!("{}:{}: {}: [{}] {}", target, d.line + 1, d.severity.label(), d.code, d.message);
        }
        let errors = diags.iter().filter(|d| d.severity == diag::Severity::Error).count();
        eprintln!("{} ({}): {} problem(s), {} error(s)", target, k.name(), diags.len(), errors);
        return if errors > 0 { ExitCode::from(1) } else { ExitCode::SUCCESS };
    }

    let temp = container.as_ref().map(|c| c.temp.clone());
    let mut ed = Editor::new(path, display, text, args.kind, container, encoding);
    if let Some(n) = line {
        ed.goto_line(n);
    }
    if let Some(n) = note {
        ed.set_message(n);
    } else if encoding == textio::Encoding::Windows1252 {
        ed.set_message("Not UTF-8 — opened as Windows-1252, and will be saved the same way".into());
    }

    // Terminal setup, restored even on panic.
    let mouse = args.mouse;
    let restore = move || {
        let mut out = io::stdout();
        if mouse {
            let _ = execute!(out, DisableMouseCapture);
        }
        let _ = execute!(out, DisableBracketedPaste, LeaveAlternateScreen, cursor::Show);
        let _ = terminal::disable_raw_mode();
        let _ = out.flush();
    };
    let default_hook = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        restore();
        default_hook(info);
    }));

    let setup = (|| -> io::Result<()> {
        terminal::enable_raw_mode()?;
        let mut out = io::stdout();
        execute!(out, EnterAlternateScreen)?;
        let _ = execute!(out, EnableBracketedPaste);
        if mouse {
            execute!(out, EnableMouseCapture)?;
        }
        Ok(())
    })();
    let result = setup.and_then(|_| ed.run());
    restore();
    if let Some(t) = temp {
        let _ = std::fs::remove_file(t);
    }
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("dedit: {e}");
            ExitCode::from(1)
        }
    }
}
