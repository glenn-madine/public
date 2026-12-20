//! Dockerfile parser and linter.
//!
//! The parser understands parser directives (`# escape=`), line continuations,
//! comment lines inside continuations, and heredocs (`RUN <<EOF`). It records a
//! role for every source line so the highlighter can colour continuation and
//! heredoc lines correctly.

use crate::diag::{check_image_tag, Diagnostic, Severity};
use regex::Regex;
use std::collections::{HashMap, HashSet};
use std::path::Path;
use std::sync::OnceLock;

pub const INSTRUCTIONS: &[&str] = &[
    "FROM", "RUN", "CMD", "LABEL", "EXPOSE", "ENV", "ADD", "COPY", "ENTRYPOINT", "VOLUME", "USER",
    "WORKDIR", "ARG", "ONBUILD", "STOPSIGNAL", "HEALTHCHECK", "SHELL", "MAINTAINER",
];

/// Build arguments Docker predefines in the global scope.
const PREDEFINED_ARGS: &[&str] = &[
    "TARGETPLATFORM", "TARGETOS", "TARGETARCH", "TARGETVARIANT", "BUILDPLATFORM", "BUILDOS",
    "BUILDARCH", "BUILDVARIANT", "HTTP_PROXY", "HTTPS_PROXY", "FTP_PROXY", "NO_PROXY", "ALL_PROXY",
    "http_proxy", "https_proxy", "ftp_proxy", "no_proxy", "all_proxy",
];

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum LineRole {
    Blank,
    Comment,
    Directive,
    Start,
    Continuation,
    HeredocBody,
    HeredocEnd,
}

#[derive(Clone, Debug)]
pub struct Instruction {
    /// Upper-cased keyword.
    pub keyword: String,
    /// Arguments with continuations joined (escape char removed).
    pub args: String,
    pub start: usize,
    pub end: usize,
    /// Index into `Parsed::stages`, `None` for global (pre-FROM) instructions.
    pub stage: Option<usize>,
    /// Heredoc bodies (joined lines) in the order they appear.
    pub heredoc_bodies: Vec<String>,
}

impl Instruction {
    /// Arguments plus any heredoc bodies — what a RUN actually executes.
    pub fn full_text(&self) -> String {
        let mut s = self.args.clone();
        for b in &self.heredoc_bodies {
            s.push('\n');
            s.push_str(b);
        }
        s
    }
    /// "KEYWORD args" with whitespace collapsed (used to match BuildKit output).
    pub fn normalized(&self) -> String {
        collapse_ws(&format!("{} {}", self.keyword, self.args))
    }
}

#[derive(Clone, Debug)]
pub struct Stage {
    pub name: Option<String>,
    pub image: String,
    pub line: usize,
}

pub struct Parsed {
    pub instructions: Vec<Instruction>,
    pub stages: Vec<Stage>,
    pub roles: Vec<LineRole>,
    pub escape: char,
    pub errors: Vec<Diagnostic>,
}

