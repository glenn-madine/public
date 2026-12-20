//! Per-character syntax highlighting.

use crate::dockerfile::{LineRole, INSTRUCTIONS};
use crate::kind::FileKind;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Tok {
    Normal,
    Keyword,
    Comment,
    Str,
    Var,
    Flag,
    Number,
    Key,
    Op,
    Punct,
    Directive,
    Heredoc,
    Bad,
}

pub fn line(kind: FileKind, text: &str, role: Option<LineRole>, escape: char) -> Vec<Tok> {
    let c: Vec<char> = text.chars().collect();
    match kind {
        FileKind::Dockerfile => dockerfile(&c, role.unwrap_or(LineRole::Start), escape),
        FileKind::Compose | FileKind::Yaml => yaml(&c),
        FileKind::Shell => shell_script(&c),
        FileKind::Env => env(&c),
        FileKind::DockerIgnore => ignore(&c),
        FileKind::Plain => plain(&c),
    }
}

fn dockerfile(c: &[char], role: LineRole, escape: char) -> Vec<Tok> {
    let mut t = vec![Tok::Normal; c.len()];
    match role {
        LineRole::Blank => {}
        LineRole::Comment => t.fill(Tok::Comment),
        LineRole::Directive => t.fill(Tok::Directive),
        LineRole::HeredocEnd => t.fill(Tok::Keyword),
        LineRole::HeredocBody => {
            shell(c, 0, &mut t, escape);
            for x in t.iter_mut() {
                if *x == Tok::Normal {
                    *x = Tok::Heredoc;
                }
            }
        }
        LineRole::Continuation => shell(c, 0, &mut t, escape),
        LineRole::Start => {
            let mut i = 0;
            while i < c.len() && c[i].is_whitespace() {
                i += 1;
            }
            let ws = i;
            while i < c.len() && !c[i].is_whitespace() {
                i += 1;
            }
            let word: String = c[ws..i].iter().collect::<String>().to_ascii_uppercase();
            let known = INSTRUCTIONS.contains(&word.as_str());
            for x in &mut t[ws..i] {
                *x = if known { Tok::Keyword } else { Tok::Bad };
            }
            if word == "FROM" {
                // FROM [--platform=..] image [AS name]
                shell(c, i, &mut t, escape);
                let rest: String = c[i..].iter().collect();
                let lower = rest.to_ascii_lowercase();
                if let Some(p) = lower.find(" as ") {
                    let s = i + rest[..p].chars().count() + 1;
                    for x in &mut t[s..s + 2] {
                        *x = Tok::Keyword;
                    }
                }
            } else {
                shell(c, i, &mut t, escape);
            }
        }
    }
    t
}

/// Shell-ish colouring: strings, variables, flags, operators, trailing escape.
fn shell(c: &[char], from: usize, t: &mut [Tok], escape: char) {
    let mut i = from;
    let n = c.len();
    let mut word_start = true;
    while i < n {
        let ch = c[i];
        if ch == '"' || ch == '\'' {
            let q = ch;
            let s = i;
            i += 1;
            while i < n && c[i] != q {
                if c[i] == '\\' && q == '"' {
                    i += 1;
                }
                i += 1;
            }
            let e = (i + 1).min(n);
            for x in &mut t[s..e] {
                *x = Tok::Str;
            }
            if q == '"' {
                vars(c, s, e, t);
            }
            i = e;
            word_start = false;
            continue;
        }
        if ch == '$' {
            let e = var_end(c, i);
            if e > i + 1 {
                for x in &mut t[i..e] {
                    *x = Tok::Var;
                }
                i = e;
                word_start = false;
                continue;
            }
        }
        if word_start && ch == '-' && i + 1 < n && !c[i + 1].is_whitespace() {
            let s = i;
            while i < n && !c[i].is_whitespace() && c[i] != '=' {
                i += 1;
            }
            for x in &mut t[s..i] {
                *x = Tok::Flag;
            }
            word_start = false;
            continue;
        }
        if matches!(ch, '&' | '|' | ';' | '>' | '<') {
            t[i] = Tok::Op;
            i += 1;
            word_start = true;
            continue;
        }
        if ch == escape && c[i + 1..].iter().all(|x| x.is_whitespace()) {
            t[i] = Tok::Op;
            i += 1;
            continue;
        }
        if ch == '#' && (i == 0 || c[i - 1].is_whitespace()) && word_start && i > from {
            // Shell comment after whitespace inside RUN.
            for x in &mut t[i..] {
                *x = Tok::Comment;
            }
            return;
        }
        if matches!(ch, '[' | ']' | ',') {
            t[i] = Tok::Punct;
        }
        word_start = ch.is_whitespace();
        i += 1;
    }
}

