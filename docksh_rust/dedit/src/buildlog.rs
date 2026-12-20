//! Interpreting `docker build --progress=plain` output and `docker history`.

use crate::diag::Diagnostic;
use crate::dockerfile::{collapse_ws, Parsed};
use regex::Regex;
use std::collections::{HashMap, HashSet};

#[derive(Clone, Debug, Default)]
pub struct Layer {
    pub cached: bool,
    pub secs: Option<f32>,
    pub size: Option<String>,
    pub failed: bool,
}

pub struct BuildReport {
    pub layers: HashMap<usize, Layer>,
    pub errors: Vec<Diagnostic>,
}

fn stage_for(bracket: &str, p: &Parsed) -> Option<usize> {
    // "[builder 2/4]" → "builder"; "[stage-1 3/5]" → stage 1; "[2/4]" → unknown
    let name = bracket.rsplit_once(' ').map(|(a, _)| a)?;
    if let Some(n) = name.strip_prefix("stage-") {
        return n.parse().ok();
    }
    let lname = name.to_ascii_lowercase();
    p.stages.iter().position(|s| s.name.as_deref() == Some(lname.as_str()))
}

pub fn parse(output: &[String], p: &Parsed) -> BuildReport {
    let step_re = Regex::new(r"^#(\d+) \[([^\]]*\d+/\d+)\] (.*)$").unwrap();
    let done_re = Regex::new(r"^#(\d+) DONE ([\d.]+)s").unwrap();
    let cached_re = Regex::new(r"^#(\d+) CACHED").unwrap();
    let err_re = Regex::new(r"^#(\d+) ERROR: (.*)$").unwrap();
    let out_re = Regex::new(r"^#(\d+) [\d.]+ (.*)$").unwrap();
    let fileline_re = Regex::new(r"^[^\s:]+:(\d+)$").unwrap();
    let parse_err_re = Regex::new(r"(?i)line (\d+)").unwrap();

    let mut step_line: HashMap<u32, usize> = HashMap::new();
    let mut used: HashSet<usize> = HashSet::new();
    let mut last_out: HashMap<u32, String> = HashMap::new();
    let mut layers: HashMap<usize, Layer> = HashMap::new();
    let mut errors = Vec::new();
    let mut pending_line: Option<usize> = None;

    for raw in output {
        let l = raw.trim_end();
        if let Some(c) = step_re.captures(l) {
            let id: u32 = c[1].parse().unwrap_or(0);
            let text = collapse_ws(&c[3]);
            if text.to_ascii_uppercase().starts_with("FROM ") {
                continue;
            }
            let stage = stage_for(&c[2], p);
            let cand = p.instructions.iter().find(|i| {
                i.keyword != "FROM"
                    && !used.contains(&i.start)
                    && stage.map(|s| i.stage == Some(s)).unwrap_or(true)
                    && {
                        let n = i.normalized();
                        n.eq_ignore_ascii_case(&text) || n.starts_with(&text) || text.starts_with(&n)
                    }
            });
            if let Some(ins) = cand {
                used.insert(ins.start);
                step_line.insert(id, ins.start);
                layers.entry(ins.start).or_default();
            }
            continue;
        }
        if let Some(c) = cached_re.captures(l) {
            if let Some(&line) = c[1].parse().ok().and_then(|id: u32| step_line.get(&id)) {
                layers.entry(line).or_default().cached = true;
            }
            continue;
        }
        if let Some(c) = done_re.captures(l) {
            if let Some(&line) = c[1].parse().ok().and_then(|id: u32| step_line.get(&id)) {
                layers.entry(line).or_default().secs = c[2].parse().ok();
            }
            continue;
        }
        if let Some(c) = err_re.captures(l) {
            let id: u32 = c[1].parse().unwrap_or(0);
            if let Some(&line) = step_line.get(&id) {
                layers.entry(line).or_default().failed = true;
                let mut msg = c[2].to_string();
                if let Some(pos) = msg.find("did not complete successfully: ") {
                    msg = msg[pos + "did not complete successfully: ".len()..].to_string();
                }
                if let Some(o) = last_out.get(&id) {
                    msg = format!("{msg} — {o}");
                }
                errors.push(Diagnostic::error(line, "BUILD", format!("build failed: {msg}")));
            }
            continue;
        }
        if let Some(c) = out_re.captures(l) {
            if let Ok(id) = c[1].parse::<u32>() {
                let t = c[2].trim();
                if !t.is_empty() {
                    last_out.insert(id, t.chars().take(160).collect());
                }
            }
            continue;
        }
        let t = l.trim();
        if let Some(c) = fileline_re.captures(t) {
            pending_line = c[1].parse::<usize>().ok().map(|n| n.saturating_sub(1));
            continue;
        }
        if let Some(rest) = t.strip_prefix("ERROR: ").or_else(|| t.strip_prefix("ERROR ")) {
            let already = errors.iter().any(|e: &Diagnostic| e.code == "BUILD");
            let line = pending_line.or_else(|| parse_err_re.captures(rest).and_then(|c| c[1].parse::<usize>().ok()).map(|n| n.saturating_sub(1)));
            if !already || line.is_some() && !errors.iter().any(|e| Some(e.line) == line) {
                errors.push(Diagnostic::error(line.unwrap_or(0), "BUILD", rest.chars().take(300).collect::<String>()));
            }
        }
    }
    BuildReport { layers, errors }
}

