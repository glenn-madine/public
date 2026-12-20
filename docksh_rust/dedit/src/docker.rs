//! Thin wrappers around the `docker` CLI.

use std::path::Path;
use std::process::{Child, Command, Stdio};

fn docker() -> Command {
    let mut c = Command::new("docker");
    c.stdin(Stdio::null());
    c
}

fn run(args: &[&str]) -> Result<String, String> {
    let out = docker().args(args).output().map_err(|e| format!("cannot run docker: {e}"))?;
    if out.status.success() {
        Ok(String::from_utf8_lossy(&out.stdout).into_owned())
    } else {
        let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
        Err(if err.is_empty() { format!("docker {} failed", args.join(" ")) } else { err })
    }
}

fn lines(s: String) -> Vec<String> {
    s.lines().map(|l| l.trim().to_string()).filter(|l| !l.is_empty()).collect()
}

/// Local images as `repo:tag` (dangling images skipped).
pub fn images() -> Result<Vec<String>, String> {
    let mut v: Vec<String> = lines(run(&["images", "--format", "{{.Repository}}:{{.Tag}}"])?)
        .into_iter()
        .filter(|s| !s.contains("<none>"))
        .collect();
    v.sort();
    v.dedup();
    Ok(v)
}

pub fn volumes() -> Result<Vec<String>, String> {
    Ok(lines(run(&["volume", "ls", "--format", "{{.Name}}"])?))
}

pub fn networks() -> Result<Vec<String>, String> {
    Ok(lines(run(&["network", "ls", "--format", "{{.Name}}"])?))
}

pub struct ImageInfo {
    pub size: u64,
    pub created: String,
    pub platform: String,
    pub repo_digests: Vec<String>,
}

pub fn inspect_image(image: &str) -> Result<ImageInfo, String> {
    let out = run(&[
        "image",
        "inspect",
        "--format",
        "{{.Size}}|{{.Created}}|{{.Os}}/{{.Architecture}}|{{join .RepoDigests \",\"}}",
        image,
    ])?;
    let line = out.lines().next().unwrap_or("");
    let parts: Vec<&str> = line.splitn(4, '|').collect();
    if parts.len() < 4 {
        return Err(format!("unexpected inspect output: {line}"));
    }
    Ok(ImageInfo {
        size: parts[0].parse().unwrap_or(0),
        created: parts[1].chars().take(19).collect::<String>().replace('T', " "),
        platform: parts[2].to_string(),
        repo_digests: parts[3].split(',').filter(|s| !s.is_empty()).map(String::from).collect(),
    })
}

/// The `sha256:...` digest a registry knows `image` by.
pub fn digest_for(image: &str, info: &ImageInfo) -> Option<String> {
    let repo = image.split('@').next().unwrap_or(image);
    let repo = match repo.rsplit_once(':') {
        Some((r, t)) if !t.contains('/') => r,
        _ => repo,
    };
    let short = |s: &str| s.trim_start_matches("docker.io/").trim_start_matches("library/").to_string();
    info.repo_digests
        .iter()
        .find(|d| d.split('@').next().map(short) == Some(short(repo)))
        .or_else(|| info.repo_digests.first())
        .and_then(|d| d.split_once('@').map(|(_, dg)| dg.to_string()))
}

pub fn pull(image: &str) -> Result<(), String> {
    run(&["pull", "-q", image]).map(|_| ())
}

/// Layer history, newest first: (size, created_by).
pub fn history(image: &str) -> Result<Vec<(String, String)>, String> {
    let out = run(&["history", "--no-trunc", "--format", "{{.Size}}\t{{.CreatedBy}}", image])?;
    Ok(out
        .lines()
        .filter_map(|l| l.split_once('\t').map(|(a, b)| (a.trim().to_string(), b.trim().to_string())))
        .collect())
}

pub fn cp(from: &str, to: &str) -> Result<(), String> {
    run(&["cp", from, to]).map(|_| ())
}

/// Copy out of a container, following a symlink at `from` (`docker cp -L`),
/// so a linked config file arrives as its contents, not as a link.
pub fn cp_follow(from: &str, to: &str) -> Result<(), String> {
    run(&["cp", "-L", from, to]).map(|_| ())
}

/// The path `path` really refers to inside the container, with symlinks
/// resolved (`readlink -f`, run directly, no shell needed). None if the
/// container has no `readlink` or the path can't be resolved.
pub fn resolve_path(container: &str, path: &str) -> Option<String> {
    let out = run(&["exec", container, "readlink", "-f", path]).ok()?;
    let p = out.trim();
    p.starts_with('/').then(|| p.to_string())
}

pub fn exec_sh(container: &str, cmd: &str) -> Result<String, String> {
    run(&["exec", container, "sh", "-c", cmd])
}

pub fn spawn(args: &[String], cwd: Option<&Path>) -> Result<Child, String> {
    let mut c = docker();
    c.args(args).stdout(Stdio::piped()).stderr(Stdio::piped());
    if let Some(d) = cwd {
        c.current_dir(d);
    }
    c.env("BUILDKIT_PROGRESS", "plain");
    c.spawn().map_err(|e| format!("cannot run docker: {e}"))
}

pub fn human_size(n: u64) -> String {
    let f = n as f64;
    if f >= 1e9 {
        format!("{:.2} GB", f / 1e9)
    } else if f >= 1e6 {
        format!("{:.1} MB", f / 1e6)
    } else if f >= 1e3 {
        format!("{:.1} kB", f / 1e3)
    } else {
        format!("{n} B")
    }
}
