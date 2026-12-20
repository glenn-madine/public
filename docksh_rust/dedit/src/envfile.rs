//! `.env` files: parsing (for compose interpolation) and lint.

use crate::diag::Diagnostic;
use std::collections::HashMap;

fn valid_key(k: &str) -> bool {
    let mut c = k.chars();
    matches!(c.next(), Some(ch) if ch.is_ascii_alphabetic() || ch == '_')
        && c.all(|ch| ch.is_ascii_alphanumeric() || ch == '_' || ch == '.' || ch == '-')
}

fn unquote(v: &str) -> String {
    let v = v.trim();
    if v.len() >= 2 && ((v.starts_with('"') && v.ends_with('"')) || (v.starts_with('\'') && v.ends_with('\''))) {
        return v[1..v.len() - 1].to_string();
    }
    // Inline comment after unquoted value.
    match v.find(" #") {
        Some(i) => v[..i].trim_end().to_string(),
        None => v.to_string(),
    }
}

pub fn parse(text: &str) -> HashMap<String, String> {
    let mut m = HashMap::new();
    for line in text.lines() {
        let t = line.trim();
        if t.is_empty() || t.starts_with('#') {
            continue;
        }
        let t = t.strip_prefix("export ").unwrap_or(t);
        if let Some((k, v)) = t.split_once('=') {
            m.insert(k.trim().to_string(), unquote(v));
        }
    }
    m
}

pub fn lint(lines: &[String]) -> Vec<Diagnostic> {
    let mut d = Vec::new();
    let mut seen: HashMap<String, usize> = HashMap::new();
    for (i, line) in lines.iter().enumerate() {
        let t = line.trim();
        if t.is_empty() || t.starts_with('#') {
            continue;
        }
        let t = t.strip_prefix("export ").unwrap_or(t);
        let Some((k, v)) = t.split_once('=') else {
            d.push(Diagnostic::error(i, "DE001", "expected KEY=VALUE"));
            continue;
        };
        if k != k.trim_end() || v.starts_with(' ') {
            d.push(Diagnostic::warn(i, "DE002", "spaces around `=` — Compose keeps them as part of the key/value"));
        }
        let key = k.trim();
        if !valid_key(key) {
            d.push(Diagnostic::error(i, "DE003", format!("`{key}` is not a valid variable name")));
        }
        let vt = v.trim();
        if (vt.starts_with('"') && !vt.ends_with('"')) || (vt.starts_with('\'') && !vt.ends_with('\'')) || vt == "\"" || vt == "'" {
            d.push(Diagnostic::warn(i, "DE004", "unterminated quote"));
        }
        if let Some(prev) = seen.insert(key.to_string(), i) {
            d.push(Diagnostic::warn(i, "DE005", format!("`{key}` is already set on line {} — the last one wins", prev + 1)));
        }
    }
    d
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn parse_and_lint() {
        let m = parse("A=1\nexport B=\"two\"\n# c\nC=x # note\n");
        assert_eq!(m["A"], "1");
        assert_eq!(m["B"], "two");
        assert_eq!(m["C"], "x");
        let lines: Vec<String> = "A=1\nA =2\n1BAD=3\nnoequals\nQ=\"open".lines().map(String::from).collect();
        let codes: Vec<_> = lint(&lines).iter().map(|d| d.code).collect();
        assert!(codes.contains(&"DE002") && codes.contains(&"DE003") && codes.contains(&"DE001") && codes.contains(&"DE004") && codes.contains(&"DE005"), "{codes:?}");
    }
}
