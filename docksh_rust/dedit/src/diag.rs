//! Diagnostics shared by all linters.

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Debug)]
pub enum Severity {
    Info,
    Warning,
    Error,
}

impl Severity {
    pub fn label(self) -> &'static str {
        match self {
            Severity::Info => "info",
            Severity::Warning => "warning",
            Severity::Error => "error",
        }
    }
    pub fn mark(self) -> char {
        match self {
            Severity::Info => 'i',
            Severity::Warning => 'W',
            Severity::Error => 'E',
        }
    }
}

#[derive(Clone, Debug)]
pub struct Diagnostic {
    /// 0-based line index.
    pub line: usize,
    pub severity: Severity,
    pub code: &'static str,
    pub message: String,
}

impl Diagnostic {
    pub fn new(line: usize, severity: Severity, code: &'static str, message: impl Into<String>) -> Self {
        Diagnostic { line, severity, code, message: message.into() }
    }
    pub fn error(line: usize, code: &'static str, message: impl Into<String>) -> Self {
        Self::new(line, Severity::Error, code, message)
    }
    pub fn warn(line: usize, code: &'static str, message: impl Into<String>) -> Self {
        Self::new(line, Severity::Warning, code, message)
    }
    pub fn info(line: usize, code: &'static str, message: impl Into<String>) -> Self {
        Self::new(line, Severity::Info, code, message)
    }
}

/// Sort by line, then most severe first.
pub fn sort(diags: &mut [Diagnostic]) {
    diags.sort_by(|a, b| a.line.cmp(&b.line).then(b.severity.cmp(&a.severity)));
}

/// Shared image-reference check used by Dockerfile FROM and compose `image:`.
/// Returns (code, severity, message) when the reference is not pinned.
pub fn check_image_tag(image: &str) -> Option<(&'static str, String)> {
    let img = image.trim().trim_matches('"').trim_matches('\'');
    if img.is_empty() || img.contains('$') || img.eq_ignore_ascii_case("scratch") {
        return None;
    }
    if img.contains('@') {
        return None; // digest-pinned
    }
    let last = img.rsplit('/').next().unwrap_or(img);
    match last.split_once(':') {
        Some((_, "latest")) => Some(("DI001", format!("`{img}` uses :latest — pin a specific version for reproducible builds"))),
        Some(_) => None,
        None => Some(("DI002", format!("`{img}` has no tag (implicitly :latest) — pin a version"))),
    }
}