fn var_end(c: &[char], i: usize) -> usize {
    let n = c.len();
    if i + 1 >= n {
        return i + 1;
    }
    if c[i + 1] == '{' {
        let mut k = i + 2;
        while k < n && c[k] != '}' {
            k += 1;
        }
        return (k + 1).min(n);
    }
    let mut k = i + 1;
    while k < n && (c[k].is_ascii_alphanumeric() || c[k] == '_') {
        k += 1;
    }
    k
}

fn vars(c: &[char], s: usize, e: usize, t: &mut [Tok]) {
    let mut i = s;
    while i < e {
        if c[i] == '$' && i + 1 < e && c[i + 1] == '$' {
            i += 2;
            continue;
        }
        if c[i] == '$' {
            let ve = var_end(c, i).min(e);
            if ve > i + 1 {
                for x in &mut t[i..ve] {
                    *x = Tok::Var;
                }
                i = ve;
                continue;
            }
        }
        i += 1;
    }
}

fn comment_from(c: &[char], from: usize) -> Option<usize> {
    let mut q: Option<char> = None;
    for i in from..c.len() {
        match q {
            Some(x) if c[i] == x => q = None,
            Some(_) => {}
            None if c[i] == '"' || c[i] == '\'' => q = Some(c[i]),
            None if c[i] == '#' && (i == 0 || c[i - 1].is_whitespace()) => return Some(i),
            None => {}
        }
    }
    None
}

fn yaml(c: &[char]) -> Vec<Tok> {
    let n = c.len();
    let mut t = vec![Tok::Normal; n];
    let mut i = 0;
    while i < n && c[i] == ' ' {
        i += 1;
    }
    let end = comment_from(c, i).unwrap_or(n);
    for x in &mut t[end..] {
        *x = Tok::Comment;
    }
    if i < end && c[i] == '-' && (i + 1 == n || c[i + 1] == ' ') {
        t[i] = Tok::Punct;
        i += 1;
        while i < end && c[i] == ' ' {
            i += 1;
        }
    }
    // key: ...
    let mut k = i;
    let quoted = i < end && (c[i] == '"' || c[i] == '\'');
    if quoted {
        let q = c[i];
        k += 1;
        while k < end && c[k] != q {
            k += 1;
        }
        k += 1;
    } else {
        while k < end && c[k] != ':' && c[k] != ' ' && c[k] != '"' && c[k] != '{' && c[k] != '[' {
            k += 1;
        }
    }
    if k < end && c[k] == ':' && (k + 1 == end || c[k + 1] == ' ') && k > i {
        for x in &mut t[i..k] {
            *x = Tok::Key;
        }
        t[k] = Tok::Punct;
        i = k + 1;
    }
    // value
    let vstart = i;
    let mut j = i;
    while j < end {
        let ch = c[j];
        if ch == '"' || ch == '\'' {
            let s = j;
            j += 1;
            while j < end && c[j] != ch {
                j += 1;
            }
            let e = (j + 1).min(end);
            for x in &mut t[s..e] {
                *x = Tok::Str;
            }
            j = e;
            continue;
        }
        if matches!(ch, '[' | ']' | '{' | '}' | ',') {
            t[j] = Tok::Punct;
        }
        j += 1;
    }
    let val: String = c[vstart..end].iter().collect();
    let vt = val.trim();
    if !vt.is_empty() {
        let lead = val.len() - val.trim_start().len();
        let s = vstart + val[..lead].chars().count();
        let e = s + vt.chars().count();
        let is_num = vt.parse::<f64>().is_ok();
        let is_lit = matches!(vt, "true" | "false" | "null" | "yes" | "no" | "~");
        if is_num || is_lit {
            for x in &mut t[s..e] {
                *x = Tok::Number;
            }
        } else if vt == "|" || vt == ">" || vt == "|-" || vt == ">-" {
            for x in &mut t[s..e] {
                *x = Tok::Op;
            }
        } else if vt.starts_with('&') || vt.starts_with('*') {
            for x in &mut t[s..e] {
                *x = Tok::Directive;
            }
        }
    }
    vars(c, 0, end, &mut t);
    t
}