/// Attach `docker history` sizes to the final stage's instructions.
/// History is newest-first; instructions are matched backwards by keyword.
pub fn attach_sizes(p: &Parsed, history: &[(String, String)], layers: &mut HashMap<usize, Layer>) {
    let Some(last) = p.stages.len().checked_sub(1) else { return };
    let ins: Vec<_> = p.instructions.iter().filter(|i| i.stage == Some(last) && i.keyword != "FROM").collect();
    let mut h = 0;
    for i in ins.iter().rev() {
        let mut k = h;
        let mut matched = None;
        while k < history.len() && k < h + 4 {
            let cb = history[k].1.trim_start_matches("/bin/sh -c #(nop) ").trim_start_matches("|").trim();
            // BuildKit RUN entries look like `RUN /bin/sh -c ...` or `/bin/sh -c ...` (legacy).
            let first = cb.split_whitespace().next().unwrap_or("").to_ascii_uppercase();
            let kw_match = first == i.keyword || (i.keyword == "RUN" && (cb.starts_with("/bin/sh -c") || first.starts_with("|")));
            if kw_match {
                matched = Some(k);
                break;
            }
            k += 1;
        }
        if let Some(k) = matched {
            let size = history[k].0.clone();
            if size != "0B" && size != "0" {
                layers.entry(i.start).or_default().size = Some(size);
            }
            h = k + 1;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::dockerfile::parse as dparse;

    #[test]
    fn plain_output() {
        let src: Vec<String> = "FROM alpine:3.20 AS base\nRUN apk add --no-cache curl\nCOPY . /app\nRUN foo\n".lines().map(String::from).collect();
        let p = dparse(&src);
        let out: Vec<String> = [
            "#1 [internal] load build definition from Dockerfile",
            "#5 [base 1/4] FROM docker.io/library/alpine:3.20",
            "#6 [base 2/4] RUN apk add --no-cache curl",
            "#6 CACHED",
            "#7 [base 3/4] COPY . /app",
            "#7 DONE 0.4s",
            "#8 [base 4/4] RUN foo",
            "#8 0.211 /bin/sh: foo: not found",
            "#8 ERROR: process \"/bin/sh -c foo\" did not complete successfully: exit code: 127",
            "Dockerfile:4",
            "ERROR: failed to solve: process \"/bin/sh -c foo\" did not complete successfully: exit code: 127",
        ]
        .iter()
        .map(|s| s.to_string())
        .collect();
        let r = parse(&out, &p);
        assert!(r.layers[&1].cached);
        assert_eq!(r.layers[&2].secs, Some(0.4));
        assert!(r.layers[&3].failed);
        assert_eq!(r.errors[0].line, 3);
        assert!(r.errors[0].message.contains("not found"), "{}", r.errors[0].message);
    }

    #[test]
    fn sizes() {
        let src: Vec<String> = "FROM alpine:3.20\nWORKDIR /app\nRUN apk add curl\nCOPY . .\nCMD [\"sh\"]\n".lines().map(String::from).collect();
        let p = dparse(&src);
        let hist = vec![
            ("0B".to_string(), "CMD [\"sh\"]".to_string()),
            ("1.2kB".to_string(), "COPY . . # buildkit".to_string()),
            ("8.1MB".to_string(), "RUN /bin/sh -c apk add curl # buildkit".to_string()),
            ("0B".to_string(), "WORKDIR /app".to_string()),
            ("7.8MB".to_string(), "/bin/sh -c #(nop) ADD file:abc in /".to_string()),
        ];
        let mut layers = HashMap::new();
        attach_sizes(&p, &hist, &mut layers);
        assert_eq!(layers[&2].size.as_deref(), Some("8.1MB"));
        assert_eq!(layers[&3].size.as_deref(), Some("1.2kB"));
        assert!(!layers.contains_key(&4));
    }
}
