//! The interactive editor.

use crate::buildlog::{self, Layer};
use crate::compose;
use crate::diag::{Diagnostic, Severity};
use crate::docker;
use crate::dockerfile::{self, LineRole, INSTRUCTIONS};
use crate::envfile;
use crate::highlight::{self, Tok};
use crate::kind::FileKind;
use crate::textio::{self, Encoding};
use crossterm::cursor::{Hide, MoveTo, Show};
use crossterm::event::{self, Event, KeyCode, KeyEvent, KeyEventKind, KeyModifiers, MouseButton, MouseEventKind};
use crossterm::style::{Attribute, Color, Print, ResetColor, SetAttribute, SetBackgroundColor, SetForegroundColor};
use crossterm::terminal::{self, Clear, ClearType};
use crossterm::queue;
use std::collections::{HashMap, VecDeque};
use std::io::{self, BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::sync::mpsc;
use std::time::{Duration, Instant};
use unicode_width::{UnicodeWidthChar, UnicodeWidthStr};

const TAB: usize = 4;

/// Undo history limits: at most this many steps, and at most this many bytes
/// of saved text (each step keeps a copy of the file).
const UNDO_STEPS: usize = 500;
const UNDO_BYTES: usize = 64 * 1024 * 1024;

pub struct ContainerTarget {
    pub container: String,
    pub path: String,
    pub reload: Option<String>,
    pub temp: PathBuf,
}

#[derive(Clone)]
struct Snapshot {
    lines: Vec<String>,
    cy: usize,
    cx: usize,
    bytes: usize,
}

impl Snapshot {
    fn of(lines: &[String], cy: usize, cx: usize) -> Self {
        let bytes = lines.iter().map(|l| l.len() + 24).sum();
        Snapshot { lines: lines.to_vec(), cy, cx, bytes }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum EditKind {
    Insert,
    Delete,
    Other,
}

pub struct Editor {
    lines: Vec<String>,
    cy: usize,
    cx: usize,
    want_col: usize,
    top: usize,
    left: usize,
    anchor: Option<(usize, usize)>,

    pub path: Option<PathBuf>,
    display_name: String,
    kind: FileKind,
    container: Option<ContainerTarget>,
    dirty: bool,
    crlf: bool,
    final_newline: bool,

    encoding: Encoding,
    undo: VecDeque<Snapshot>,
    undo_bytes: usize,
    redo: Vec<Snapshot>,
    last_kind: EditKind,
    last_edit_at: (usize, usize),
    last_edit_time: Instant,

    diags: Vec<Diagnostic>,
    build_diags: Vec<Diagnostic>,
    layers: HashMap<usize, Layer>,
    show_layers: bool,
    roles: Vec<LineRole>,
    escape: char,
    env: HashMap<String, String>,
    version: u64,
    lint_version: u64,
    last_change: Instant,
    line_count_at_build: usize,

    message: String,
    find: String,
    clipboard: String,
    cache: HashMap<&'static str, (Instant, Vec<String>)>,
    w: u16,
    h: u16,
    quit: bool,
}

// ---------------------------------------------------------------------------
// String helpers (cursor columns are char indices)

fn clen(s: &str) -> usize {
    s.chars().count()
}
fn bidx(s: &str, ci: usize) -> usize {
    s.char_indices().nth(ci).map(|(b, _)| b).unwrap_or(s.len())
}
/// C0 control characters and DEL, shown as `^X` (two cells).
fn is_c0(ch: char) -> bool {
    (ch < ' ' && ch != '\t') || ch == '\u{7f}'
}
/// C1 control characters (U+0080..U+009F), shown as `·`.
fn is_c1(ch: char) -> bool {
    ('\u{80}'..='\u{9f}').contains(&ch)
}
/// Screen cells a character takes when it starts at display column `col`:
/// tabs to the next stop, `^X` for control characters, 2 for wide (CJK,
/// emoji) characters, 0 for combining marks.
fn cell_width(ch: char, col: usize) -> usize {
    if ch == '\t' {
        TAB - col % TAB
    } else if is_c0(ch) {
        2
    } else if is_c1(ch) {
        1
    } else {
        ch.width().unwrap_or(1)
    }
}
fn disp_col(s: &str, ci: usize) -> usize {
    let mut c = 0;
    for (i, ch) in s.chars().enumerate() {
        if i >= ci {
            break;
        }
        c += cell_width(ch, c);
    }
    c
}
fn col_from_disp(s: &str, want: usize) -> usize {
    let mut c = 0;
    for (i, ch) in s.chars().enumerate() {
        let w = cell_width(ch, c);
        if w > 0 && c + w > want {
            return i;
        }
        c += w;
    }
    clen(s)
}

/// Make text from outside (build output, messages, file names) safe to
/// print: ANSI escape sequences are dropped and other control characters
/// shown as `^X`, so nothing can move the cursor or recolour the screen.
fn printable(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    let mut it = s.chars().peekable();
    while let Some(ch) = it.next() {
        if ch == '\u{1b}' && it.peek() == Some(&'[') {
            it.next();
            // CSI: parameters, then one final byte in @..~
            for c in it.by_ref() {
                if ('@'..='~').contains(&c) {
                    break;
                }
            }
        } else if ch == '\t' {
            out.push_str("    ");
        } else if is_c0(ch) {
            out.push('^');
            out.push(((ch as u8) ^ 0x40) as char);
        } else if is_c1(ch) {
            out.push('·');
        } else {
            out.push(ch);
        }
    }
    out
}

/// The longest start of `s` that fits in `w` screen cells.
fn fit(s: &str, w: usize) -> String {
    let mut used = 0;
    let mut out = String::new();
    for ch in s.chars() {
        let cw = ch.width().unwrap_or(1);
        if used + cw > w {
            break;
        }
        used += cw;
        out.push(ch);
    }
    out
}

/// Case-insensitive comparison of one character, without changing how many
/// characters there are (so match positions stay those of the real text).
fn eq_ci(a: char, b: char) -> bool {
    a == b || a.to_lowercase().eq(b.to_lowercase())
}
/// Does `needle` match `hay` at char index `i`, ignoring case?
fn matches_at(hay: &[char], i: usize, needle: &[char]) -> bool {
    i + needle.len() <= hay.len() && hay[i..i + needle.len()].iter().zip(needle).all(|(a, b)| eq_ci(*a, *b))
}
fn is_word(ch: char) -> bool {
    ch.is_alphanumeric() || ch == '_'
}
fn is_ref_char(ch: char) -> bool {
    ch.is_alphanumeric() || matches!(ch, '_' | '-' | '.' | '/' | ':' | '@')
}
fn leading_ws(s: &str) -> String {
    s.chars().take_while(|c| *c == ' ' || *c == '\t').collect()
}

fn tok_color(t: Tok) -> Color {
    match t {
        Tok::Normal => Color::Reset,
        Tok::Keyword => Color::Cyan,
        Tok::Comment => Color::DarkGrey,
        Tok::Str => Color::Green,
        Tok::Var => Color::Magenta,
        Tok::Flag => Color::Yellow,
        Tok::Number => Color::DarkYellow,
        Tok::Key => Color::Blue,
        Tok::Op => Color::DarkYellow,
        Tok::Punct => Color::Grey,
        Tok::Directive => Color::DarkMagenta,
        Tok::Heredoc => Color::DarkGreen,
        Tok::Bad => Color::Red,
    }
}
fn sev_color(s: Severity) -> Color {
    match s {
        Severity::Error => Color::Red,
        Severity::Warning => Color::Yellow,
        Severity::Info => Color::DarkCyan,
    }
}

#[cfg(windows)]
fn os_clip_get() -> Option<String> {
    clipboard_win::get_clipboard_string().ok()
}
#[cfg(windows)]
fn os_clip_set(s: &str) {
    let _ = clipboard_win::set_clipboard_string(s);
}
#[cfg(not(windows))]
fn os_clip_get() -> Option<String> {
    None
}
#[cfg(not(windows))]
fn os_clip_set(_: &str) {}

const HELP: &[&str] = &[
    "dedit — Docker-aware editor",
    "",
    "FILE        Ctrl+S save    Ctrl+Q / F10 quit    Ctrl+O save as",
    "EDIT        Ctrl+Z undo    Ctrl+Y redo          Ctrl+A select all",
    "            Ctrl+C copy    Ctrl+X cut           Ctrl+V paste (line if no selection)",
    "            Ctrl+D duplicate line   Ctrl+K delete line   Alt+Up/Down move line",
    "            Ctrl+/ toggle # comment   Tab / Shift+Tab indent",
    "SEARCH      Ctrl+F find    F3 / Shift+F3 next/prev    Ctrl+R replace all",
    "            Ctrl+G go to line",
    "",
    "DOCKER      Ctrl+Space (or Ctrl+N)  complete: instructions, flags, local images,",
    "                         stage names, services, networks, volumes, ${VARS}",
    "            Ctrl+P   pin the image on this line to its sha256 digest",
    "            F7       image info (size, platform, created, digest)",
    "            F5       Dockerfile: docker build (errors jump to the line)",
    "                     Compose: docker compose config (validate)",
    "            Shift+F5 build a specific --target stage",
    "            F6       toggle the layer gutter (size / Cached / Built per line)",
    "PROBLEMS    F2 list    F4 / Shift+F4 next/prev    (lint runs as you type)",
    "",
    "Gutter marks:  E error   W warning   i suggestion",
    "Status line shows the problem on the current line, or what ${VAR} resolves to.",
    "",
    "Containers:  dedit web:/etc/nginx/nginx.conf --reload \"nginx -s reload\"",
    "             copies the file out, and back in on every save.",
    "",
    "Press any key to close.",
];

impl Editor {
    pub fn new(path: Option<PathBuf>, display_name: String, text: Option<String>, kind: Option<FileKind>, container: Option<ContainerTarget>, encoding: Encoding) -> Self {
        let (lines, crlf, final_newline) = match &text {
            Some(t) => {
                let crlf = t.contains("\r\n");
                let final_newline = t.ends_with('\n') || t.is_empty();
                let mut v: Vec<String> = t.split('\n').map(|l| l.strip_suffix('\r').unwrap_or(l).to_string()).collect();
                if final_newline && v.len() > 1 {
                    v.pop();
                }
                (v, crlf, final_newline)
            }
            None => (vec![String::new()], cfg!(windows), true),
        };
        let kind = kind.unwrap_or_else(|| crate::kind::sniff(&display_name, &lines));
        let (w, h) = terminal::size().unwrap_or((100, 30));
        let msg = if text.is_none() { format!("New file — {}", kind.name()) } else { String::from("F1 for help") };
        let n = lines.len();
        let mut e = Editor {
            lines,
            cy: 0,
            cx: 0,
            want_col: 0,
            top: 0,
            left: 0,
            anchor: None,
            path,
            display_name,
            kind,
            container,
            dirty: false,
            crlf,
            final_newline,
            encoding,
            undo: VecDeque::new(),
            undo_bytes: 0,
            redo: Vec::new(),
            last_kind: EditKind::Other,
            last_edit_at: (usize::MAX, 0),
            last_edit_time: Instant::now(),
            diags: Vec::new(),
            build_diags: Vec::new(),
            layers: HashMap::new(),
            show_layers: true,
            roles: Vec::new(),
            escape: '\\',
            env: HashMap::new(),
            version: 1,
            lint_version: 0,
            last_change: Instant::now() - Duration::from_secs(5),
            line_count_at_build: n,
            message: msg,
            find: String::new(),
            clipboard: String::new(),
            cache: HashMap::new(),
            w,
            h,
            quit: false,
        };
        e.relint();
        e
    }

    pub fn set_message(&mut self, msg: String) {
        self.message = msg;
    }

    pub fn goto_line(&mut self, line: usize) {
        self.cy = line.saturating_sub(1).min(self.lines.len() - 1);
        self.cx = 0;
        self.top = self.cy.saturating_sub(5);
    }

    // -----------------------------------------------------------------------
    // Main loop

    pub fn run(&mut self) -> io::Result<()> {
        let mut out = io::stdout();
        let mut redraw = true;
        while !self.quit {
            if self.version != self.lint_version && self.last_change.elapsed() > Duration::from_millis(250) {
                self.relint();
                redraw = true;
            }
            // Draw only when something changed, not on every idle tick.
            if redraw {
                self.scroll();
                self.render(&mut out, true)?;
                redraw = false;
            }
            if !event::poll(Duration::from_millis(250))? {
                continue;
            }
            // Handle everything already queued (a paste typed into the
            // terminal arrives as one key event per character) before
            // drawing again, but redraw at least every 50 ms.
            let batch_end = Instant::now() + Duration::from_millis(50);
            loop {
                self.handle_event(event::read()?)?;
                if self.quit || Instant::now() >= batch_end || !event::poll(Duration::ZERO)? {
                    break;
                }
            }
            redraw = true;
        }
        Ok(())
    }

    fn handle_event(&mut self, ev: Event) -> io::Result<()> {
        match ev {
            Event::Key(k) if k.kind != KeyEventKind::Release => self.on_key(k)?,
            Event::Paste(s) => {
                self.checkpoint(EditKind::Other);
                self.insert_text(&s);
            }
            Event::Resize(w, h) => {
                self.w = w;
                self.h = h;
            }
            Event::Mouse(m) => self.on_mouse(m),
            _ => {}
        }
        Ok(())
    }

    fn text_rows(&self) -> usize {
        (self.h as usize).saturating_sub(3).max(1)
    }
    fn gutter_width(&self) -> usize {
        let digits = self.lines.len().to_string().len().max(3);
        digits + 2 + if self.layer_col() { 12 } else { 0 } + 1
    }
    fn layer_col(&self) -> bool {
        self.show_layers && !self.layers.is_empty()
    }
    fn text_width(&self) -> usize {
        (self.w as usize).saturating_sub(self.gutter_width()).max(1)
    }

    fn scroll(&mut self) {
        let rows = self.text_rows();
        if self.cy < self.top {
            self.top = self.cy;
        }
        if self.cy >= self.top + rows {
            self.top = self.cy + 1 - rows;
        }
        let dc = disp_col(&self.lines[self.cy], self.cx);
        let tw = self.text_width();
        if dc < self.left {
            self.left = dc;
        }
        if dc >= self.left + tw {
            self.left = dc + 1 - tw;
        }
    }

    // -----------------------------------------------------------------------
    // Lint

    fn relint(&mut self) {
        self.lint_version = self.version;
        let lint_path = if self.container.is_some() { None } else { self.path.as_deref() };
        self.roles.clear();
        self.diags = match self.kind {
            FileKind::Dockerfile => {
                let p = dockerfile::parse(&self.lines);
                self.roles = p.roles;
                self.escape = p.escape;
                dockerfile::lint(&self.lines, lint_path)
            }
            FileKind::Compose => {
                self.env = compose::load_env(lint_path);
                compose::lint(&self.lines, lint_path)
            }
            FileKind::Env => envfile::lint(&self.lines),
            _ => Vec::new(),
        };
    }

    fn all_diags(&self) -> Vec<Diagnostic> {
        let mut v = self.diags.clone();
        v.extend(self.build_diags.iter().cloned());
        crate::diag::sort(&mut v);
        v
    }

    fn line_severity(&self) -> HashMap<usize, Severity> {
        let mut m: HashMap<usize, Severity> = HashMap::new();
        for d in self.diags.iter().chain(self.build_diags.iter()) {
            let e = m.entry(d.line).or_insert(d.severity);
            if d.severity > *e {
                *e = d.severity;
            }
        }
        m
    }

    // -----------------------------------------------------------------------
    // Rendering

    fn render(&mut self, out: &mut impl Write, show_cursor: bool) -> io::Result<()> {
        queue!(out, Hide)?;
        let w = self.w as usize;
        let rows = self.text_rows();
        let gw = self.gutter_width();
        let tw = self.text_width();
        let sev = self.line_severity();
        let sel = self.sel_range();
        let digits = gw - 3 - if self.layer_col() { 12 } else { 0 };

        // Title bar
        let all = self.all_diags();
        let errs = all.iter().filter(|d| d.severity == Severity::Error).count();
        let warns = all.iter().filter(|d| d.severity == Severity::Warning).count();
        let where_ = match &self.container {
            Some(c) => format!("{}:{}", c.container, c.path),
            None => self.display_name.clone(),
        };
        let left = format!(" dedit │ {}{} │ {} ", printable(&where_), if self.dirty { " *" } else { "" }, self.kind.name());
        let right = format!(" {}E {}W │ F1 Help ", errs, warns);
        let pad = w.saturating_sub(left.width() + right.width());
        queue!(out, MoveTo(0, 0), SetBackgroundColor(Color::DarkBlue), SetForegroundColor(Color::White))?;
        let title = fit(&format!("{left}{}{right}", " ".repeat(pad)), w);
        queue!(out, Print(title), ResetColor)?;

        // Text
        for r in 0..rows {
            let ln = self.top + r;
            queue!(out, MoveTo(0, (r + 1) as u16))?;
            if ln >= self.lines.len() {
                queue!(out, SetForegroundColor(Color::DarkGrey), Print(format!("{:>width$}", "~", width = digits)), ResetColor, Clear(ClearType::UntilNewLine))?;
                continue;
            }
            // gutter
            let num_color = if ln == self.cy { Color::White } else { Color::DarkGrey };
            queue!(out, SetForegroundColor(num_color), Print(format!("{:>width$} ", ln + 1, width = digits)))?;
            match sev.get(&ln) {
                Some(s) => queue!(out, SetForegroundColor(sev_color(*s)), SetAttribute(Attribute::Bold), Print(s.mark()), SetAttribute(Attribute::Reset))?,
                None => queue!(out, Print(' '))?,
            }
            if self.layer_col() {
                let (txt, col) = match self.layers.get(&ln) {
                    Some(l) if l.failed => ("     FAILED ".to_string(), Color::Red),
                    Some(l) => {
                        let amount = l.size.clone().or_else(|| l.secs.filter(|s| *s >= 0.05).map(|s| format!("{s:.1}s"))).unwrap_or_default();
                        let flag = if l.cached { 'C' } else { 'B' };
                        (format!(" {amount:>8} {flag} "), if l.cached { Color::DarkGreen } else { Color::DarkYellow })
                    }
                    None => (" ".repeat(12), Color::Reset),
                };
                queue!(out, SetForegroundColor(col), Print(txt))?;
            }
            queue!(out, SetForegroundColor(Color::DarkGrey), Print('│'), ResetColor)?;

            let line = &self.lines[ln];
            let role = self.roles.get(ln).copied();
            let toks = highlight::line(self.kind, line, role, self.escape);
            // Expand to screen cells. A wide character fills its cell and
            // leaves an empty continuation cell; a combining mark joins the
            // cell before it; control characters show as ^X.
            let mut cells: Vec<(String, Tok, bool)> = Vec::new();
            for (ci, ch) in line.chars().enumerate() {
                let selected = sel.map(|((r1, c1), (r2, c2))| (ln > r1 || (ln == r1 && ci >= c1)) && (ln < r2 || (ln == r2 && ci < c2))).unwrap_or(false);
                let t = toks.get(ci).copied().unwrap_or(Tok::Normal);
                let w = cell_width(ch, cells.len());
                if ch == '\t' {
                    for _ in 0..w {
                        cells.push((" ".into(), t, selected));
                    }
                } else if is_c0(ch) {
                    cells.push(("^".into(), Tok::Bad, selected));
                    cells.push(((((ch as u8) ^ 0x40) as char).to_string(), Tok::Bad, selected));
                } else if is_c1(ch) {
                    cells.push(("·".into(), Tok::Bad, selected));
                } else if w == 0 {
                    match cells.last_mut() {
                        Some(last) => last.0.push(ch),
                        None => cells.push((ch.to_string(), t, selected)),
                    }
                } else {
                    cells.push((ch.to_string(), t, selected));
                    if w == 2 {
                        cells.push((String::new(), t, selected));
                    }
                }
            }
            // selection extends past end of line
            let eol_sel = sel.map(|((r1, _), (r2, _))| ln >= r1 && ln < r2).unwrap_or(false);
            let vis: Vec<&(String, Tok, bool)> = cells.iter().skip(self.left).take(tw).collect();
            let last = vis.len().saturating_sub(1);
            let mut cur: Option<(Tok, bool)> = None;
            let mut buf = String::new();
            for (i, (text, t, s)) in vis.iter().map(|c| (&c.0, c.1, c.2)).enumerate() {
                if cur != Some((t, s)) {
                    if !buf.is_empty() {
                        self.flush_run(out, &buf, cur.unwrap())?;
                        buf.clear();
                    }
                    cur = Some((t, s));
                }
                // Half of a wide character cut off by the left or right edge.
                let cut_left = i == 0 && text.is_empty();
                let cut_right = i == last && vis.len() == tw && text.width() == 2;
                if cut_left || cut_right {
                    buf.push(' ');
                } else {
                    buf.push_str(text);
                }
            }
            if !buf.is_empty() {
                self.flush_run(out, &buf, cur.unwrap())?;
            }
            if eol_sel && cells.len() >= self.left && cells.len() - self.left < tw {
                queue!(out, SetAttribute(Attribute::Reverse), Print(' '), SetAttribute(Attribute::Reset))?;
            }
            queue!(out, ResetColor, Clear(ClearType::UntilNewLine))?;
        }

        // Status bar
        let info = self.status_info();
        let enc = self.encoding.label().map(|e| format!("{e} │ ")).unwrap_or_default();
        let pos = format!(" Ln {}, Col {} │ {}{} │ {} ", self.cy + 1, disp_col(&self.lines[self.cy], self.cx) + 1, enc, if self.crlf { "CRLF" } else { "LF" }, self.kind.name());
        let avail = w.saturating_sub(pos.width());
        let info_txt = fit(&printable(&format!(" {}", info.0)), avail);
        let pad = avail.saturating_sub(info_txt.width());
        queue!(out, MoveTo(0, (rows + 1) as u16), SetBackgroundColor(Color::DarkGrey), SetForegroundColor(info.1), Print(&info_txt), Print(" ".repeat(pad)), SetForegroundColor(Color::White), Print(&pos), ResetColor)?;

        // Message line
        let msg = if self.message.is_empty() {
            "^S Save  ^Q Quit  ^F Find  ^G Line  ^Space Complete  ^P Pin  F2 Problems  F5 Build  F1 Help".to_string()
        } else {
            self.message.clone()
        };
        queue!(out, MoveTo(0, (rows + 2) as u16), SetForegroundColor(Color::Grey), Print(fit(&printable(&msg), w.saturating_sub(1))), ResetColor, Clear(ClearType::UntilNewLine))?;

        if show_cursor {
            let cx = disp_col(&self.lines[self.cy], self.cx).saturating_sub(self.left) + gw;
            queue!(out, MoveTo(cx as u16, (self.cy - self.top + 1) as u16), Show)?;
        }
        out.flush()
    }

    fn flush_run(&self, out: &mut impl Write, s: &str, (t, sel): (Tok, bool)) -> io::Result<()> {
        if sel {
            queue!(out, SetAttribute(Attribute::Reverse))?;
        }
        if t == Tok::Keyword {
            queue!(out, SetAttribute(Attribute::Bold))?;
        }
        if t == Tok::Bad {
            queue!(out, SetAttribute(Attribute::Underlined))?;
        }
        queue!(out, SetForegroundColor(tok_color(t)), Print(s), SetAttribute(Attribute::Reset), ResetColor)?;
        Ok(())
    }

    /// Text for the left of the status bar: a problem on this line, or what a
    /// variable under the cursor resolves to, or the layer info.
    fn status_info(&self) -> (String, Color) {
        let line = &self.lines[self.cy];
        if matches!(self.kind, FileKind::Compose | FileKind::Env) {
            for v in compose::scan_vars(line) {
                if self.cx >= v.start && self.cx <= v.end {
                    let env = if self.kind == FileKind::Env {
                        let lp = if self.container.is_some() { None } else { self.path.as_deref() };
                        let mut m = envfile::parse(&self.lines.join("\n"));
                        m.extend(compose::load_env(lp));
                        m
                    } else {
                        self.env.clone()
                    };
                    return (compose::describe(&v, &env), Color::White);
                }
            }
        }
        if let Some(d) = self.all_diags().into_iter().filter(|d| d.line == self.cy).max_by_key(|d| d.severity) {
            return (format!("{} [{}] {}", d.severity.label(), d.code, d.message), match d.severity {
                Severity::Error => Color::Red,
                Severity::Warning => Color::Yellow,
                Severity::Info => Color::Cyan,
            });
        }
        if let Some(l) = self.layers.get(&self.cy) {
            let mut s = String::from("layer: ");
            if let Some(sz) = &l.size {
                s.push_str(&format!("{sz}  "));
            }
            s.push_str(if l.cached { "cached" } else { "built" });
            if let Some(t) = l.secs {
                s.push_str(&format!(" in {t:.1}s"));
            }
            return (s, Color::White);
        }
        (String::new(), Color::White)
    }

    // -----------------------------------------------------------------------
    // Input

    fn on_mouse(&mut self, m: crossterm::event::MouseEvent) {
        match m.kind {
            MouseEventKind::ScrollUp => {
                self.top = self.top.saturating_sub(3);
                self.cy = self.cy.min(self.top + self.text_rows() - 1).max(self.top);
                self.clamp_cx();
            }
            MouseEventKind::ScrollDown => {
                let max_top = self.lines.len().saturating_sub(1);
                self.top = (self.top + 3).min(max_top);
                self.cy = self.cy.max(self.top).min(self.lines.len() - 1);
                self.clamp_cx();
            }
            MouseEventKind::Down(MouseButton::Left) | MouseEventKind::Drag(MouseButton::Left) => {
                if m.row == 0 || m.row as usize > self.text_rows() {
                    return;
                }
                let ln = (self.top + m.row as usize - 1).min(self.lines.len() - 1);
                let gw = self.gutter_width();
                let col = (m.column as usize).saturating_sub(gw) + self.left;
                if matches!(m.kind, MouseEventKind::Down(_)) {
                    self.anchor = None;
                } else if self.anchor.is_none() {
                    self.anchor = Some((self.cy, self.cx));
                }
                self.cy = ln;
                self.cx = col_from_disp(&self.lines[ln], col);
                self.want_col = col;
            }
            _ => {}
        }
    }

    fn on_key(&mut self, k: KeyEvent) -> io::Result<()> {
        let ctrl = k.modifiers.contains(KeyModifiers::CONTROL);
        let alt = k.modifiers.contains(KeyModifiers::ALT);
        let shift = k.modifiers.contains(KeyModifiers::SHIFT);
        let altgr = ctrl && alt;
        self.message.clear();

        match k.code {
            // ---- movement
            KeyCode::Up if alt && !ctrl => self.move_line(-1),
            KeyCode::Down if alt && !ctrl => self.move_line(1),
            KeyCode::Left | KeyCode::Right | KeyCode::Up | KeyCode::Down | KeyCode::Home | KeyCode::End | KeyCode::PageUp | KeyCode::PageDown => {
                if shift {
                    if self.anchor.is_none() {
                        self.anchor = Some((self.cy, self.cx));
                    }
                } else if let Some(((r1, c1), (r2, c2))) = self.sel_range() {
                    // collapse selection like most editors
                    match k.code {
                        KeyCode::Left => {
                            self.cy = r1;
                            self.cx = c1;
                            self.anchor = None;
                            return Ok(());
                        }
                        KeyCode::Right => {
                            self.cy = r2;
                            self.cx = c2;
                            self.anchor = None;
                            return Ok(());
                        }
                        _ => self.anchor = None,
                    }
                }
                self.motion(k.code, ctrl);
            }

            // ---- function keys
            KeyCode::F(1) => self.help()?,
            KeyCode::F(2) => self.problems()?,
            KeyCode::F(3) => self.find_next(!shift),
            KeyCode::F(4) => self.next_problem(!shift),
            KeyCode::F(5) => self.build(shift)?,
            KeyCode::F(6) => {
                self.show_layers = !self.show_layers;
                self.message = if self.layers.is_empty() {
                    "No layer info yet — press F5 to build".into()
                } else {
                    format!("Layer gutter {}", if self.show_layers { "on" } else { "off" })
                };
            }
            KeyCode::F(7) => self.image_info()?,
            KeyCode::F(10) => self.try_quit()?,
            KeyCode::Esc => self.anchor = None,

            // ---- control keys
            KeyCode::Char(c) if ctrl && !altgr => match c.to_ascii_lowercase() {
                's' => self.save()?,
                'o' => self.save_as()?,
                'q' => self.try_quit()?,
                'z' => self.undo_op(),
                'y' => self.redo_op(),
                'a' => {
                    self.anchor = Some((0, 0));
                    self.cy = self.lines.len() - 1;
                    self.cx = clen(&self.lines[self.cy]);
                }
                'c' => self.copy(false),
                'x' => self.copy(true),
                'v' => {
                    let t = os_clip_get().unwrap_or_else(|| self.clipboard.clone());
                    if !t.is_empty() {
                        self.checkpoint(EditKind::Other);
                        if self.anchor.is_none() && t.ends_with('\n') && !t[..t.len() - 1].contains('\n') {
                            // whole-line paste goes above the current line
                            self.lines.insert(self.cy, t.trim_end_matches(['\r', '\n']).to_string());
                            self.cy += 1;
                            self.changed();
                        } else {
                            self.insert_text(&t);
                        }
                    }
                }
                'f' => self.find_prompt()?,
                'r' => self.replace_prompt()?,
                'g' => self.goto_prompt()?,
                'd' => {
                    self.checkpoint(EditKind::Other);
                    let l = self.lines[self.cy].clone();
                    self.lines.insert(self.cy + 1, l);
                    self.cy += 1;
                    self.changed();
                }
                'k' => {
                    self.checkpoint(EditKind::Other);
                    if self.lines.len() > 1 {
                        self.lines.remove(self.cy);
                        self.cy = self.cy.min(self.lines.len() - 1);
                    } else {
                        self.lines[0].clear();
                    }
                    self.clamp_cx();
                    self.anchor = None;
                    self.changed();
                }
                ' ' | 'n' => self.complete()?,
                'p' => self.pin_digest()?,
                '/' | '_' | '7' => self.toggle_comment(),
                _ => {}
            },

            // ---- editing
            KeyCode::Char(c) if !ctrl || altgr => {
                self.checkpoint(EditKind::Insert);
                self.delete_selection();
                let b = bidx(&self.lines[self.cy], self.cx);
                self.lines[self.cy].insert(b, c);
                self.cx += 1;
                self.want_col = disp_col(&self.lines[self.cy], self.cx);
                self.changed();
            }
            KeyCode::Enter => {
                self.checkpoint(EditKind::Other);
                self.delete_selection();
                // Rapid input (terminal paste) → no auto-indent.
                let pasting = event::poll(Duration::ZERO).unwrap_or(false);
                let line = self.lines[self.cy].clone();
                let b = bidx(&line, self.cx);
                let (head, tail) = line.split_at(b);
                let mut indent = if pasting { String::new() } else { leading_ws(head) };
                if !pasting {
                    let ht = head.trim_end();
                    if self.kind == FileKind::Dockerfile {
                        let continues = |s: &str| s.trim_end().ends_with(self.escape) && !s.trim_start().starts_with('#');
                        if continues(ht) {
                            if indent.is_empty() {
                                indent = "    ".into();
                            }
                        } else if self.cy > 0 && continues(&self.lines[self.cy - 1]) {
                            // last line of a continued instruction → back to column 0
                            indent.clear();
                        }
                    }
                    if matches!(self.kind, FileKind::Compose | FileKind::Yaml) && ht.ends_with(':') && !ht.trim_start().starts_with('#') {
                        indent.push_str("  ");
                    }
                    if self.kind == FileKind::Shell && !ht.trim_start().starts_with('#') {
                        // indent the body after `then`, `do`, `else` and `{`
                        let last = ht.rsplit(|c: char| c.is_whitespace() || c == ';').next().unwrap_or("");
                        if matches!(last, "then" | "do" | "else" | "{") {
                            indent.push_str(self.kind.indent());
                        }
                    }
                }
                self.lines[self.cy] = head.to_string();
                let tail = if pasting { tail.to_string() } else { tail.trim_start().to_string() };
                self.lines.insert(self.cy + 1, format!("{indent}{tail}"));
                self.cy += 1;
                self.cx = clen(&indent);
                self.want_col = disp_col(&self.lines[self.cy], self.cx);
                self.changed();
            }
            KeyCode::Backspace => {
                self.checkpoint(EditKind::Delete);
                if !self.delete_selection() {
                    if self.cx > 0 {
                        // Backspace over indentation removes one indent unit.
                        let line = &self.lines[self.cy];
                        let before: String = line.chars().take(self.cx).collect();
                        let unit = self.kind.indent();
                        let n = if !before.is_empty() && before.chars().all(|c| c == ' ') && self.cx % clen(unit) == 0 { clen(unit) } else { 1 };
                        let s = bidx(line, self.cx - n);
                        let e = bidx(line, self.cx);
                        self.lines[self.cy].replace_range(s..e, "");
                        self.cx -= n;
                    } else if self.cy > 0 {
                        let l = self.lines.remove(self.cy);
                        self.cy -= 1;
                        self.cx = clen(&self.lines[self.cy]);
                        self.lines[self.cy].push_str(&l);
                    }
                }
                self.want_col = disp_col(&self.lines[self.cy], self.cx);
                self.changed();
            }
            KeyCode::Delete => {
                self.checkpoint(EditKind::Delete);
                if !self.delete_selection() {
                    if self.cx < clen(&self.lines[self.cy]) {
                        let line = &self.lines[self.cy];
                        let s = bidx(line, self.cx);
                        let e = bidx(line, self.cx + 1);
                        self.lines[self.cy].replace_range(s..e, "");
                    } else if self.cy + 1 < self.lines.len() {
                        let l = self.lines.remove(self.cy + 1);
                        self.lines[self.cy].push_str(&l);
                    }
                }
                self.changed();
            }
            KeyCode::Tab => {
                self.checkpoint(EditKind::Other);
                if let Some(((r1, _), (r2, c2))) = self.sel_range() {
                    // A selection ending at column 0 doesn't include that line.
                    let last = if c2 == 0 && r2 > r1 { r2 - 1 } else { r2 };
                    let unit = self.kind.indent();
                    for r in r1..=last {
                        self.lines[r].insert_str(0, unit);
                    }
                    // Move each selection end with its text, but leave an end
                    // at column 0 there, so whole-line selections stay whole.
                    let shift = |(r, c): (usize, usize)| if (r1..=last).contains(&r) && c > 0 { (r, c + clen(unit)) } else { (r, c) };
                    (self.cy, self.cx) = shift((self.cy, self.cx));
                    self.anchor = self.anchor.map(shift);
                } else {
                    let unit = clen(self.kind.indent());
                    let col = disp_col(&self.lines[self.cy], self.cx);
                    let n = unit - col % unit;
                    let b = bidx(&self.lines[self.cy], self.cx);
                    self.lines[self.cy].insert_str(b, &" ".repeat(n));
                    self.cx += n;
                }
                self.changed();
            }
            KeyCode::BackTab => {
                self.checkpoint(EditKind::Other);
                let (r1, last) = match self.sel_range() {
                    Some(((r1, _), (r2, c2))) => (r1, if c2 == 0 && r2 > r1 { r2 - 1 } else { r2 }),
                    None => (self.cy, self.cy),
                };
                let unit = clen(self.kind.indent());
                for r in r1..=last {
                    let n = self.lines[r].chars().take(unit).take_while(|c| *c == ' ').count();
                    let n = if n == 0 && self.lines[r].starts_with('\t') { 1 } else { n };
                    let b = bidx(&self.lines[r], n);
                    self.lines[r].replace_range(..b, "");
                    // Both selection ends move left with the text on their line.
                    if r == self.cy {
                        self.cx = self.cx.saturating_sub(n);
                    }
                    if let Some(a) = self.anchor.as_mut().filter(|a| a.0 == r) {
                        a.1 = a.1.saturating_sub(n);
                    }
                }
                self.clamp_cx();
                self.changed();
            }
            _ => {}
        }
        Ok(())
    }

    fn motion(&mut self, code: KeyCode, ctrl: bool) {
        let rows = self.text_rows();
        match code {
            KeyCode::Left if ctrl => {
                let chars: Vec<char> = self.lines[self.cy].chars().collect();
                if self.cx == 0 {
                    if self.cy > 0 {
                        self.cy -= 1;
                        self.cx = clen(&self.lines[self.cy]);
                    }
                } else {
                    let mut i = self.cx;
                    while i > 0 && !is_word(chars[i - 1]) {
                        i -= 1;
                    }
                    while i > 0 && is_word(chars[i - 1]) {
                        i -= 1;
                    }
                    self.cx = i;
                }
            }
            KeyCode::Right if ctrl => {
                let chars: Vec<char> = self.lines[self.cy].chars().collect();
                if self.cx >= chars.len() {
                    if self.cy + 1 < self.lines.len() {
                        self.cy += 1;
                        self.cx = 0;
                    }
                } else {
                    let mut i = self.cx;
                    while i < chars.len() && is_word(chars[i]) {
                        i += 1;
                    }
                    while i < chars.len() && !is_word(chars[i]) {
                        i += 1;
                    }
                    self.cx = i;
                }
            }
            KeyCode::Left => {
                if self.cx > 0 {
                    self.cx -= 1;
                } else if self.cy > 0 {
                    self.cy -= 1;
                    self.cx = clen(&self.lines[self.cy]);
                }
            }
            KeyCode::Right => {
                if self.cx < clen(&self.lines[self.cy]) {
                    self.cx += 1;
                } else if self.cy + 1 < self.lines.len() {
                    self.cy += 1;
                    self.cx = 0;
                }
            }
            KeyCode::Up if ctrl => self.top = self.top.saturating_sub(1),
            KeyCode::Down if ctrl => self.top = (self.top + 1).min(self.lines.len() - 1),
            KeyCode::Up => {
                if self.cy > 0 {
                    self.cy -= 1;
                    self.cx = col_from_disp(&self.lines[self.cy], self.want_col);
                }
                return;
            }
            KeyCode::Down => {
                if self.cy + 1 < self.lines.len() {
                    self.cy += 1;
                    self.cx = col_from_disp(&self.lines[self.cy], self.want_col);
                }
                return;
            }
            KeyCode::PageUp => {
                self.cy = self.cy.saturating_sub(rows - 1);
                self.top = self.top.saturating_sub(rows - 1);
                self.cx = col_from_disp(&self.lines[self.cy], self.want_col);
                return;
            }
            KeyCode::PageDown => {
                self.cy = (self.cy + rows - 1).min(self.lines.len() - 1);
                self.top = (self.top + rows - 1).min(self.lines.len().saturating_sub(1));
                self.cx = col_from_disp(&self.lines[self.cy], self.want_col);
                return;
            }
            KeyCode::Home if ctrl => {
                self.cy = 0;
                self.cx = 0;
            }
            KeyCode::End if ctrl => {
                self.cy = self.lines.len() - 1;
                self.cx = clen(&self.lines[self.cy]);
            }
            KeyCode::Home => {
                let ind = clen(&leading_ws(&self.lines[self.cy]));
                self.cx = if self.cx == ind { 0 } else { ind };
            }
            KeyCode::End => self.cx = clen(&self.lines[self.cy]),
            _ => {}
        }
        self.want_col = disp_col(&self.lines[self.cy], self.cx);
    }

    fn clamp_cx(&mut self) {
        self.cx = self.cx.min(clen(&self.lines[self.cy]));
    }

    // -----------------------------------------------------------------------
    // Editing primitives

    fn checkpoint(&mut self, kind: EditKind) {
        let coalesce = kind != EditKind::Other
            && kind == self.last_kind
            && self.last_edit_at == (self.cy, self.cx)
            && self.last_edit_time.elapsed() < Duration::from_secs(2)
            && self.anchor.is_none();
        if !coalesce {
            self.push_undo(Snapshot::of(&self.lines, self.cy, self.cx));
            self.redo.clear();
        }
        self.last_kind = kind;
    }

    fn changed(&mut self) {
        self.version += 1;
        self.dirty = true;
        self.last_change = Instant::now();
        self.last_edit_at = (self.cy, self.cx);
        self.last_edit_time = Instant::now();
        if self.lines.len() != self.line_count_at_build {
            // Line numbers moved; build results no longer line up.
            self.layers.clear();
            self.build_diags.clear();
            self.line_count_at_build = self.lines.len();
        }
    }

    /// Add an undo step, dropping the oldest steps beyond UNDO_STEPS or
    /// UNDO_BYTES (the newest step is always kept).
    fn push_undo(&mut self, s: Snapshot) {
        self.undo_bytes += s.bytes;
        self.undo.push_back(s);
        while self.undo.len() > 1 && (self.undo.len() > UNDO_STEPS || self.undo_bytes > UNDO_BYTES) {
            if let Some(old) = self.undo.pop_front() {
                self.undo_bytes -= old.bytes;
            }
        }
    }

    fn undo_op(&mut self) {
        if let Some(s) = self.undo.pop_back() {
            self.undo_bytes -= s.bytes;
            self.redo.push(Snapshot::of(&self.lines, self.cy, self.cx));
            self.restore(s);
            self.message = "Undo".into();
        } else {
            self.message = "Nothing to undo".into();
        }
    }
    fn redo_op(&mut self) {
        if let Some(s) = self.redo.pop() {
            self.push_undo(Snapshot::of(&self.lines, self.cy, self.cx));
            self.restore(s);
            self.message = "Redo".into();
        } else {
            self.message = "Nothing to redo".into();
        }
    }
    fn restore(&mut self, s: Snapshot) {
        self.lines = s.lines;
        self.cy = s.cy.min(self.lines.len() - 1);
        self.cx = s.cx;
        self.clamp_cx();
        self.anchor = None;
        self.last_kind = EditKind::Other;
        let keep = self.last_edit_at;
        self.changed();
        self.last_edit_at = keep;
    }

    fn sel_range(&self) -> Option<((usize, usize), (usize, usize))> {
        let a = self.anchor?;
        let b = (self.cy, self.cx);
        if a == b {
            return None;
        }
        Some(if a < b { (a, b) } else { (b, a) })
    }

    fn selected_text(&self) -> Option<String> {
        let ((r1, c1), (r2, c2)) = self.sel_range()?;
        if r1 == r2 {
            let l = &self.lines[r1];
            return Some(l[bidx(l, c1)..bidx(l, c2)].to_string());
        }
        let mut s = self.lines[r1][bidx(&self.lines[r1], c1)..].to_string();
        for r in r1 + 1..r2 {
            s.push('\n');
            s.push_str(&self.lines[r]);
        }
        s.push('\n');
        s.push_str(&self.lines[r2][..bidx(&self.lines[r2], c2)]);
        Some(s)
    }

    /// Delete the selection if any. Caller handles the undo checkpoint.
    fn delete_selection(&mut self) -> bool {
        let Some(((r1, c1), (r2, c2))) = self.sel_range() else {
            self.anchor = None;
            return false;
        };
        let head = self.lines[r1][..bidx(&self.lines[r1], c1)].to_string();
        let tail = self.lines[r2][bidx(&self.lines[r2], c2)..].to_string();
        self.lines.splice(r1..=r2, [format!("{head}{tail}")]);
        self.cy = r1;
        self.cx = c1;
        self.anchor = None;
        true
    }

    fn insert_text(&mut self, text: &str) {
        self.delete_selection();
        let text = text.replace("\r\n", "\n").replace('\r', "\n");
        let line = self.lines[self.cy].clone();
        let b = bidx(&line, self.cx);
        let (head, tail) = line.split_at(b);
        let parts: Vec<&str> = text.split('\n').collect();
        if parts.len() == 1 {
            self.lines[self.cy] = format!("{head}{text}{tail}");
            self.cx += clen(&text);
        } else {
            let mut new_lines = vec![format!("{head}{}", parts[0])];
            for p in &parts[1..parts.len() - 1] {
                new_lines.push(p.to_string());
            }
            let last = parts[parts.len() - 1];
            new_lines.push(format!("{last}{tail}"));
            let n = new_lines.len();
            self.lines.splice(self.cy..=self.cy, new_lines);
            self.cy += n - 1;
            self.cx = clen(last);
        }
        self.want_col = disp_col(&self.lines[self.cy], self.cx);
        self.changed();
    }

    fn copy(&mut self, cut: bool) {
        let (text, whole_line) = match self.selected_text() {
            Some(t) => (t, false),
            None => (format!("{}\n", self.lines[self.cy]), true),
        };
        self.clipboard = text.clone();
        let os_text = if self.crlf && cfg!(windows) { text.replace('\n', "\r\n") } else { text };
        os_clip_set(&os_text);
        if cut {
            self.checkpoint(EditKind::Other);
            if whole_line {
                if self.lines.len() > 1 {
                    self.lines.remove(self.cy);
                    self.cy = self.cy.min(self.lines.len() - 1);
                } else {
                    self.lines[0].clear();
                }
                self.clamp_cx();
            } else {
                self.delete_selection();
            }
            self.changed();
        }
        self.message = if whole_line { "Line copied".into() } else { "Copied".into() };
    }

    fn move_line(&mut self, dir: i32) {
        let target = self.cy as i64 + dir as i64;
        if target < 0 || target as usize >= self.lines.len() {
            return;
        }
        self.checkpoint(EditKind::Other);
        self.lines.swap(self.cy, target as usize);
        self.cy = target as usize;
        self.anchor = None;
        self.changed();
    }

    fn toggle_comment(&mut self) {
        self.checkpoint(EditKind::Other);
        let (r1, r2) = match self.sel_range() {
            Some(((a, _), (b, c))) => (a, if c == 0 && b > a { b - 1 } else { b }),
            None => (self.cy, self.cy),
        };
        let all_commented = (r1..=r2).filter(|&r| !self.lines[r].trim().is_empty()).all(|r| self.lines[r].trim_start().starts_with('#'));
        for r in r1..=r2 {
            let l = &self.lines[r];
            if l.trim().is_empty() {
                continue;
            }
            let ind = leading_ws(l);
            let rest = &l[ind.len()..];
            self.lines[r] = if all_commented {
                format!("{ind}{}", rest.strip_prefix("# ").or_else(|| rest.strip_prefix('#')).unwrap_or(rest))
            } else {
                format!("{ind}# {rest}")
            };
        }
        self.clamp_cx();
        self.changed();
    }

    // -----------------------------------------------------------------------
    // Prompts and overlays

    fn wait_key(&self) -> io::Result<KeyEvent> {
        loop {
            if let Event::Key(k) = event::read()? {
                if k.kind != KeyEventKind::Release {
                    return Ok(k);
                }
            }
        }
    }

    fn prompt(&mut self, label: &str, initial: &str) -> io::Result<Option<String>> {
        let mut input = initial.to_string();
        let mut out = io::stdout();
        loop {
            self.scroll();
            self.render(&mut out, false)?;
            let row = self.h.saturating_sub(1);
            queue!(out, MoveTo(0, row), SetForegroundColor(Color::Yellow), Print(label), ResetColor, Print(&input), Clear(ClearType::UntilNewLine))?;
            queue!(out, MoveTo((clen(label) + clen(&input)) as u16, row), Show)?;
            out.flush()?;
            let k = self.wait_key()?;
            match k.code {
                KeyCode::Enter => return Ok(Some(input)),
                KeyCode::Esc => {
                    self.message.clear();
                    return Ok(None);
                }
                KeyCode::Backspace => {
                    input.pop();
                }
                KeyCode::Char('u') if k.modifiers.contains(KeyModifiers::CONTROL) => input.clear(),
                KeyCode::Char('v') if k.modifiers.contains(KeyModifiers::CONTROL) => {
                    if let Some(t) = os_clip_get().or_else(|| Some(self.clipboard.clone())) {
                        input.push_str(t.lines().next().unwrap_or(""));
                    }
                }
                KeyCode::Char(c) => input.push(c),
                _ => {}
            }
        }
    }

    fn confirm(&mut self, q: &str) -> io::Result<Option<bool>> {
        let mut out = io::stdout();
        self.render(&mut out, false)?;
        let row = self.h.saturating_sub(1);
        queue!(out, MoveTo(0, row), SetForegroundColor(Color::Yellow), Print(q), Print(" (y/n) "), ResetColor, Clear(ClearType::UntilNewLine), Show)?;
        out.flush()?;
        loop {
            let k = self.wait_key()?;
            match k.code {
                KeyCode::Char('y') | KeyCode::Char('Y') => return Ok(Some(true)),
                KeyCode::Char('n') | KeyCode::Char('N') => return Ok(Some(false)),
                KeyCode::Esc => return Ok(None),
                _ => {}
            }
        }
    }

    fn draw_box(&self, out: &mut impl Write, x: u16, y: u16, w: u16, h: u16, title: &str) -> io::Result<()> {
        let w = w.max(4) as usize;
        let t: String = title.chars().take(w.saturating_sub(4)).collect();
        let top = format!("┌ {t} {}┐", "─".repeat(w.saturating_sub(clen(&t) + 4)));
        queue!(out, SetForegroundColor(Color::Cyan), MoveTo(x, y), Print(top))?;
        for r in 1..h.saturating_sub(1) {
            queue!(out, MoveTo(x, y + r), Print('│'), ResetColor, Print(" ".repeat(w - 2)), SetForegroundColor(Color::Cyan), Print('│'))?;
        }
        queue!(out, MoveTo(x, y + h - 1), Print(format!("└{}┘", "─".repeat(w - 2))), ResetColor)?;
        Ok(())
    }

    /// Filterable list. Returns the index into `items`.
    fn pick(&mut self, title: &str, items: &[String], popup: bool, initial_filter: &str) -> io::Result<Option<usize>> {
        let mut filter = initial_filter.to_string();
        let mut sel = 0usize;
        let mut scroll = 0usize;
        let mut out = io::stdout();
        loop {
            let f = filter.to_lowercase();
            let mut shown: Vec<usize> = items.iter().enumerate().filter(|(_, s)| s.to_lowercase().contains(&f)).map(|(i, _)| i).collect();
            // prefix matches first
            shown.sort_by_key(|&i| !items[i].to_lowercase().starts_with(&f));
            if popup && shown.is_empty() && !filter.is_empty() {
                return Ok(None);
            }
            sel = sel.min(shown.len().saturating_sub(1));

            let (bx, by, bw, bh) = if popup {
                let width = items.iter().map(|s| clen(s)).max().unwrap_or(10).clamp(16, 70) as u16 + 4;
                let height = (shown.len().min(10) as u16 + 2).max(3);
                let cxd = (disp_col(&self.lines[self.cy], self.cx).saturating_sub(self.left) + self.gutter_width()) as u16;
                let cy = (self.cy - self.top + 1) as u16;
                let x = cxd.min(self.w.saturating_sub(width));
                let y = if cy + 1 + height < self.h.saturating_sub(2) { cy + 1 } else { cy.saturating_sub(height) };
                (x, y, width, height)
            } else {
                let width = (self.w.saturating_sub(6)).max(20);
                let height = (self.h.saturating_sub(6)).max(5);
                (3, 2, width, height)
            };
            let visible = (bh as usize).saturating_sub(2);
            if sel < scroll {
                scroll = sel;
            }
            if sel >= scroll + visible {
                scroll = sel + 1 - visible;
            }
            self.render(&mut out, false)?;
            let head = if filter.is_empty() { title.to_string() } else { format!("{title} — {filter}") };
            self.draw_box(&mut out, bx, by, bw, bh, &head)?;
            for (row, &i) in shown.iter().skip(scroll).take(visible).enumerate() {
                let text: String = items[i].chars().take(bw as usize - 4).collect();
                let pad = (bw as usize - 4).saturating_sub(clen(&text));
                queue!(out, MoveTo(bx + 2, by + 1 + row as u16))?;
                if scroll + row == sel {
                    queue!(out, SetBackgroundColor(Color::DarkCyan), SetForegroundColor(Color::White))?;
                }
                queue!(out, Print(text), Print(" ".repeat(pad)), ResetColor)?;
            }
            if shown.is_empty() {
                queue!(out, MoveTo(bx + 2, by + 1), SetForegroundColor(Color::DarkGrey), Print("(nothing)"), ResetColor)?;
            }
            queue!(out, Hide)?;
            out.flush()?;
            let k = self.wait_key()?;
            match k.code {
                KeyCode::Esc => return Ok(None),
                KeyCode::Enter | KeyCode::Tab => return Ok(shown.get(sel).copied()),
                KeyCode::Up => sel = sel.saturating_sub(1),
                KeyCode::Down => sel = (sel + 1).min(shown.len().saturating_sub(1)),
                KeyCode::PageUp => sel = sel.saturating_sub(visible),
                KeyCode::PageDown => sel = (sel + visible).min(shown.len().saturating_sub(1)),
                KeyCode::Home => sel = 0,
                KeyCode::End => sel = shown.len().saturating_sub(1),
                KeyCode::Backspace => {
                    if filter.pop().is_none() && popup {
                        return Ok(None);
                    }
                    sel = 0;
                }
                KeyCode::Char(c) if !k.modifiers.contains(KeyModifiers::CONTROL) => {
                    filter.push(c);
                    sel = 0;
                }
                _ => {}
            }
        }
    }

    fn view_text(&mut self, title: &str, lines: &[String], start_at_end: bool) -> io::Result<()> {
        let mut out = io::stdout();
        let mut scroll = 0usize;
        let mut first = true;
        loop {
            let (bx, by, bw, bh) = (1u16, 1u16, self.w.saturating_sub(2).max(10), self.h.saturating_sub(2).max(5));
            let visible = bh as usize - 2;
            let max_scroll = lines.len().saturating_sub(visible);
            if first && start_at_end {
                scroll = max_scroll;
            }
            first = false;
            scroll = scroll.min(max_scroll);
            self.render(&mut out, false)?;
            self.draw_box(&mut out, bx, by, bw, bh, &format!("{title}  (↑↓ PgUp PgDn, Esc closes)"))?;
            for (row, l) in lines.iter().skip(scroll).take(visible).enumerate() {
                let text = fit(&printable(l), bw as usize - 4);
                let color = if l.contains("ERROR") || l.contains("error") { Color::Red } else if l.contains("CACHED") { Color::DarkGreen } else { Color::Reset };
                queue!(out, MoveTo(bx + 2, by + 1 + row as u16), SetForegroundColor(color), Print(text), ResetColor)?;
            }
            queue!(out, Hide)?;
            out.flush()?;
            let k = self.wait_key()?;
            match k.code {
                KeyCode::Up => scroll = scroll.saturating_sub(1),
                KeyCode::Down => scroll += 1,
                KeyCode::PageUp => scroll = scroll.saturating_sub(visible),
                KeyCode::PageDown => scroll += visible,
                KeyCode::Home => scroll = 0,
                KeyCode::End => scroll = max_scroll,
                _ => return Ok(()),
            }
        }
    }

    fn help(&mut self) -> io::Result<()> {
        let lines: Vec<String> = HELP.iter().map(|s| s.to_string()).collect();
        self.view_text("Help", &lines, false)
    }

    fn problems(&mut self) -> io::Result<()> {
        let all = self.all_diags();
        if all.is_empty() {
            self.message = "No problems".into();
            return Ok(());
        }
        let items: Vec<String> = all.iter().map(|d| format!("{:>5}  {}  {:<6} {}", d.line + 1, d.severity.mark(), d.code, d.message)).collect();
        if let Some(i) = self.pick(&format!("Problems ({})", all.len()), &items, false, "")? {
            self.jump(all[i].line);
        }
        Ok(())
    }

    fn jump(&mut self, line: usize) {
        self.cy = line.min(self.lines.len() - 1);
        self.cx = clen(&leading_ws(&self.lines[self.cy]));
        self.anchor = None;
        let rows = self.text_rows();
        if self.cy < self.top || self.cy >= self.top + rows {
            self.top = self.cy.saturating_sub(rows / 3);
        }
    }

    fn next_problem(&mut self, forward: bool) {
        let all = self.all_diags();
        let mut lines: Vec<usize> = all.iter().map(|d| d.line).collect();
        lines.dedup();
        if lines.is_empty() {
            self.message = "No problems".into();
            return;
        }
        let target = if forward {
            lines.iter().copied().find(|&l| l > self.cy).unwrap_or(lines[0])
        } else {
            lines.iter().rev().copied().find(|&l| l < self.cy).unwrap_or(*lines.last().unwrap())
        };
        self.jump(target);
    }

    // -----------------------------------------------------------------------
    // Search

    fn find_prompt(&mut self) -> io::Result<()> {
        let init = self.selected_text().filter(|s| !s.contains('\n')).unwrap_or_else(|| self.find.clone());
        if let Some(s) = self.prompt("Find: ", &init)? {
            if !s.is_empty() {
                self.find = s;
                self.anchor = None;
                self.find_next(true);
            }
        }
        Ok(())
    }

    fn find_next(&mut self, forward: bool) {
        if self.find.is_empty() {
            self.message = "Nothing to find — use Ctrl+F".into();
            return;
        }
        let needle: Vec<char> = self.find.chars().collect();
        let n = self.lines.len();
        let nlen = needle.len();
        // Start just after (or before) the cursor / current match.
        let (sy, sx) = match self.sel_range() {
            Some((a, b)) => if forward { b } else { a },
            None => (self.cy, self.cx),
        };
        for step in 0..=n {
            // Compare character by character (ignoring case) on the real
            // text, so positions can't drift when lower-casing changes length.
            let (row, hit) = if forward {
                let row = (sy + step) % n;
                let hay: Vec<char> = self.lines[row].chars().collect();
                let from = if step == 0 { sx.min(hay.len()) } else { 0 };
                (row, (from..hay.len()).find(|&i| matches_at(&hay, i, &needle)))
            } else {
                let row = (sy + n * 2 - step) % n;
                let hay: Vec<char> = self.lines[row].chars().collect();
                let upto = if step == 0 { sx.min(hay.len()) } else { hay.len() };
                (row, (0..=upto.saturating_sub(nlen)).rev().find(|&i| i + nlen <= upto && matches_at(&hay, i, &needle)))
            };
            if let Some(c) = hit {
                self.anchor = Some((row, c));
                self.cy = row;
                self.cx = c + nlen;
                if step == n || (step > 0 && (if forward { row < sy } else { row > sy })) {
                    self.message = "Search wrapped".into();
                }
                let rows = self.text_rows();
                if self.cy < self.top || self.cy >= self.top + rows {
                    self.top = self.cy.saturating_sub(rows / 3);
                }
                return;
            }
        }
        self.message = format!("`{}` not found", self.find);
    }

    fn replace_prompt(&mut self) -> io::Result<()> {
        let init = self.selected_text().filter(|s| !s.contains('\n')).unwrap_or_else(|| self.find.clone());
        let Some(from) = self.prompt("Replace all (ignoring case): ", &init)? else { return Ok(()) };
        if from.is_empty() {
            return Ok(());
        }
        let Some(to) = self.prompt(&format!("Replace `{from}` with: "), "")? else { return Ok(()) };
        let count = self.replace_all(&from, &to);
        self.message = if count == 0 {
            format!("`{from}` not found")
        } else {
            format!("Replaced {count} occurrence{}", if count == 1 { "" } else { "s" })
        };
        self.find = from;
        Ok(())
    }

    /// Replace every match of `from` (ignoring case, like Find) with `to`,
    /// as one undo step. Returns the number of replacements.
    fn replace_all(&mut self, from: &str, to: &str) -> usize {
        // Same matching as Find: case-insensitive, non-overlapping, left to right.
        let needle: Vec<char> = from.chars().collect();
        let mut count = 0;
        let mut replaced: Vec<Option<String>> = Vec::with_capacity(self.lines.len());
        for l in &self.lines {
            let hay: Vec<char> = l.chars().collect();
            let (mut out, mut i, mut hit) = (String::new(), 0, false);
            while i < hay.len() {
                if matches_at(&hay, i, &needle) {
                    out.push_str(to);
                    i += needle.len();
                    count += 1;
                    hit = true;
                } else {
                    out.push(hay[i]);
                    i += 1;
                }
            }
            replaced.push(hit.then_some(out));
        }
        if count == 0 {
            return 0;
        }
        self.checkpoint(EditKind::Other);
        for (l, r) in self.lines.iter_mut().zip(replaced) {
            if let Some(r) = r {
                *l = r;
            }
        }
        self.anchor = None;
        self.clamp_cx();
        self.changed();
        count
    }

    fn goto_prompt(&mut self) -> io::Result<()> {
        if let Some(s) = self.prompt("Go to line: ", "")? {
            if let Ok(n) = s.trim().parse::<usize>() {
                self.jump(n.saturating_sub(1));
            }
        }
        Ok(())
    }

    // -----------------------------------------------------------------------
    // Save / quit

    fn content(&self) -> String {
        let nl = if self.crlf { "\r\n" } else { "\n" };
        let mut s = self.lines.join(nl);
        if self.final_newline {
            s.push_str(nl);
        }
        s
    }

    fn save(&mut self) -> io::Result<()> {
        if self.path.is_none() {
            return self.save_as();
        }
        let path = self.path.clone().unwrap();
        let text = self.content();
        let bytes = match textio::encode(&text, self.encoding) {
            Ok(b) => b,
            Err(ch) => {
                // Typed a character the file's encoding (Windows-1252) can't hold.
                let q = format!("`{ch}` can't be saved as {}. Save the file as UTF-8 instead?", self.encoding.label().unwrap_or("this encoding"));
                if self.confirm(&q)? != Some(true) {
                    self.message = "Not saved".into();
                    return Ok(());
                }
                self.encoding = Encoding::Utf8;
                text.into_bytes()
            }
        };
        // The container copy is our own temp file; a real file is replaced
        // atomically so a crash can't leave it half-written.
        let written = if self.container.is_some() { std::fs::write(&path, &bytes) } else { textio::write_atomic(&path, &bytes) };
        if let Err(e) = written {
            self.message = format!("Save failed: {e}");
            return Ok(());
        }
        if let Some((cname, cpath, reload)) = self.container.as_ref().map(|c| (c.container.clone(), c.path.clone(), c.reload.clone())) {
            self.message = format!("Copying to {cname}:{cpath} …");
            self.render(&mut io::stdout(), false)?;
            let dest = format!("{cname}:{cpath}");
            if let Err(e) = docker::cp(&path.to_string_lossy(), &dest) {
                self.message = format!("docker cp failed: {e}");
                return Ok(());
            }
            self.dirty = false;
            self.message = format!("Saved to {dest}");
            if let Some(cmd) = reload {
                match docker::exec_sh(&cname, &cmd) {
                    Ok(o) => self.message = format!("Saved to {dest} · reload OK {}", o.lines().last().unwrap_or("").trim()),
                    Err(e) => self.message = format!("Saved to {dest} · reload FAILED: {}", e.lines().last().unwrap_or("")),
                }
            }
            return Ok(());
        }
        self.dirty = false;
        self.message = format!("Saved {} ({} lines)", path.display(), self.lines.len());
        Ok(())
    }

    fn save_as(&mut self) -> io::Result<()> {
        if self.container.is_some() {
            self.message = "Save as isn't available for container files".into();
            return Ok(());
        }
        let init = self.path.as_ref().map(|p| p.to_string_lossy().into_owned()).unwrap_or_default();
        let Some(name) = self.prompt("Save as: ", &init)? else { return Ok(()) };
        if name.trim().is_empty() {
            return Ok(());
        }
        let p = PathBuf::from(name.trim());
        if p.exists() && Some(&p) != self.path.as_ref() && self.confirm(&format!("{} exists. Overwrite?", p.display()))? != Some(true) {
            return Ok(());
        }
        self.display_name = p.to_string_lossy().into_owned();
        self.path = Some(p);
        let k = crate::kind::sniff(&self.display_name, &self.lines);
        if k != FileKind::Plain {
            self.kind = k;
        }
        self.version += 1;
        self.save()
    }

    fn try_quit(&mut self) -> io::Result<()> {
        if !self.dirty {
            self.quit = true;
            return Ok(());
        }
        match self.confirm("Save changes before quitting?")? {
            Some(true) => {
                self.save()?;
                if !self.dirty {
                    self.quit = true;
                }
            }
            Some(false) => self.quit = true,
            None => {}
        }
        Ok(())
    }

    // -----------------------------------------------------------------------
    // Docker features

    fn cached_list(&mut self, key: &'static str) -> Vec<String> {
        if let Some((t, v)) = self.cache.get(key) {
            if t.elapsed() < Duration::from_secs(60) {
                return v.clone();
            }
        }
        let r = match key {
            "images" => docker::images(),
            "volumes" => docker::volumes(),
            "networks" => docker::networks(),
            _ => Ok(Vec::new()),
        };
        match r {
            Ok(v) => {
                self.cache.insert(key, (Instant::now(), v.clone()));
                v
            }
            Err(e) => {
                self.message = format!("docker: {}", e.lines().next().unwrap_or(""));
                self.cache.insert(key, (Instant::now(), Vec::new()));
                Vec::new()
            }
        }
    }

    /// The image reference on the cursor line and its char range.
    fn image_on_line(&self) -> Option<(usize, usize, usize, String)> {
        let row = match self.kind {
            FileKind::Dockerfile => {
                let p = dockerfile::parse(&self.lines);
                let ins = dockerfile::instruction_at(&p, self.cy)?;
                if ins.keyword != "FROM" {
                    return None;
                }
                ins.start
            }
            FileKind::Compose => {
                let t = self.lines[self.cy].trim_start().trim_start_matches("- ");
                if !t.starts_with("image:") {
                    return None;
                }
                self.cy
            }
            _ => return None,
        };
        let line = &self.lines[row];
        let toks: Vec<&str> = if self.kind == FileKind::Dockerfile {
            line.split_whitespace().skip(1).filter(|t| !t.starts_with("--")).collect()
        } else {
            line.split_once("image:").map(|(_, v)| v.split('#').next().unwrap_or("").split_whitespace().collect()).unwrap_or_default()
        };
        let img = toks.first()?.trim_matches('"').trim_matches('\'').to_string();
        if img.is_empty() {
            return None;
        }
        let kw_end = if self.kind == FileKind::Dockerfile { line.find(char::is_whitespace).unwrap_or(0) } else { line.find("image:").map(|i| i + 6).unwrap_or(0) };
        let b = line[kw_end..].find(&img)? + kw_end;
        let s = clen(&line[..b]);
        Some((row, s, s + clen(&img), img))
    }

    fn image_info(&mut self) -> io::Result<()> {
        let Some((_, _, _, img)) = self.image_on_line() else {
            self.message = "Put the cursor on a FROM line (or a compose `image:` line)".into();
            return Ok(());
        };
        if img.contains('$') {
            self.message = format!("`{img}` contains variables — can't inspect");
            return Ok(());
        }
        self.message = format!("Inspecting {img} …");
        self.render(&mut io::stdout(), false)?;
        self.message = match docker::inspect_image(&img) {
            Ok(i) => format!(
                "{img} │ {} │ {} │ created {} │ {}",
                docker::human_size(i.size),
                i.platform,
                i.created,
                docker::digest_for(&img, &i).map(|d| d.chars().take(19).collect::<String>() + "…").unwrap_or_else(|| "no registry digest (local build)".into())
            ),
            Err(_) => format!("{img} is not pulled locally — Ctrl+P will offer to pull and pin it"),
        };
        Ok(())
    }

    fn pin_digest(&mut self) -> io::Result<()> {
        let Some((row, s, e, img)) = self.image_on_line() else {
            self.message = "Put the cursor on a FROM line (or a compose `image:` line)".into();
            return Ok(());
        };
        if img.contains('@') {
            self.message = format!("{img} is already pinned");
            return Ok(());
        }
        if img.contains('$') {
            self.message = "Image contains variables — can't pin".into();
            return Ok(());
        }
        if self.kind == FileKind::Dockerfile {
            let p = dockerfile::parse(&self.lines);
            if p.stages.iter().any(|st| st.name.as_deref() == Some(img.to_ascii_lowercase().as_str())) || img.eq_ignore_ascii_case("scratch") {
                self.message = format!("`{img}` is a build stage, not an image");
                return Ok(());
            }
        }
        self.message = format!("Inspecting {img} …");
        self.render(&mut io::stdout(), false)?;
        let info = match docker::inspect_image(&img) {
            Ok(i) => i,
            Err(_) => {
                if self.confirm(&format!("{img} isn't pulled locally. Pull it now?"))? != Some(true) {
                    self.message.clear();
                    return Ok(());
                }
                self.message = format!("Pulling {img} …");
                self.render(&mut io::stdout(), false)?;
                if let Err(e) = docker::pull(&img) {
                    self.message = format!("pull failed: {}", e.lines().last().unwrap_or(""));
                    return Ok(());
                }
                match docker::inspect_image(&img) {
                    Ok(i) => i,
                    Err(e) => {
                        self.message = e;
                        return Ok(());
                    }
                }
            }
        };
        let Some(digest) = docker::digest_for(&img, &info) else {
            self.message = format!("{img} has no registry digest (built locally?)");
            return Ok(());
        };
        self.checkpoint(EditKind::Other);
        let line = &self.lines[row];
        let (bs, be) = (bidx(line, s), bidx(line, e));
        let mut nl = line.clone();
        nl.replace_range(bs..be, &format!("{img}@{digest}"));
        self.lines[row] = nl;
        self.changed();
        self.message = format!("Pinned {img} → {}…", &digest.chars().take(19).collect::<String>());
        Ok(())
    }

    /// Ctrl+Space.
    fn complete(&mut self) -> io::Result<()> {
        self.anchor = None;
        let line = self.lines[self.cy].clone();
        let chars: Vec<char> = line.chars().collect();
        let mut ps = self.cx;
        while ps > 0 && is_ref_char(chars[ps - 1]) {
            ps -= 1;
        }
        // ${VAR completion
        let var_mode = ps >= 2 && chars[ps - 1] == '{' && chars[ps - 2] == '$' || ps >= 1 && chars[ps - 1] == '$';
        let prefix: String = chars[ps..self.cx].iter().collect();
        let before: String = chars[..ps].iter().collect();
        let before_trim = before.trim_start();

        let mut suffix = String::new();
        let items: Vec<String> = if var_mode && matches!(self.kind, FileKind::Compose | FileKind::Dockerfile | FileKind::Env) {
            let mut v: Vec<String> = if self.kind == FileKind::Dockerfile {
                let p = dockerfile::parse(&self.lines);
                p.instructions.iter().filter(|i| i.start < self.cy && (i.keyword == "ARG" || i.keyword == "ENV")).flat_map(|i| dockerfile::shell_words(&i.args).into_iter().map(|t| t.split('=').next().unwrap_or("").to_string())).collect()
            } else {
                let lp = if self.container.is_some() { None } else { self.path.as_deref() };
                let mut keys: Vec<String> = compose::load_env(lp).keys().cloned().collect();
                // Prefer the .env keys: put them first.
                if let Some(dir) = lp.and_then(|p| p.parent()) {
                    let dir = if dir.as_os_str().is_empty() { Path::new(".") } else { dir };
                    if let Ok(t) = std::fs::read_to_string(dir.join(".env")) {
                        let mut f: Vec<String> = envfile::parse(&t).into_keys().collect();
                        f.sort();
                        keys.retain(|k| !f.contains(k));
                        keys.sort();
                        f.extend(keys);
                        keys = f;
                    }
                }
                keys
            };
            v.dedup();
            if chars.get(ps.wrapping_sub(1)) == Some(&'{') && !chars[self.cx..].contains(&'}') {
                suffix.push('}');
            }
            v
        } else {
            match self.kind {
                FileKind::Dockerfile => self.dockerfile_candidates(before_trim, &prefix, &mut suffix),
                FileKind::Compose => self.compose_candidates(&before, &prefix),
                _ => Vec::new(),
            }
        };
        let items = if items.is_empty() { self.word_candidates(&prefix) } else { items };
        if items.is_empty() {
            if self.message.is_empty() {
                self.message = "No completions".into();
            }
            return Ok(());
        }
        let pl = prefix.to_lowercase();
        let matching: Vec<&String> = items.iter().filter(|s| s.to_lowercase().starts_with(&pl)).collect();
        let choice = if matching.len() == 1 && !prefix.is_empty() {
            Some(matching[0].clone())
        } else {
            self.pick("Complete", &items, true, &prefix)?.map(|i| items[i].clone())
        };
        if let Some(c) = choice {
            self.checkpoint(EditKind::Other);
            let b1 = bidx(&line, ps);
            let b2 = bidx(&line, self.cx);
            let mut nl = line.clone();
            let ins = format!("{c}{suffix}");
            nl.replace_range(b1..b2, &ins);
            self.lines[self.cy] = nl;
            self.cx = ps + clen(&ins);
            self.want_col = disp_col(&self.lines[self.cy], self.cx);
            self.changed();
        }
        Ok(())
    }

    fn dockerfile_candidates(&mut self, before: &str, prefix: &str, suffix: &mut String) -> Vec<String> {
        let role = self.roles.get(self.cy).copied().unwrap_or(LineRole::Start);
        let p = dockerfile::parse(&self.lines);
        let stages: Vec<String> = p.stages.iter().filter(|s| s.line < self.cy).filter_map(|s| s.name.clone()).collect();
        // First word of the line → instruction.
        if before.is_empty() && matches!(role, LineRole::Start | LineRole::Blank) {
            suffix.push(' ');
            return INSTRUCTIONS.iter().filter(|i| **i != "MAINTAINER").map(|s| s.to_string()).collect();
        }
        let kw = dockerfile::instruction_at(&p, self.cy).map(|i| i.keyword.clone()).unwrap_or_else(|| before.split_whitespace().next().unwrap_or("").to_ascii_uppercase());
        if let Some(v) = prefix.strip_prefix("--from=") {
            let _ = v;
            return stages.iter().map(|s| format!("--from={s}")).collect();
        }
        if prefix.starts_with("--") || prefix == "-" {
            let flags: &[&str] = match kw.as_str() {
                "RUN" => &["--mount=type=cache,target=", "--mount=type=secret,id=", "--mount=type=bind,source=,target=", "--mount=type=ssh", "--network=none", "--network=host", "--security=insecure"],
                "COPY" => &["--from=", "--chown=", "--chmod=", "--link", "--parents", "--exclude="],
                "ADD" => &["--chown=", "--chmod=", "--checksum=sha256:", "--keep-git-dir=true", "--link", "--exclude="],
                "FROM" => &["--platform=linux/amd64", "--platform=linux/arm64", "--platform=$BUILDPLATFORM"],
                "HEALTHCHECK" => &["--interval=30s", "--timeout=5s", "--start-period=10s", "--start-interval=2s", "--retries=3"],
                _ => &[],
            };
            return flags.iter().map(|s| s.to_string()).collect();
        }
        if kw == "FROM" {
            let after: Vec<&str> = before.split_whitespace().skip(1).filter(|t| !t.starts_with("--")).collect();
            if after.is_empty() {
                let mut v = stages.clone();
                v.extend(self.cached_list("images"));
                v.push("scratch".into());
                return v;
            }
            if after.len() == 1 {
                suffix.push(' ');
                return vec!["AS".into()];
            }
        }
        if kw == "USER" && before.split_whitespace().count() == 1 {
            return vec!["nobody".into(), "1000:1000".into(), "node".into(), "www-data".into(), "nginx".into(), "app".into()];
        }
        if kw == "STOPSIGNAL" {
            return vec!["SIGTERM".into(), "SIGINT".into(), "SIGQUIT".into(), "SIGKILL".into()];
        }
        if kw == "SHELL" {
            return vec!["[\"/bin/bash\", \"-o\", \"pipefail\", \"-c\"]".into(), "[\"powershell\", \"-Command\"]".into(), "[\"cmd\", \"/S\", \"/C\"]".into()];
        }
        if kw == "HEALTHCHECK" && before.split_whitespace().count() <= 1 {
            return vec!["CMD curl -f http://localhost/ || exit 1".into(), "CMD wget -qO- http://localhost/ || exit 1".into(), "NONE".into()];
        }
        Vec::new()
    }

    fn compose_candidates(&mut self, before: &str, _prefix: &str) -> Vec<String> {
        let text = self.lines.join("\n");
        let bt = before.trim_start();
        let indent = clen(before) - clen(bt);
        // `image: <here>`
        if bt.trim_start_matches("- ").starts_with("image:") {
            return self.cached_list("images");
        }
        if bt.starts_with("restart:") {
            return vec!["unless-stopped".into(), "always".into(), "on-failure".into(), "no".into()];
        }
        if bt.starts_with("pull_policy:") {
            return vec!["always".into(), "missing".into(), "never".into(), "build".into(), "daily".into()];
        }
        if bt.starts_with("network_mode:") {
            return vec!["host".into(), "bridge".into(), "none".into()];
        }
        // Inside a list or flow under a known key?
        let parent = self.parent_key(self.cy, indent, bt);
        if bt.is_empty() || bt == "-" || bt == "- " || bt.ends_with('[') || bt.ends_with(", ") || bt.ends_with(',') || bt.contains(": [") {
            let key = if bt.contains(':') { bt.split(':').next().unwrap_or("").trim_start_matches("- ").trim().to_string() } else { parent.clone().unwrap_or_default() };
            match key.as_str() {
                "depends_on" | "links" => {
                    let me = self.current_service();
                    return compose::service_names(&text).into_iter().filter(|s| Some(s) != me.as_ref()).collect();
                }
                "networks" if indent > 0 => {
                    let mut v = compose::top_names(&text, "networks");
                    v.extend(self.cached_list("networks"));
                    v.dedup();
                    return v;
                }
                "volumes" if indent > 0 => {
                    let mut v: Vec<String> = compose::top_names(&text, "volumes").into_iter().map(|s| format!("{s}:")).collect();
                    v.extend(self.cached_list("volumes").into_iter().map(|s| format!("{s}:")));
                    v.push("./:".into());
                    v.dedup();
                    return v;
                }
                "secrets" if indent > 0 => return compose::top_names(&text, "secrets"),
                "configs" if indent > 0 => return compose::top_names(&text, "configs"),
                _ => {}
            }
        }
        // A key position.
        if !bt.contains(':') {
            if indent == 0 {
                return compose::TOP_KEYS.iter().map(|k| format!("{k}:")).collect();
            }
            if parent.as_deref().map(|p| self.is_service_header(p)).unwrap_or(false) || self.at_service_attr_level(indent) {
                return compose::SERVICE_KEYS.iter().map(|k| format!("{k}: ")).collect();
            }
            match parent.as_deref() {
                Some("build") => return ["context: ", "dockerfile: ", "target: ", "args:", "cache_from:", "platforms:", "ssh:", "secrets:", "tags:", "dockerfile_inline: |"].iter().map(|s| s.to_string()).collect(),
                Some("healthcheck") => return ["test: ", "interval: 30s", "timeout: 5s", "retries: 3", "start_period: 10s", "start_interval: 2s", "disable: true"].iter().map(|s| s.to_string()).collect(),
                Some("depends_on") => return compose::service_names(&text).into_iter().map(|s| format!("{s}:")).collect(),
                Some("logging") => return vec!["driver: ".into(), "options:".into()],
                Some("deploy") => return ["replicas: ", "resources:", "restart_policy:", "update_config:", "placement:", "labels:"].iter().map(|s| s.to_string()).collect(),
                _ => {}
            }
        }
        if bt.contains("condition:") {
            return vec!["service_started".into(), "service_healthy".into(), "service_completed_successfully".into()];
        }
        Vec::new()
    }

    /// Nearest line above with smaller indentation that is a `key:`.
    fn parent_key(&self, row: usize, indent: usize, bt: &str) -> Option<String> {
        let my_indent = if bt.starts_with('-') || bt.is_empty() { indent + 1 } else { indent };
        for r in (0..row).rev() {
            let l = &self.lines[r];
            let t = l.trim_start();
            if t.is_empty() || t.starts_with('#') {
                continue;
            }
            let ind = clen(l) - clen(t);
            if ind < my_indent && !t.starts_with('-') {
                return t.split(':').next().map(|s| s.trim().to_string());
            }
        }
        None
    }

    fn is_service_header(&self, key: &str) -> bool {
        compose::service_names(&self.lines.join("\n")).iter().any(|s| s == key)
    }

    fn at_service_attr_level(&self, indent: usize) -> bool {
        // indentation equal to the first attribute of any service
        let names = compose::service_names(&self.lines.join("\n"));
        let loc = compose::Locator::new(&self.lines);
        names.iter().any(|n| {
            loc.child("services", n)
                .and_then(|l| self.lines.iter().skip(l + 1).find(|x| !x.trim().is_empty() && !x.trim_start().starts_with('#')))
                .map(|x| clen(x) - clen(x.trim_start()) == indent)
                .unwrap_or(false)
        })
    }

    fn current_service(&self) -> Option<String> {
        let names = compose::service_names(&self.lines.join("\n"));
        let loc = compose::Locator::new(&self.lines);
        names.into_iter().filter_map(|n| loc.child("services", &n).map(|l| (l, n))).filter(|(l, _)| *l <= self.cy).max_by_key(|(l, _)| *l).map(|(_, n)| n)
    }

    fn word_candidates(&self, prefix: &str) -> Vec<String> {
        if prefix.len() < 2 {
            return Vec::new();
        }
        let mut seen = std::collections::BTreeSet::new();
        for l in &self.lines {
            for w in l.split(|c: char| !is_ref_char(c)) {
                if w.len() > prefix.len() && w.to_lowercase().starts_with(&prefix.to_lowercase()) {
                    seen.insert(w.to_string());
                }
            }
        }
        seen.into_iter().collect()
    }

    // -----------------------------------------------------------------------
    // Build

    /// Run docker with live output in a panel. Returns (success, output) or None if cancelled.
    fn run_live(&mut self, title: &str, args: Vec<String>, cwd: Option<&Path>) -> io::Result<Option<(bool, Vec<String>)>> {
        let mut child = match docker::spawn(&args, cwd) {
            Ok(c) => c,
            Err(e) => {
                self.message = e;
                return Ok(None);
            }
        };
        let (tx, rx) = mpsc::channel::<String>();
        for pipe in [child.stdout.take().map(|p| Box::new(p) as Box<dyn std::io::Read + Send>), child.stderr.take().map(|p| Box::new(p) as Box<dyn std::io::Read + Send>)].into_iter().flatten() {
            let tx = tx.clone();
            std::thread::spawn(move || {
                for l in BufReader::new(pipe).lines().map_while(Result::ok) {
                    if tx.send(l).is_err() {
                        break;
                    }
                }
            });
        }
        drop(tx);
        let mut output: Vec<String> = Vec::new();
        let mut out = io::stdout();
        let started = Instant::now();
        let mut status = None;
        loop {
            while let Ok(l) = rx.try_recv() {
                output.push(l);
            }
            if status.is_none() {
                status = child.try_wait()?;
            }
            if let Some(st) = status {
                // drain whatever is left once the pipes close
                for l in rx.try_iter() {
                    output.push(l);
                }
                if rx.recv_timeout(Duration::from_millis(50)).is_err() {
                    return Ok(Some((st.success(), output)));
                }
                continue;
            }
            let (bx, by, bw, bh) = (2u16, self.h / 3, self.w.saturating_sub(4).max(10), (self.h - self.h / 3).saturating_sub(2).max(5));
            self.render(&mut out, false)?;
            self.draw_box(&mut out, bx, by, bw, bh, &format!("{title} — {:.0}s  (Esc cancels)", started.elapsed().as_secs_f32()))?;
            let vis = bh as usize - 2;
            for (row, l) in output.iter().skip(output.len().saturating_sub(vis)).enumerate() {
                let text = fit(&printable(l), bw as usize - 4);
                let col = if l.contains("ERROR") { Color::Red } else if l.contains("CACHED") { Color::DarkGreen } else if l.contains(" DONE ") { Color::Green } else { Color::Reset };
                queue!(out, MoveTo(bx + 2, by + 1 + row as u16), SetForegroundColor(col), Print(text), ResetColor)?;
            }
            queue!(out, Hide)?;
            out.flush()?;
            if event::poll(Duration::from_millis(100))? {
                if let Event::Key(k) = event::read()? {
                    if k.code == KeyCode::Esc && k.kind != KeyEventKind::Release {
                        let _ = child.kill();
                        let _ = child.wait();
                        self.message = format!("{title} cancelled");
                        return Ok(None);
                    }
                }
            }
        }
    }

    fn build(&mut self, choose_target: bool) -> io::Result<()> {
        if self.container.is_some() {
            self.message = "Building isn't available for files edited inside a container".into();
            return Ok(());
        }
        if !matches!(self.kind, FileKind::Dockerfile | FileKind::Compose) {
            self.message = format!("Nothing to build for a {} file", self.kind.name());
            return Ok(());
        }
        if self.path.is_none() || self.dirty {
            self.save()?;
            if self.dirty || self.path.is_none() {
                return Ok(());
            }
        }
        let path = self.path.clone().unwrap();
        // `absolute`, not `canonicalize`: canonicalize turns a mapped drive
        // (Z:\proj) into \\?\UNC\server\share\proj, which docker can't use.
        let abs = std::path::absolute(&path).unwrap_or(path.clone());
        let dir = abs.parent().map(Path::to_path_buf).unwrap_or_else(|| PathBuf::from("."));
        let file_arg = strip_verbatim(&abs);
        let dir_arg = strip_verbatim(&dir);

        if self.kind == FileKind::Compose {
            let args = vec!["compose".into(), "-f".into(), file_arg, "config".into(), "--quiet".into()];
            if let Some((ok, out)) = self.run_live("docker compose config", args, Some(&dir))? {
                if ok {
                    self.message = "docker compose config: OK — the file is valid".into();
                } else {
                    self.view_text("docker compose config — FAILED", &out, true)?;
                    self.message = out.last().cloned().unwrap_or_else(|| "compose config failed".into());
                }
            }
            return Ok(());
        }

        let p = dockerfile::parse(&self.lines);
        let mut args: Vec<String> = vec!["build".into(), "--progress=plain".into(), "-f".into(), file_arg];
        if choose_target {
            let names: Vec<String> = p.stages.iter().filter_map(|s| s.name.clone()).collect();
            if names.is_empty() {
                self.message = "No named stages (FROM ... AS name) to target".into();
                return Ok(());
            }
            let Some(i) = self.pick("Build target stage", &names, false, "")? else { return Ok(()) };
            args.push("--target".into());
            args.push(names[i].clone());
        }
        let tag = format!("dedit/{}:dev", sanitize(dir.file_name().map(|s| s.to_string_lossy().into_owned()).unwrap_or_else(|| "app".into())));
        args.push("-t".into());
        args.push(tag.clone());
        args.push(dir_arg);

        let Some((ok, out)) = self.run_live(&format!("docker build → {tag}"), args, Some(&dir))? else { return Ok(()) };
        let mut report = buildlog::parse(&out, &p);
        if ok && !choose_target {
            if let Ok(h) = docker::history(&tag) {
                buildlog::attach_sizes(&p, &h, &mut report.layers);
            }
        }
        let cached = report.layers.values().filter(|l| l.cached).count();
        let built = report.layers.len() - cached;
        self.layers = report.layers;
        self.build_diags = report.errors;
        self.line_count_at_build = self.lines.len();
        self.show_layers = true;
        if ok {
            let size = docker::inspect_image(&tag).map(|i| docker::human_size(i.size)).unwrap_or_default();
            self.message = format!("Built {tag} {size} — {built} step(s) built, {cached} cached. F6 toggles the layer gutter.");
        } else {
            self.view_text("docker build — FAILED", &out, true)?;
            match self.build_diags.first() {
                Some(d) => {
                    let l = d.line;
                    self.jump(l);
                    self.message = format!("Build failed at line {} — F2 lists problems", l + 1);
                }
                None => self.message = "Build failed — see output (F5 to retry)".into(),
            }
        }
        Ok(())
    }
}

fn sanitize(s: String) -> String {
    let v: String = s.to_lowercase().chars().map(|c| if c.is_ascii_alphanumeric() || c == '-' || c == '_' || c == '.' { c } else { '-' }).collect();
    let v = v.trim_matches(|c: char| !c.is_ascii_alphanumeric()).to_string();
    if v.is_empty() { "app".into() } else { v }
}

/// Remove the Windows `\\?\` prefix, which docker doesn't accept:
/// `\\?\C:\x` → `C:\x` and `\\?\UNC\server\share\x` → `\\server\share\x`.
fn strip_verbatim(p: &Path) -> String {
    let s = p.to_string_lossy().into_owned();
    if let Some(rest) = s.strip_prefix(r"\\?\UNC\") {
        return format!(r"\\{rest}");
    }
    s.strip_prefix(r"\\?\").map(String::from).unwrap_or(s)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crossterm::event::{KeyEvent, KeyModifiers};

    fn ed(text: &str) -> Editor {
        Editor::new(None, "test.txt".into(), Some(text.into()), Some(FileKind::Plain), None, Encoding::Utf8)
    }
    fn key(e: &mut Editor, code: KeyCode, m: KeyModifiers) {
        e.on_key(KeyEvent::new(code, m)).unwrap();
    }

    #[test]
    fn tab_on_selection_ending_at_column_0() {
        let mut e = ed("a\nb\nc\n");
        key(&mut e, KeyCode::Down, KeyModifiers::SHIFT); // select line 1 only
        key(&mut e, KeyCode::Tab, KeyModifiers::NONE);
        assert_eq!(e.lines, ["    a", "b", "c"]);
        assert_eq!((e.anchor, e.cy, e.cx), (Some((0, 0)), 1, 0));
        key(&mut e, KeyCode::Tab, KeyModifiers::NONE); // still only line 1
        assert_eq!(e.lines, ["        a", "b", "c"]);
        key(&mut e, KeyCode::BackTab, KeyModifiers::SHIFT);
        assert_eq!(e.lines, ["    a", "b", "c"]);
        assert_eq!((e.anchor, e.cy, e.cx), (Some((0, 0)), 1, 0));
    }

    #[test]
    fn tab_and_backtab_move_both_selection_ends() {
        let mut e = ed("abc\ndef\n");
        key(&mut e, KeyCode::Right, KeyModifiers::NONE);
        key(&mut e, KeyCode::Down, KeyModifiers::SHIFT); // (0,1) .. (1,1)
        key(&mut e, KeyCode::Tab, KeyModifiers::NONE);
        assert_eq!(e.lines, ["    abc", "    def"]);
        assert_eq!((e.anchor, e.cy, e.cx), (Some((0, 5)), 1, 5));
        key(&mut e, KeyCode::BackTab, KeyModifiers::SHIFT);
        assert_eq!(e.lines, ["abc", "def"]);
        assert_eq!((e.anchor, e.cy, e.cx), (Some((0, 1)), 1, 1));
    }

    #[test]
    fn find_and_replace_agree_on_case() {
        let mut e = ed("server Nginx\nİx nginx NGINX\n");
        e.find = "nginx".into();
        e.find_next(true);
        assert_eq!((e.anchor, e.cy, e.cx), (Some((0, 7)), 0, 12));
        e.find_next(true);
        // `İ` lower-cases to two chars; positions must still be the real ones
        assert_eq!((e.anchor, e.cy, e.cx), (Some((1, 3)), 1, 8));
        e.find_next(false);
        assert_eq!(e.anchor, Some((0, 7)));
        assert_eq!(e.replace_all("NGINX", "caddy"), 3);
        assert_eq!(e.lines, ["server caddy", "İx caddy caddy"]);
        assert_eq!(e.replace_all("missing", "x"), 0);
        key(&mut e, KeyCode::Char('z'), KeyModifiers::CONTROL); // one undo step
        assert_eq!(e.lines, ["server Nginx", "İx nginx NGINX"]);
    }

    #[test]
    fn cell_widths() {
        assert_eq!(disp_col("日本x", 2), 4); // wide
        assert_eq!(disp_col("a\u{1b}b", 2), 3); // ESC shown as ^[
        assert_eq!(disp_col("e\u{301}x", 2), 1); // combining accent
        assert_eq!(disp_col("\tx", 1), TAB);
        assert_eq!(col_from_disp("日本x", 3), 1);
        assert_eq!(col_from_disp("日本x", 4), 2);
        assert_eq!(printable("ok\u{1b}[31mred\u{1b}[0m\u{7}"), "okred^G");
        assert_eq!(fit("日本語", 5), "日本");
    }

    #[test]
    fn verbatim_paths() {
        assert_eq!(strip_verbatim(Path::new(r"\\?\C:\proj")), r"C:\proj");
        assert_eq!(strip_verbatim(Path::new(r"\\?\UNC\srv\share\proj")), r"\\srv\share\proj");
        assert_eq!(strip_verbatim(Path::new(r"Z:\proj")), r"Z:\proj");
    }

    #[test]
    fn undo_history_is_bounded() {
        let mut e = ed("x\n");
        let big = vec!["y".repeat(1024 * 1024); 8]; // ~8 MB per step
        for _ in 0..20 {
            e.push_undo(Snapshot::of(&big, 0, 0));
        }
        assert!(e.undo_bytes <= UNDO_BYTES && e.undo.len() < 20);
        assert_eq!(e.undo_bytes, e.undo.iter().map(|s| s.bytes).sum::<usize>());
        for _ in 0..UNDO_STEPS + 50 {
            e.push_undo(Snapshot::of(&e.lines.clone(), 0, 0));
        }
        assert_eq!(e.undo.len(), UNDO_STEPS);
    }

    #[test]
    fn windows_1252_file_saved_byte_for_byte() {
        let dir = std::env::temp_dir().join(format!("dedit-ed-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let p = dir.join("setup.bat");
        let original = b"@echo off\r\nset NAME=Caf\xE9 \x93x\x94\r\n".to_vec();
        std::fs::write(&p, &original).unwrap();
        let (text, enc) = textio::decode(&std::fs::read(&p).unwrap());
        let mut e = Editor::new(Some(p.clone()), "setup.bat".into(), Some(text), None, None, enc);
        e.save().unwrap();
        assert_eq!(std::fs::read(&p).unwrap(), original);
        // an edit in the same code page is saved in it too
        e.lines[0].push_str(" €");
        e.save().unwrap();
        assert_eq!(std::fs::read(&p).unwrap(), b"@echo off \x80\r\nset NAME=Caf\xE9 \x93x\x94\r\n".to_vec());
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