pub fn collapse_ws(s: &str) -> String {
    s.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn heredoc_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| Regex::new(r#"<<(-?)["']?([A-Za-z_][A-Za-z0-9_]*)["']?"#).unwrap())
}

fn split_first_word(s: &str) -> (&str, &str) {
    let s = s.trim_start();
    match s.find(char::is_whitespace) {
        Some(i) => (&s[..i], &s[i..]),
        None => (s, ""),
    }
}

/// Parse a `# key=value` parser directive.
fn parse_directive(t: &str) -> Option<(String, String)> {
    let body = t.strip_prefix('#')?.trim();
    let (k, v) = body.split_once('=')?;
    let k = k.trim().to_ascii_lowercase();
    if k.is_empty() || k.contains(char::is_whitespace) {
        return None;
    }
    Some((k, v.trim().to_string()))
}

pub fn parse(lines: &[String]) -> Parsed {
    let n = lines.len();
    let mut roles = vec![LineRole::Blank; n];
    let mut escape = '\\';
    let mut in_directives = true;
    let mut instructions = Vec::new();
    let mut stages: Vec<Stage> = Vec::new();
    let mut errors = Vec::new();
    let mut i = 0;

    while i < n {
        let t = lines[i].trim();
        if t.is_empty() {
            in_directives = false;
            i += 1;
            continue;
        }
        if t.starts_with('#') {
            if in_directives {
                if let Some((k, v)) = parse_directive(t) {
                    if k == "escape" {
                        if let Some(c) = v.chars().next() {
                            if c == '`' || c == '\\' {
                                escape = c;
                            }
                        }
                    }
                    roles[i] = LineRole::Directive;
                    i += 1;
                    continue;
                }
            }
            in_directives = false;
            roles[i] = LineRole::Comment;
            i += 1;
            continue;
        }
        in_directives = false;

        let start = i;
        let (kw, rest) = split_first_word(t);
        roles[i] = LineRole::Start;
        let mut args = String::new();
        let mut cur = rest.to_string();
        let mut end = i;
        loop {
            let trimmed = cur.trim_end();
            if trimmed.ends_with(escape) {
                args.push_str(&trimmed[..trimmed.len() - escape.len_utf8()]);
                args.push(' ');
                i += 1;
                // Comment and blank lines inside a continuation are skipped by Docker.
                while i < n {
                    let tt = lines[i].trim();
                    if tt.starts_with('#') {
                        roles[i] = LineRole::Comment;
                    } else if tt.is_empty() {
                        roles[i] = LineRole::Blank;
                    } else {
                        break;
                    }
                    i += 1;
                }
                if i >= n {
                    errors.push(Diagnostic::error(start, "DF001", "line continuation runs past the end of the file"));
                    break;
                }
                roles[i] = LineRole::Continuation;
                end = i;
                cur = lines[i].clone();
            } else {
                args.push_str(&cur);
                break;
            }
        }
        i += 1;

        let keyword = kw.to_ascii_uppercase();
        let mut heredoc_bodies = Vec::new();
        if matches!(keyword.as_str(), "RUN" | "COPY" | "ADD") {
            let docs: Vec<(bool, String)> = heredoc_re()
                .captures_iter(&args)
                .map(|c| (&c[1] == "-", c[2].to_string()))
                .collect();
            for (strip, delim) in docs {
                let mut body = Vec::new();
                let mut found = false;
                while i < n {
                    let l = &lines[i];
                    let cmp = if strip { l.trim_start_matches('\t') } else { l.as_str() };
                    if cmp.trim_end() == delim {
                        roles[i] = LineRole::HeredocEnd;
                        end = i;
                        i += 1;
                        found = true;
                        break;
                    }
                    roles[i] = LineRole::HeredocBody;
                    body.push(l.clone());
                    end = i;
                    i += 1;
                }
                if !found {
                    errors.push(Diagnostic::error(start, "DF002", format!("heredoc <<{delim} is never terminated")));
                }
                heredoc_bodies.push(body.join("\n"));
            }
        }

        if keyword == "FROM" {
            let toks: Vec<&str> = args.split_whitespace().filter(|t| !t.starts_with("--")).collect();
            let image = toks.first().copied().unwrap_or("").to_string();
            let name = if toks.len() >= 3 && toks[1].eq_ignore_ascii_case("as") {
                Some(toks[2].to_ascii_lowercase())
            } else {
                None
            };
            stages.push(Stage { name, image, line: start });
        }
        let stage = if stages.is_empty() { None } else { Some(stages.len() - 1) };
        instructions.push(Instruction {
            keyword,
            args: args.trim().to_string(),
            start,
            end,
            stage,
            heredoc_bodies,
        });
    }

    Parsed { instructions, stages, roles, escape, errors }
}

/// `$NAME` / `${NAME...}` references (escaped `\$` and `$$` ignored).
pub fn var_refs(s: &str) -> Vec<String> {
    let c: Vec<char> = s.chars().collect();
    let mut out = Vec::new();
    let mut i = 0;
    while i < c.len() {
        if c[i] == '\\' {
            i += 2;
            continue;
        }
        if c[i] == '$' && i + 1 < c.len() {
            if c[i + 1] == '$' {
                i += 2;
                continue;
            }
            let (j, braced) = if c[i + 1] == '{' { (i + 2, true) } else { (i + 1, false) };
            let mut k = j;
            while k < c.len() && (c[k].is_ascii_alphanumeric() || c[k] == '_') {
                k += 1;
            }
            if k > j && (c[j].is_ascii_alphabetic() || c[j] == '_') {
                out.push(c[j..k].iter().collect());
            }
            i = if braced { k } else { k.max(i + 1) };
            continue;
        }
        i += 1;
    }
    out
}

/// Names declared by `ARG a=1 b` or `ENV a=1 b=2` / legacy `ENV a value`.
fn declared_names(keyword: &str, args: &str) -> Vec<String> {
    let toks = shell_words(args);
    if keyword == "ENV" && toks.len() >= 2 && !toks[0].contains('=') {
        return vec![toks[0].clone()]; // legacy `ENV KEY value`
    }
    toks.iter()
        .map(|t| t.split('=').next().unwrap_or("").to_string())
        .filter(|n| !n.is_empty())
        .collect()
}

/// Whitespace split that keeps quoted sections together.
pub fn shell_words(s: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut cur = String::new();
    let mut quote: Option<char> = None;
    for ch in s.chars() {
        match quote {
            Some(q) if ch == q => {
                quote = None;
                cur.push(ch);
            }
            Some(_) => cur.push(ch),
            None if ch == '"' || ch == '\'' => {
                quote = Some(ch);
                cur.push(ch);
            }
            None if ch.is_whitespace() => {
                if !cur.is_empty() {
                    out.push(std::mem::take(&mut cur));
                }
            }
            None => cur.push(ch),
        }
    }
    if !cur.is_empty() {
        out.push(cur);
    }
    out
}

/// Parse a JSON-array exec form: `["a", "b"]`. Returns None when not valid.
pub fn parse_json_array(s: &str) -> Option<Vec<String>> {
    let v: serde_yaml::Value = serde_yaml::from_str(s.trim()).ok()?;
    // YAML is a superset of JSON, but single-quoted strings are YAML-only: reject them.
    if s.contains('\'') && !s.contains('"') {
        return None;
    }
    let seq = v.as_sequence()?;
    seq.iter().map(|x| x.as_str().map(str::to_string)).collect()
}

fn is_exec_form(args: &str) -> bool {
    args.trim_start().starts_with('[')
}

const SECRET_HINTS: &[&str] = &["PASSWORD", "PASSWD", "SECRET", "TOKEN", "API_KEY", "APIKEY", "PRIVATE_KEY", "ACCESS_KEY"];

fn non_flag_tokens(args: &str) -> Vec<String> {
    shell_words(args).into_iter().filter(|t| !t.starts_with("--")).collect()
}

fn flag_value<'a>(args: &'a str, flag: &str) -> Option<&'a str> {
    args.split_whitespace().find_map(|t| t.strip_prefix(flag).and_then(|r| r.strip_prefix('=')))
}