/// Reserved words: coloured as keywords where a command could start.
const SH_KEYWORDS: &[&str] = &[
    "if", "then", "else", "elif", "fi", "case", "esac", "for", "select", "while", "until",
    "do", "done", "function", "time", "!", "[[", "]]", "{", "}",
];

/// Keywords after which the next word is again a command (`if grep ...`, `then echo`).
const SH_LEADS_COMMAND: &[&str] = &[
    "if", "then", "else", "elif", "while", "until", "do", "time", "!", "{",
];

/// Common shell built-ins.
const SH_BUILTINS: &[&str] = &[
    "echo", "printf", "read", "cd", "pwd", "pushd", "popd", "export", "readonly", "local",
    "declare", "typeset", "unset", "shift", "exit", "return", "break", "continue", "source",
    ".", "eval", "exec", "set", "trap", "wait", "test", "[", "true", "false", "alias",
    "unalias", "getopts", "let", "command", "builtin", "type", "ulimit", "umask", "jobs",
    "kill", "mapfile", "readarray", "shopt", "hash",
];

/// A shell script line: everything `shell()` does (strings, `$VAR`, flags,
/// operators, comments), plus keywords and built-ins in command position,
/// `NAME=value` assignments, function names and the `#!` line.
/// Each line is coloured on its own, so heredoc bodies and strings that span
/// lines are coloured as ordinary script.
fn shell_script(c: &[char]) -> Vec<Tok> {
    let n = c.len();
    let mut t = vec![Tok::Normal; n];
    let mut i = 0;
    while i < n && c[i].is_whitespace() {
        i += 1;
    }
    if i < n && c[i] == '#' {
        let shebang = i == 0 && c.get(1) == Some(&'!');
        t.fill(if shebang { Tok::Directive } else { Tok::Comment });
        return t;
    }
    shell(c, 0, &mut t, '\\');

    let word_at = |s: usize, e: usize| -> String { c[s..e].iter().collect() };
    let mut first_word = String::new();
    let mut cmd_pos = true;
    let mut name_next = false; // after `function`
    let mut j = i;
    while j < n {
        let ch = c[j];
        if ch.is_whitespace() {
            j += 1;
            continue;
        }
        if t[j] == Tok::Comment {
            break;
        }
        if t[j] == Tok::Op {
            // ; | & < > and the line-continuation backslash
            cmd_pos = !matches!(ch, '<' | '>');
            j += 1;
            continue;
        }
        if t[j] == Tok::Normal && matches!(ch, '(' | ')') {
            t[j] = Tok::Punct;
            cmd_pos = true;
            j += 1;
            continue;
        }
        // One word: up to whitespace, an operator or a parenthesis.
        let s = j;
        while j < n
            && !c[j].is_whitespace()
            && t[j] != Tok::Op
            && t[j] != Tok::Comment
            && !(t[j] == Tok::Normal && matches!(c[j], '(' | ')'))
        {
            j += 1;
        }
        let w = word_at(s, j);
        if first_word.is_empty() {
            first_word = w.clone();
        }
        let plain = t[s..j].iter().all(|x| matches!(x, Tok::Normal | Tok::Punct));
        let paint = |t: &mut [Tok], tok: Tok| {
            for x in &mut t[s..j] {
                *x = tok;
            }
        };

        if w.ends_with('$') && c.get(j) == Some(&'(') {
            // $( command substitution (also in `dir=$(...)`): the next word is a command
            t[j - 1] = Tok::Op;
            if w == "$" {
                continue;
            }
        }
        if name_next {
            if plain {
                paint(&mut t, Tok::Key);
            }
            name_next = false;
            cmd_pos = false;
            continue;
        }
        if !plain {
            cmd_pos = false;
            continue;
        }
        if cmd_pos {
            if SH_KEYWORDS.contains(&w.as_str()) {
                paint(&mut t, Tok::Keyword);
                name_next = w == "function";
                cmd_pos = SH_LEADS_COMMAND.contains(&w.as_str());
                continue;
            }
            if c.get(j) == Some(&'(') && c.get(j + 1) == Some(&')') {
                // name() { ... }
                paint(&mut t, Tok::Key);
                cmd_pos = false;
                continue;
            }
            if let Some(eq) = w.find('=') {
                let name = &w[..eq];
                let valid = !name.is_empty()
                    && !name.starts_with(|ch: char| ch.is_ascii_digit())
                    && name.chars().all(|ch| ch.is_ascii_alphanumeric() || ch == '_');
                if valid {
                    // NAME=value: still in command position (`LANG=C sort`)
                    let name_len = name.chars().count();
                    for x in &mut t[s..s + name_len] {
                        *x = Tok::Key;
                    }
                    t[s + name_len] = Tok::Punct;
                    continue;
                }
            }
            if SH_BUILTINS.contains(&w.as_str()) {
                paint(&mut t, Tok::Directive);
            }
            cmd_pos = false;
            continue;
        }
        let loop_head = matches!(first_word.as_str(), "for" | "select" | "case");
        if (w == "in" && loop_head) || w == "]]" || (w == "esac" && first_word == "esac") {
            paint(&mut t, Tok::Keyword);
        } else if w.chars().all(|ch| ch.is_ascii_digit()) {
            paint(&mut t, Tok::Number);
        }
    }
    t
}

