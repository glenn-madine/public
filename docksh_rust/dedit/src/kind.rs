//! File-type detection.

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum FileKind {
    Dockerfile,
    Compose,
    DockerIgnore,
    Env,
    Shell,
    Yaml,
    Plain,
}

impl FileKind {
    pub fn name(self) -> &'static str {
        match self {
            FileKind::Dockerfile => "Dockerfile",
            FileKind::Compose => "Compose",
            FileKind::DockerIgnore => ".dockerignore",
            FileKind::Env => ".env",
            FileKind::Shell => "Shell",
            FileKind::Yaml => "YAML",
            FileKind::Plain => "Text",
        }
    }

    pub fn from_flag(s: &str) -> Option<FileKind> {
        match s.to_ascii_lowercase().as_str() {
            "dockerfile" | "docker" => Some(FileKind::Dockerfile),
            "compose" => Some(FileKind::Compose),
            "yaml" | "yml" => Some(FileKind::Yaml),
            "shell" | "sh" | "bash" => Some(FileKind::Shell),
            "dockerignore" | "ignore" => Some(FileKind::DockerIgnore),
            "env" => Some(FileKind::Env),
            "plain" | "text" | "txt" => Some(FileKind::Plain),
            _ => None,
        }
    }

    /// Indentation unit used by Tab / Shift+Tab.
    pub fn indent(self) -> &'static str {
        match self {
            FileKind::Compose | FileKind::Yaml => "  ",
            _ => "    ",
        }
    }
}

/// Detect from the file name (path separators of either style are fine).
pub fn detect(name: &str) -> FileKind {
    let base = name.rsplit(['/', '\\']).next().unwrap_or(name).to_ascii_lowercase();
    if base == "dockerfile"
        || base == "containerfile"
        || base.starts_with("dockerfile.")
        || base.ends_with(".dockerfile")
    {
        return FileKind::Dockerfile;
    }
    if base.ends_with(".dockerignore") || base == ".dockerignore" || base == ".containerignore" {
        return FileKind::DockerIgnore;
    }
    let yaml = base.ends_with(".yml") || base.ends_with(".yaml");
    if yaml && (base.starts_with("compose") || base.starts_with("docker-compose")) {
        return FileKind::Compose;
    }
    if yaml {
        return FileKind::Yaml;
    }
    if base == ".env" || base.starts_with(".env.") || base.ends_with(".env") {
        return FileKind::Env;
    }
    if SHELL_EXTENSIONS.iter().any(|e| base.ends_with(e)) || SHELL_RC_FILES.contains(&base.as_str()) {
        return FileKind::Shell;
    }
    FileKind::Plain
}

/// File-name endings that mean a shell script.
const SHELL_EXTENSIONS: &[&str] = &[".sh", ".bash", ".zsh", ".ksh", ".ash", ".dash"];

/// Shell start-up files, which have no extension.
const SHELL_RC_FILES: &[&str] = &[
    ".bashrc", ".bash_profile", ".bash_login", ".bash_logout", ".bash_aliases",
    ".profile", ".zshrc", ".zprofile", ".zshenv", ".kshrc",
];

/// Interpreters on a `#!` line that make a file a shell script.
const SHELLS: &[&str] = &["sh", "bash", "zsh", "ksh", "mksh", "dash", "ash", "busybox"];

/// True if `first` is a `#!` line for a shell: `#!/bin/sh`, `#!/usr/bin/env bash`,
/// `#!/bin/bash -e`.
fn shell_shebang(first: &str) -> bool {
    let Some(rest) = first.strip_prefix("#!") else { return false };
    let mut words = rest.split_whitespace();
    let Some(prog) = words.next() else { return false };
    let mut name = prog.rsplit('/').next().unwrap_or(prog);
    if name == "env" {
        // #!/usr/bin/env [-S] bash
        match words.find(|w| !w.starts_with('-')) {
            Some(w) => name = w.rsplit('/').next().unwrap_or(w),
            None => return false,
        }
    }
    SHELLS.contains(&name)
}

/// Content sniffing for files whose name told us nothing.
pub fn sniff(name: &str, lines: &[String]) -> FileKind {
    let k = detect(name);
    if k != FileKind::Plain && k != FileKind::Yaml {
        return k;
    }
    // A YAML file is a Compose file if it has a top-level `services:`.
    let yaml = k == FileKind::Yaml;
    if !yaml && lines.first().is_some_and(|l| shell_shebang(l.trim_end())) {
        return FileKind::Shell;
    }
    for l in lines.iter().take(200) {
        let t = l.trim();
        if t.is_empty() || t.starts_with('#') {
            continue;
        }
        if !yaml {
            let w = t.split_whitespace().next().unwrap_or("").to_ascii_uppercase();
            if w == "FROM" || w == "ARG" {
                return FileKind::Dockerfile;
            }
        }
        if yaml && l.starts_with("services:") {
            return FileKind::Compose;
        }
        if !yaml {
            break;
        }
    }
    if yaml {
        FileKind::Yaml
    } else {
        FileKind::Plain
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn names() {
        assert_eq!(detect("Dockerfile"), FileKind::Dockerfile);
        assert_eq!(detect(r"C:\proj\api.Dockerfile"), FileKind::Dockerfile);
        assert_eq!(detect("Dockerfile.dev"), FileKind::Dockerfile);
        assert_eq!(detect("compose.yaml"), FileKind::Compose);
        assert_eq!(detect("docker-compose.override.yml"), FileKind::Compose);
        assert_eq!(detect(".env.prod"), FileKind::Env);
        assert_eq!(detect(".dockerignore"), FileKind::DockerIgnore);
        assert_eq!(detect("nginx.conf"), FileKind::Plain);
        assert_eq!(detect("entrypoint.sh"), FileKind::Shell);
        assert_eq!(detect(r"C:\proj\build.BASH"), FileKind::Shell);
        assert_eq!(detect(".bashrc"), FileKind::Shell);
        assert_eq!(detect("config.yaml"), FileKind::Yaml);
        assert_eq!(detect(".github/workflows/ci.yml"), FileKind::Yaml);
    }

    #[test]
    fn sniffing() {
        let l = |v: &[&str]| v.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        assert_eq!(sniff("start", &l(&["#!/bin/sh", "echo hi"])), FileKind::Shell);
        assert_eq!(sniff("run", &l(&["#!/usr/bin/env bash"])), FileKind::Shell);
        assert_eq!(sniff("run", &l(&["#!/usr/bin/env -S bash -e"])), FileKind::Shell);
        assert_eq!(sniff("tool", &l(&["#!/usr/bin/env python3"])), FileKind::Plain);
        assert_eq!(sniff("stack.yml", &l(&["# app", "services:", "  web:"])), FileKind::Compose);
        assert_eq!(sniff("k8s.yaml", &l(&["apiVersion: v1", "kind: Pod"])), FileKind::Yaml);
        assert_eq!(FileKind::from_flag("yml"), Some(FileKind::Yaml));
        assert_eq!(FileKind::from_flag("bash"), Some(FileKind::Shell));
    }
}