pub fn lint(lines: &[String], path: Option<&Path>) -> Vec<Diagnostic> {
    let p = parse(lines);
    let mut d = p.errors.clone();
    let known: HashSet<&str> = INSTRUCTIONS.iter().copied().collect();

    if p.instructions.is_empty() {
        return d;
    }
    if p.stages.is_empty() {
        d.push(Diagnostic::error(p.instructions[0].start, "DF003", "no FROM instruction — every Dockerfile needs a base image"));
    }

    // Global ARGs (before the first FROM).
    let mut global_args: HashSet<String> = HashSet::new();
    for ins in p.instructions.iter().filter(|i| i.stage.is_none()) {
        if ins.keyword == "ARG" {
            global_args.extend(declared_names("ARG", &ins.args));
        } else if known.contains(ins.keyword.as_str()) {
            d.push(Diagnostic::error(ins.start, "DF004", format!("only ARG may appear before the first FROM (found {})", ins.keyword)));
        }
    }

    // Stage names.
    let mut stage_names: HashMap<String, usize> = HashMap::new();
    for (idx, st) in p.stages.iter().enumerate() {
        if let Some(n) = &st.name {
            if stage_names.insert(n.clone(), idx).is_some() {
                d.push(Diagnostic::error(st.line, "DF005", format!("duplicate stage name `{n}`")));
            }
        }
    }

    // Per-stage scope of declared variables, built as we walk.
    let mut stage_scope: Vec<HashSet<String>> = vec![HashSet::new(); p.stages.len()];
    let mut seen_cmd: HashMap<(usize, &str), usize> = HashMap::new();
    let mut run_streak: Vec<&Instruction> = Vec::new();

    let flush_streak = |streak: &mut Vec<&Instruction>, d: &mut Vec<Diagnostic>| {
        if streak.len() >= 3 {
            d.push(Diagnostic::info(
                streak[0].start,
                "DF080",
                format!("{} consecutive RUN instructions create {} layers — consider chaining with &&", streak.len(), streak.len()),
            ));
        }
        streak.clear();
    };

    for ins in &p.instructions {
        let kw = ins.keyword.as_str();
        let line = ins.start;

        if !known.contains(kw) {
            d.push(Diagnostic::error(line, "DF006", format!("unknown instruction `{}`", ins.keyword)));
            continue;
        }

        if kw == "RUN" && ins.stage.is_some() {
            if run_streak.last().map(|l| l.stage) != Some(ins.stage) {
                flush_streak(&mut run_streak, &mut d);
            }
            run_streak.push(ins);
        } else {
            flush_streak(&mut run_streak, &mut d);
        }

        let Some(stage) = ins.stage else { continue };

        // ---- variable scoping -------------------------------------------------
        if kw == "FROM" {
            for v in var_refs(&ins.args) {
                if !global_args.contains(&v) && !PREDEFINED_ARGS.contains(&v.as_str()) {
                    d.push(Diagnostic::warn(line, "DF010", format!("FROM uses `${v}` but no `ARG {v}` is declared before the first FROM")));
                }
            }
            // A stage built FROM an earlier stage inherits its ENV/ARG scope.
            let img = p.stages[stage].image.to_ascii_lowercase();
            if let Some(&parent) = stage_names.get(&img) {
                if parent < stage {
                    stage_scope[stage] = stage_scope[parent].clone();
                }
            }
        } else {
            let text = ins.full_text();
            let mut reported = HashSet::new();
            for v in var_refs(&text) {
                if global_args.contains(&v) && !stage_scope[stage].contains(&v) && reported.insert(v.clone()) {
                    d.push(Diagnostic::warn(
                        line,
                        "DF011",
                        format!("`${v}` is a global ARG but is out of scope in this stage — add `ARG {v}` after FROM"),
                    ));
                }
            }
            if kw == "ARG" || kw == "ENV" {
                for name in declared_names(kw, &ins.args) {
                    let up = name.to_ascii_uppercase();
                    if SECRET_HINTS.iter().any(|h| up.contains(h)) {
                        d.push(Diagnostic::warn(
                            line,
                            "DF050",
                            format!("`{name}` looks like a secret — {kw} values are kept in the image history; use RUN --mount=type=secret"),
                        ));
                    }
                    stage_scope[stage].insert(name);
                }
            }
        }
        // Global-scope secret ARGs are checked too.

        // ---- per-instruction rules -------------------------------------------
        match kw {
            "FROM" => {
                let st = &p.stages[stage];
                let lower = st.image.to_ascii_lowercase();
                let is_stage_ref = stage_names.get(&lower).map(|&i| i < stage).unwrap_or(false);
                if let Some(&later) = stage_names.get(&lower) {
                    if later >= stage {
                        d.push(Diagnostic::error(line, "DF012", format!("FROM `{}` refers to a stage that is not defined yet", st.image)));
                    }
                } else if !is_stage_ref {
                    if let Some((code, msg)) = check_image_tag(&st.image) {
                        d.push(Diagnostic::warn(line, code, msg));
                    }
                }
                if st.image.is_empty() {
                    d.push(Diagnostic::error(line, "DF013", "FROM needs an image"));
                }
            }
            "MAINTAINER" => d.push(Diagnostic::warn(line, "DF060", "MAINTAINER is deprecated — use LABEL org.opencontainers.image.authors=\"...\"")),
            "RUN" => lint_run(ins, &mut d),
            "COPY" | "ADD" => {
                if let Some(from) = flag_value(&ins.args, "--from") {
                    let f = from.to_ascii_lowercase();
                    if let Ok(n) = f.parse::<usize>() {
                        if n >= stage {
                            d.push(Diagnostic::error(line, "DF020", format!("--from={n} must refer to an earlier stage")));
                        }
                    } else if let Some(&s) = stage_names.get(&f) {
                        if s >= stage {
                            d.push(Diagnostic::error(line, "DF021", format!("--from={from} refers to a stage defined later (or this stage)")));
                        }
                    } else if !f.contains(['/', ':', '.', '$']) {
                        d.push(Diagnostic::warn(
                            line,
                            "DF022",
                            format!("--from={from} doesn't match any earlier stage — Docker will try to pull an image named `{from}`"),
                        ));
                    }
                }
                let toks = non_flag_tokens(&ins.args);
                let srcs: Vec<String> = if is_exec_form(&ins.args) {
                    parse_json_array(&ins.args).unwrap_or_default()
                } else {
                    toks.clone()
                };
                let srcs = if srcs.len() > 1 { &srcs[..srcs.len() - 1] } else { &srcs[..0] };
                if kw == "ADD" {
                    for s in srcs {
                        let sl = s.to_ascii_lowercase();
                        if sl.starts_with("http://") || sl.starts_with("https://") {
                            if flag_value(&ins.args, "--checksum").is_none() && !sl.ends_with(".git") {
                                d.push(Diagnostic::info(line, "DF040", format!("ADD from URL `{s}` — add --checksum=sha256:... or download with RUN curl")));
                            }
                        } else if !sl.contains(".git")
                            && ![".tar", ".tar.gz", ".tgz", ".tar.bz2", ".tbz2", ".tar.xz", ".txz", ".tar.zst"].iter().any(|e| sl.ends_with(e))
                            && !ins.args.contains("<<")
                        {
                            d.push(Diagnostic::info(line, "DF041", format!("use COPY for plain files — ADD auto-extracts archives and fetches URLs (`{s}`)")));
                        }
                    }
                }
                if flag_value(&ins.args, "--from").is_none() && srcs.iter().any(|s| s == "." || s == "./") {
                    if let Some(dir) = path.and_then(|p| p.parent()) {
                        let dir = if dir.as_os_str().is_empty() { Path::new(".") } else { dir };
                        if !dir.join(".dockerignore").exists() {
                            d.push(Diagnostic::info(
                                line,
                                "DF090",
                                "no .dockerignore next to this Dockerfile — `COPY .` sends everything (including .git) to the build",
                            ));
                        }
                    }
                }
            }
            "CMD" | "ENTRYPOINT" | "HEALTHCHECK" => {
                if let Some(prev) = seen_cmd.insert((stage, kw), line) {
                    d.push(Diagnostic::warn(prev, "DF064", format!("only the last {kw} in a stage takes effect — this one is overridden on line {}", line + 1)));
                }
                if kw != "HEALTHCHECK" {
                    if is_exec_form(&ins.args) {
                        if parse_json_array(&ins.args).is_none() {
                            d.push(Diagnostic::warn(
                                line,
                                "DF067",
                                format!("{kw} looks like exec form but isn't valid JSON (use double quotes) — Docker will run it through a shell"),
                            ));
                        }
                    } else if kw == "ENTRYPOINT" {
                        d.push(Diagnostic::warn(line, "DF066", "shell-form ENTRYPOINT ignores CMD and doesn't receive signals (SIGTERM) — use [\"exec\", \"form\"]"));
                    } else {
                        d.push(Diagnostic::info(line, "DF065", "shell-form CMD runs under /bin/sh -c and won't receive SIGTERM — prefer [\"exec\", \"form\"]"));
                    }
                }
            }
            "EXPOSE" => {
                for tok in ins.args.split_whitespace() {
                    if tok.contains('$') {
                        continue;
                    }
                    let port = tok.split('/').next().unwrap_or("");
                    let proto_ok = tok.split('/').nth(1).map(|p| matches!(p.to_ascii_lowercase().as_str(), "tcp" | "udp" | "sctp")).unwrap_or(true);
                    let ok = port.split('-').all(|p| p.parse::<u32>().map(|n| (1..=65535).contains(&n)).unwrap_or(false));
                    if !ok || !proto_ok {
                        d.push(Diagnostic::error(line, "DF070", format!("EXPOSE `{tok}` is not a valid port (1-65535, optionally /tcp or /udp)")));
                    }
                }
            }
            "WORKDIR" => {
                let w = ins.args.trim().trim_matches('"');
                let abs = w.starts_with('/') || w.starts_with('$') || w.starts_with('\\') || w.get(1..2) == Some(":");
                if !abs && !w.is_empty() {
                    d.push(Diagnostic::warn(line, "DF071", format!("relative WORKDIR `{w}` depends on the previous WORKDIR — use an absolute path")));
                }
            }
            _ => {}
        }
    }
    flush_streak(&mut run_streak, &mut d);

    // Secret-looking global ARGs.
    for ins in p.instructions.iter().filter(|i| i.stage.is_none() && i.keyword == "ARG") {
        for name in declared_names("ARG", &ins.args) {
            let up = name.to_ascii_uppercase();
            if SECRET_HINTS.iter().any(|h| up.contains(h)) {
                d.push(Diagnostic::warn(ins.start, "DF050", format!("`{name}` looks like a secret — build args are recorded in the image history")));
            }
        }
    }

    // Final stage running as root.
    if let Some(last) = p.stages.len().checked_sub(1) {
        let user = p
            .instructions
            .iter()
            .filter(|i| i.stage == Some(last) && i.keyword == "USER")
            .last()
            .map(|i| i.args.split(':').next().unwrap_or("").trim().to_string());
        let root = match &user {
            None => true,
            Some(u) => u == "root" || u == "0",
        };
        let image = p.stages[last].image.to_ascii_lowercase();
        if root && !image.contains("windows") && !image.contains("nanoserver") && !image.contains("servercore") {
            d.push(Diagnostic::info(p.stages[last].line, "DF081", "final stage runs as root — add a non-root USER"));
        }
    }

    crate::diag::sort(&mut d);
    d
}