fn env(c: &[char]) -> Vec<Tok> {
    let n = c.len();
    let mut t = vec![Tok::Normal; n];
    let s: String = c.iter().collect();
    if s.trim_start().starts_with('#') {
        t.fill(Tok::Comment);
        return t;
    }
    if let Some(eq) = c.iter().position(|&x| x == '=') {
        for x in &mut t[..eq] {
            *x = Tok::Key;
        }
        if s.trim_start().starts_with("export ") {
            let off = s.len() - s.trim_start().len();
            for x in &mut t[off..off + 6] {
                *x = Tok::Keyword;
            }
        }
        t[eq] = Tok::Punct;
        for x in &mut t[eq + 1..] {
            *x = Tok::Str;
        }
        vars(c, eq + 1, n, &mut t);
        if let Some(cm) = comment_from(c, eq + 1) {
            for x in &mut t[cm..] {
                *x = Tok::Comment;
            }
        }
    } else if !s.trim().is_empty() {
        t.fill(Tok::Bad);
    }
    t
}

fn ignore(c: &[char]) -> Vec<Tok> {
    let mut t = vec![Tok::Normal; c.len()];
    let s: String = c.iter().collect();
    if s.trim_start().starts_with('#') {
        t.fill(Tok::Comment);
        return t;
    }
    for (i, ch) in c.iter().enumerate() {
        if *ch == '*' || *ch == '?' || (*ch == '!' && i == 0) {
            t[i] = Tok::Op;
        } else if *ch == '/' {
            t[i] = Tok::Punct;
        }
    }
    t
}