fn lint_run(ins: &Instruction, d: &mut Vec<Diagnostic>) {
    let line = ins.start;
    let text = ins.full_text();
    let lower = text.to_ascii_lowercase();
    // Split into individual shell commands.
    let cmds: Vec<String> = lower
        .split(|c| c == ';' || c == '\n')
        .flat_map(|s| s.split("&&"))
        .flat_map(|s| s.split("||"))
        .map(|s| collapse_ws(s))
        .collect();

    let apt_install = cmds.iter().any(|c| c.contains("apt-get install") || c.starts_with("apt install") || c.contains(" apt install"));
    let apt_update = cmds.iter().any(|c| c.contains("apt-get update") || c.contains("apt update"));

    if apt_install {
        let has_yes = cmds
            .iter()
            .filter(|c| c.contains("install"))
            .any(|c| c.split_whitespace().any(|t| t == "--yes" || t == "--assume-yes" || (t.starts_with('-') && !t.starts_with("--") && t.contains('y'))));
        if !has_yes {
            d.push(Diagnostic::warn(line, "DF030", "apt-get install without -y will hang waiting for confirmation"));
        }
        if !lower.contains("--no-install-recommends") {
            d.push(Diagnostic::info(line, "DF031", "add --no-install-recommends to keep the image small"));
        }
        if !lower.contains("/var/lib/apt/lists") {
            d.push(Diagnostic::info(line, "DF032", "clean up with `rm -rf /var/lib/apt/lists/*` in the same RUN to keep the layer small"));
        }
    } else if apt_update {
        d.push(Diagnostic::warn(line, "DF033", "apt-get update in its own RUN gets cached and goes stale — combine it with apt-get install"));
    }
    if cmds.iter().any(|c| c.contains("apk add")) && !lower.contains("--no-cache") {
        d.push(Diagnostic::info(line, "DF034", "use `apk add --no-cache` to avoid keeping the package index in the layer"));
    }
    if cmds.iter().any(|c| c.contains("pip install") || c.contains("pip3 install")) && !lower.contains("--no-cache-dir") && !lower.contains("type=cache") {
        d.push(Diagnostic::info(line, "DF037", "use `pip install --no-cache-dir` (or a cache mount) to keep the layer small"));
    }
    if cmds.iter().any(|c| c.starts_with("sudo ") || c.contains(" sudo ")) {
        d.push(Diagnostic::warn(line, "DF035", "avoid sudo in RUN — builds run as root unless you set USER"));
    }
    let first = ins.args.trim_start();
    if first.starts_with("cd ") && !first.contains("&&") && !first.contains(';') {
        d.push(Diagnostic::warn(line, "DF036", "RUN cd only affects this RUN — use WORKDIR to change directory"));
    } else if first.starts_with("cd ") {
        d.push(Diagnostic::info(line, "DF036", "consider WORKDIR instead of `cd` in RUN"));
    }
    if (lower.contains("curl ") || lower.contains("wget ")) && (lower.contains("| sh") || lower.contains("| bash") || lower.contains("|sh") || lower.contains("|bash")) {
        d.push(Diagnostic::info(line, "DF038", "piping a download into a shell — verify a checksum first"));
    }
}