fn plain(c: &[char]) -> Vec<Tok> {
    let mut t = vec![Tok::Normal; c.len()];
    let s: String = c.iter().collect();
    let ts = s.trim_start();
    if ts.starts_with('#') || ts.starts_with("//") || ts.starts_with(';') {
        t.fill(Tok::Comment);
    }
    t
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn docker_line() {
        let t = line(FileKind::Dockerfile, "RUN apt-get install -y \"$PKG\" && echo ok \\", Some(LineRole::Start), '\\');
        assert_eq!(t[0], Tok::Keyword);
        assert_eq!(t[20], Tok::Flag);
        assert_eq!(t[25], Tok::Var);
        assert_eq!(*t.last().unwrap(), Tok::Op);
    }
    #[test]
    fn yaml_line() {
        let t = line(FileKind::Compose, "    image: \"nginx:${TAG}\" # web", None, '\\');
        assert_eq!(t[4], Tok::Key);
        assert_eq!(t[11], Tok::Str);
        assert_eq!(t[19], Tok::Var);
        assert_eq!(*t.last().unwrap(), Tok::Comment);
    }
    #[test]
    fn plain_yaml_same_as_compose() {
        let s = "  - name: build # step";
        assert_eq!(line(FileKind::Yaml, s, None, '\\'), line(FileKind::Compose, s, None, '\\'));
        let t = line(FileKind::Yaml, "replicas: 3", None, '\\');
        assert_eq!(t[0], Tok::Key);
        assert_eq!(t[10], Tok::Number);
    }
    fn sh(s: &str) -> Vec<Tok> {
        line(FileKind::Shell, s, None, '\\')
    }
    #[test]
    fn shell_lines() {
        assert!(sh("#!/usr/bin/env bash").iter().all(|t| *t == Tok::Directive));
        assert!(sh("  # note").iter().all(|t| *t == Tok::Comment));

        // if [ -f "$CONF" ]; then echo ok; fi
        let t = sh("if [ -f \"$CONF\" ]; then echo ok; fi # done");
        assert_eq!(t[0], Tok::Keyword); // if
        assert_eq!(t[3], Tok::Directive); // [
        assert_eq!(t[5], Tok::Flag); // -f
        assert_eq!(t[8], Tok::Str); // "
        assert_eq!(t[9], Tok::Var); // $CONF
        assert_eq!(t[17], Tok::Op); // ;
        assert_eq!(t[19], Tok::Keyword); // then
        assert_eq!(t[24], Tok::Directive); // echo
        assert_eq!(t[29], Tok::Normal); // ok
        assert_eq!(t[33], Tok::Keyword); // fi
        assert_eq!(*t.last().unwrap(), Tok::Comment);

        // assignments, then a command
        let t = sh("LANG=C sort -u file");
        assert_eq!(t[0], Tok::Key);
        assert_eq!(t[4], Tok::Punct);
        assert_eq!(t[7], Tok::Normal); // sort is not a built-in
        assert_eq!(t[12], Tok::Flag);

        // for x in ...; do
        let t = sh("for f in *.log; do");
        assert_eq!(t[0], Tok::Keyword);
        assert_eq!(t[4], Tok::Normal); // f
        assert_eq!(t[6], Tok::Keyword); // in
        assert_eq!(t[16], Tok::Keyword); // do

        // keywords as arguments stay plain
        let t = sh("echo done in time");
        assert_eq!(t[0], Tok::Directive);
        assert!(t[5..].iter().all(|x| *x == Tok::Normal));

        // functions
        let t = sh("start() {");
        assert_eq!(t[0], Tok::Key);
        assert_eq!(t[5], Tok::Punct);
        assert_eq!(t[8], Tok::Keyword);
        let t = sh("function stop {");
        assert_eq!(t[0], Tok::Keyword);
        assert_eq!(t[9], Tok::Key);

        // $( ) starts a new command
        let t = sh("dir=$(cd \"$1\" && pwd)");
        assert_eq!(t[0], Tok::Key);
        assert_eq!(t[4], Tok::Op); // $
        assert_eq!(t[6], Tok::Directive); // cd
        assert_eq!(t[17], Tok::Directive); // pwd

        // $# is not a comment; exit status number
        let t = sh("[ $# -eq 0 ] && exit 2");
        assert!(!t.contains(&Tok::Comment));
        assert_eq!(t[21], Tok::Number);
    }
}