/// Lines that start an instruction, for quick lookup.
pub fn instruction_at(p: &Parsed, line: usize) -> Option<&Instruction> {
    p.instructions.iter().find(|i| i.start <= line && line <= i.end)
}

#[allow(dead_code)]
pub fn severity_counts(d: &[Diagnostic]) -> (usize, usize, usize) {
    let e = d.iter().filter(|x| x.severity == Severity::Error).count();
    let w = d.iter().filter(|x| x.severity == Severity::Warning).count();
    (e, w, d.len() - e - w)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn l(s: &str) -> Vec<String> {
        s.lines().map(str::to_string).collect()
    }
    fn codes(s: &str) -> Vec<&'static str> {
        lint(&l(s), None).into_iter().map(|d| d.code).collect()
    }

    #[test]
    fn continuation_and_heredoc() {
        let src = "# syntax=docker/dockerfile:1\nFROM alpine:3.20\nRUN apk add --no-cache \\\n    # comment\n    curl\nRUN <<EOF\necho hi\nEOF\nCMD [\"sh\"]\n";
        let p = parse(&l(src));
        assert_eq!(p.roles[0], LineRole::Directive);
        assert_eq!(p.roles[3], LineRole::Comment);
        assert_eq!(p.roles[4], LineRole::Continuation);
        assert_eq!(p.roles[6], LineRole::HeredocBody);
        assert_eq!(p.roles[7], LineRole::HeredocEnd);
        assert_eq!(p.instructions.len(), 4);
        assert_eq!(p.instructions[1].args, "apk add --no-cache      curl");
        assert_eq!(p.instructions[2].heredoc_bodies[0], "echo hi");
    }

    #[test]
    fn escape_directive() {
        let p = parse(&l("# escape=`\nFROM mcr.microsoft.com/windows/servercore:ltsc2022\nRUN dir `\n  c:\\"));
        assert_eq!(p.escape, '`');
        assert_eq!(p.roles[3], LineRole::Continuation);
    }

    #[test]
    fn arg_scope() {
        let c = codes("ARG VERSION=1.0\nFROM alpine:3.20\nRUN echo $VERSION\nUSER app\n");
        assert!(c.contains(&"DF011"), "{c:?}");
        let c = codes("ARG VERSION=1.0\nFROM alpine:3.20\nARG VERSION\nRUN echo $VERSION\nUSER app\n");
        assert!(!c.contains(&"DF011"), "{c:?}");
        let c = codes("FROM node:${NODE}\nUSER app\n");
        assert!(c.contains(&"DF010"));
    }

    #[test]
    fn tags_and_stages() {
        let c = codes("FROM node AS build\nRUN true\nFROM nginx:latest\nCOPY --from=buld /a /b\nUSER nginx\n");
        assert!(c.contains(&"DI002"));
        assert!(c.contains(&"DI001"));
        assert!(c.contains(&"DF022"));
        let c = codes("FROM node:22 AS build\nFROM build\nCOPY --from=build /a /b\nUSER x\n");
        assert!(!c.iter().any(|x| x.starts_with("DI") || *x == "DF022"), "{c:?}");
    }

    #[test]
    fn apt_rules() {
        let c = codes("FROM debian:12\nRUN apt-get update\nRUN apt-get install curl\nUSER x\n");
        assert!(c.contains(&"DF033"));
        assert!(c.contains(&"DF030"));
        let c = codes("FROM debian:12\nRUN apt-get update && apt-get install -y --no-install-recommends curl && rm -rf /var/lib/apt/lists/*\nUSER x\n");
        assert!(!c.iter().any(|x| x.starts_with("DF03")), "{c:?}");
    }

    #[test]
    fn cmd_forms() {
        let c = codes("FROM alpine:3\nCMD ['sh']\nENTRYPOINT run.sh\nCMD [\"a\"]\nUSER x\n");
        assert!(c.contains(&"DF067"));
        assert!(c.contains(&"DF066"));
        assert!(c.contains(&"DF064"));
    }

    #[test]
    fn misc() {
        let c = codes("FROM alpine:3\nEXPOSE 80/tcp 99999 abc\nWORKDIR app\nMAINTAINER me\nENV DB_PASSWORD=x\nFOO bar\n");
        for want in ["DF070", "DF071", "DF060", "DF050", "DF006", "DF081"] {
            assert!(c.contains(&want), "missing {want} in {c:?}");
        }
    }

    #[test]
    fn refs() {
        assert_eq!(var_refs("a $A ${B:-x} $$C \\$D ${E}"), vec!["A", "B", "E"]);
    }
}
