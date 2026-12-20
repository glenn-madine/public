//! Compose file lint, `.env` interpolation and structure helpers.

use crate::diag::{check_image_tag, Diagnostic};
use serde_yaml::Value;
use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};

pub const TOP_KEYS: &[&str] = &["services", "networks", "volumes", "configs", "secrets", "name", "include"];
pub const SERVICE_KEYS: &[&str] = &[
    "image", "build", "command", "entrypoint", "container_name", "hostname", "restart", "ports", "expose",
    "environment", "env_file", "volumes", "networks", "depends_on", "healthcheck", "labels", "logging",
    "deploy", "user", "working_dir", "cap_add", "cap_drop", "devices", "dns", "extra_hosts", "init",
    "platform", "privileged", "profiles", "pull_policy", "read_only", "secrets", "configs", "stop_signal",
    "stop_grace_period", "tmpfs", "ulimits", "network_mode", "tty", "stdin_open", "shm_size", "extends",
    "develop", "post_start", "pre_stop",
];
const RESTART: &[&str] = &["no", "always", "unless-stopped", "on-failure"];

/// A `${VAR}` / `$VAR` reference inside a line.
#[derive(Debug, Clone)]
pub struct VarRef {
    pub name: String,
    /// Char columns [start, end).
    pub start: usize,
    pub end: usize,
    /// `:-`, `-`, `:?`, `?`, `:+`, `+` or empty.
    pub modifier: String,
    pub default: String,
}

pub fn scan_vars(line: &str) -> Vec<VarRef> {
    let c: Vec<char> = line.chars().collect();
    let mut out = Vec::new();
    let mut i = 0;
    while i < c.len() {
        if c[i] != '$' || i + 1 >= c.len() {
            i += 1;
            continue;
        }
        if c[i + 1] == '$' {
            i += 2;
            continue;
        }
        if c[i + 1] == '{' {
            let Some(close) = c[i + 2..].iter().position(|&x| x == '}') else {
                i += 1;
                continue;
            };
            let inner: String = c[i + 2..i + 2 + close].iter().collect();
            let name_len = inner.chars().take_while(|ch| ch.is_ascii_alphanumeric() || *ch == '_').count();
            let name = inner[..name_len].to_string();
            let rest = &inner[name_len..];
            let modifier = [":-", ":?", ":+", "-", "?", "+"]
                .iter()
                .find(|m| rest.starts_with(**m))
                .copied()
                .unwrap_or("")
                .to_string();
            let default = rest[modifier.len()..].to_string();
            if !name.is_empty() {
                out.push(VarRef { name, start: i, end: i + 3 + close, modifier, default });
            }
            i += 3 + close;
        } else if c[i + 1].is_ascii_alphabetic() || c[i + 1] == '_' {
            let mut k = i + 1;
            while k < c.len() && (c[k].is_ascii_alphanumeric() || c[k] == '_') {
                k += 1;
            }
            out.push(VarRef { name: c[i + 1..k].iter().collect(), start: i, end: k, modifier: String::new(), default: String::new() });
            i = k;
        } else {
            i += 1;
        }
    }
    out
}

/// `.env` next to the compose file, overlaid by the process environment
/// (the process environment wins, as in `docker compose`).
pub fn load_env(path: Option<&Path>) -> HashMap<String, String> {
    let mut m = HashMap::new();
    if let Some(dir) = path.and_then(|p| p.parent()) {
        let dir = if dir.as_os_str().is_empty() { Path::new(".") } else { dir };
        if let Ok(t) = std::fs::read_to_string(dir.join(".env")) {
            m = crate::envfile::parse(&t);
        }
    }
    for (k, v) in std::env::vars() {
        m.insert(k, v);
    }
    m
}

/// Human description of what a reference resolves to.
pub fn describe(v: &VarRef, env: &HashMap<String, String>) -> String {
    let val = env.get(&v.name);
    let set = val.is_some();
    let nonempty = val.map(|s| !s.is_empty()).unwrap_or(false);
    match v.modifier.as_str() {
        ":-" if !nonempty => format!("${{{}}} → \"{}\" (default; variable unset/empty)", v.name, v.default),
        "-" if !set => format!("${{{}}} → \"{}\" (default; variable unset)", v.name, v.default),
        ":?" | "?" if !nonempty => format!("${{{}}} → ERROR: {}", v.name, if v.default.is_empty() { "required variable" } else { &v.default }),
        ":+" if nonempty => format!("${{{}}} → \"{}\" (alternate value)", v.name, v.default),
        "+" if set => format!("${{{}}} → \"{}\" (alternate value)", v.name, v.default),
        ":+" | "+" => format!("${{{}}} → \"\"", v.name),
        _ => match val {
            Some(s) => format!("${{{}}} → \"{}\"", v.name, s),
            None => format!("${{{}}} → (unset — expands to empty string)", v.name),
        },
    }
}

// ---------------------------------------------------------------------------
// Locating things in the source text (serde_yaml gives no spans for values).

pub struct Locator<'a> {
    lines: &'a [String],
}

fn indent_of(l: &str) -> usize {
    l.len() - l.trim_start().len()
}
fn is_meaningful(l: &str) -> bool {
    let t = l.trim();
    !t.is_empty() && !t.starts_with('#')
}
fn key_of(l: &str) -> Option<&str> {
    let t = l.trim_start().trim_start_matches("- ");
    let (k, _) = t.split_once(':')?;
    Some(k.trim().trim_matches('"').trim_matches('\''))
}

impl<'a> Locator<'a> {
    pub fn new(lines: &'a [String]) -> Self {
        Locator { lines }
    }

    pub fn top_key(&self, key: &str) -> Option<usize> {
        self.lines.iter().position(|l| indent_of(l) == 0 && key_of(l) == Some(key))
    }

    /// Line of `<name>:` directly under top-level `section:`.
    pub fn child(&self, section: &str, name: &str) -> Option<usize> {
        let s = self.top_key(section)?;
        let mut child_indent = None;
        for (i, l) in self.lines.iter().enumerate().skip(s + 1) {
            if !is_meaningful(l) {
                continue;
            }
            let ind = indent_of(l);
            if ind == 0 {
                break;
            }
            let ci = *child_indent.get_or_insert(ind);
            if ind == ci && key_of(l) == Some(name) {
                return Some(i);
            }
        }
        None
    }

    /// First line inside a service's block that contains `needle`
    /// (after the `key:` line if given). Falls back to the service line.
    pub fn in_service(&self, svc: &str, key: Option<&str>, needle: &str) -> usize {
        let Some(s) = self.child("services", svc) else { return 0 };
        let base = indent_of(&self.lines[s]);
        let mut in_key = key.is_none();
        let mut key_line = s;
        let mut attr_indent = None;
        for (i, l) in self.lines.iter().enumerate().skip(s + 1) {
            if !is_meaningful(l) {
                continue;
            }
            let ind = indent_of(l);
            if ind <= base {
                break;
            }
            let ai = *attr_indent.get_or_insert(ind);
            if ind == ai {
                if let Some(k) = key {
                    in_key = key_of(l) == Some(k);
                    if in_key {
                        key_line = i;
                        if needle.is_empty() || l.contains(needle) && l.trim_start().len() > k.len() + 1 && l.split_once(':').map(|x| x.1.contains(needle)).unwrap_or(false) {
                            return i;
                        }
                    }
                    continue;
                }
            }
            if in_key && !needle.is_empty() && l.contains(needle) {
                return i;
            }
        }
        key_line
    }

    pub fn service_line(&self, svc: &str) -> usize {
        self.child("services", svc).unwrap_or(0)
    }
}

/// Service names in document order (used for completion as well).
pub fn service_names(text: &str) -> Vec<String> {
    let Ok(v) = serde_yaml::from_str::<Value>(text) else { return Vec::new() };
    v.get("services")
        .and_then(Value::as_mapping)
        .map(|m| m.keys().filter_map(|k| k.as_str().map(String::from)).collect())
        .unwrap_or_default()
}

pub fn top_names(text: &str, section: &str) -> Vec<String> {
    let Ok(v) = serde_yaml::from_str::<Value>(text) else { return Vec::new() };
    v.get(section)
        .and_then(Value::as_mapping)
        .map(|m| m.keys().filter_map(|k| k.as_str().map(String::from)).collect())
        .unwrap_or_default()
}

fn str_list(v: &Value) -> Vec<String> {
    match v {
        Value::Sequence(s) => s.iter().filter_map(|x| x.as_str().map(String::from)).collect(),
        Value::Mapping(m) => m.keys().filter_map(|k| k.as_str().map(String::from)).collect(),
        Value::String(s) => vec![s.clone()],
        _ => Vec::new(),
    }
}

#[derive(Debug)]
struct Published {
    svc: String,
    ip: String,
    port: String,
    proto: String,
    raw: String,
}

fn parse_port(v: &Value, svc: &str) -> Option<Published> {
    match v {
        Value::String(s) => {
            let (spec, proto) = match s.rsplit_once('/') {
                Some((a, p)) => (a, p.to_string()),
                None => (s.as_str(), "tcp".to_string()),
            };
            // Split on ':' but IPv6 hosts are bracketed.
            let parts: Vec<&str> = if spec.starts_with('[') {
                let close = spec.find(']')?;
                let mut v = vec![&spec[..=close]];
                v.extend(spec[close + 1..].trim_start_matches(':').split(':'));
                v
            } else {
                spec.split(':').collect()
            };
            match parts.len() {
                2 if !parts[0].is_empty() => Some(Published { svc: svc.into(), ip: "*".into(), port: parts[0].into(), proto, raw: s.clone() }),
                3 if !parts[1].is_empty() => Some(Published { svc: svc.into(), ip: parts[0].into(), port: parts[1].into(), proto, raw: s.clone() }),
                _ => None,
            }
        }
        Value::Mapping(m) => {
            let published = m.get("published")?;
            let port = match published {
                Value::String(s) => s.clone(),
                Value::Number(n) => n.to_string(),
                _ => return None,
            };
            let ip = m.get("host_ip").and_then(Value::as_str).unwrap_or("*").to_string();
            let proto = m.get("protocol").and_then(Value::as_str).unwrap_or("tcp").to_string();
            Some(Published { svc: svc.into(), ip, raw: port.clone(), port, proto })
        }
        _ => None,
    }
}

fn is_named_volume(src: &str) -> bool {
    !src.is_empty()
        && !src.contains('/')
        && !src.contains('\\')
        && !src.starts_with('.')
        && !src.starts_with('~')
        && !src.contains('$')
        && !(src.len() == 1 && src.chars().all(|c| c.is_ascii_alphabetic()))
}

/// Split a short volume spec `src:dst[:mode]`, tolerating Windows drive letters.
fn volume_source(spec: &str) -> Option<String> {
    let parts: Vec<&str> = spec.split(':').collect();
    if parts.len() < 2 {
        return None; // anonymous volume
    }
    if parts[0].len() == 1 && parts[0].chars().all(|c| c.is_ascii_alphabetic()) && parts.len() >= 3 {
        return Some(format!("{}:{}", parts[0], parts[1]));
    }
    Some(parts[0].to_string())
}

fn resolve_rel(base: &Path, p: &str) -> PathBuf {
    let pb = PathBuf::from(p);
    if pb.is_absolute() {
        pb
    } else {
        base.join(pb)
    }
}

pub fn lint(lines: &[String], path: Option<&Path>) -> Vec<Diagnostic> {
    let text = lines.join("\n");
    let mut d = Vec::new();
    let env = load_env(path);

    // Interpolation (works even when the YAML is broken).
    for (i, l) in lines.iter().enumerate() {
        let code_part = match l.trim_start().starts_with('#') {
            true => continue,
            false => l.as_str(),
        };
        for v in scan_vars(code_part) {
            let val = env.get(&v.name);
            let nonempty = val.map(|s| !s.is_empty()).unwrap_or(false);
            match v.modifier.as_str() {
                ":?" | "?" if (v.modifier == ":?" && !nonempty) || (v.modifier == "?" && val.is_none()) => {
                    d.push(Diagnostic::error(i, "DC002", format!("required variable `{}` is not set — compose will refuse to start", v.name)));
                }
                "" if val.is_none() => {
                    d.push(Diagnostic::warn(i, "DC001", format!("`{}` is not set in .env or the environment — expands to an empty string", v.name)));
                }
                _ => {}
            }
        }
    }

    let doc: Value = match serde_yaml::from_str(&text) {
        Ok(v) => v,
        Err(e) => {
            let line = e.location().map(|l| l.line().saturating_sub(1)).unwrap_or(0);
            let msg = e.to_string();
            let msg = msg.split(" at line ").next().unwrap_or(&msg).to_string();
            d.push(Diagnostic::error(line, "DC010", format!("YAML: {msg}")));
            crate::diag::sort(&mut d);
            return d;
        }
    };
    if doc.is_null() {
        return d;
    }
    let loc = Locator::new(lines);
    let base_dir: Option<PathBuf> = path.and_then(|p| p.parent()).map(|p| if p.as_os_str().is_empty() { PathBuf::from(".") } else { p.to_path_buf() });

    if let Some(l) = loc.top_key("version") {
        d.push(Diagnostic::info(l, "DC011", "`version` is obsolete in Compose v2 and is ignored"));
    }
    for (i, l) in lines.iter().enumerate() {
        if l.contains('\t') && l.trim_start_matches(' ').starts_with('\t') {
            d.push(Diagnostic::error(i, "DC012", "tab used for indentation — YAML only allows spaces"));
        }
    }
    let Some(services) = doc.get("services").and_then(Value::as_mapping) else {
        if doc.get("include").is_none() {
            d.push(Diagnostic::error(0, "DC013", "no `services:` section"));
        }
        crate::diag::sort(&mut d);
        return d;
    };
    let names: HashSet<String> = services.keys().filter_map(|k| k.as_str().map(String::from)).collect();
    let top_networks: HashSet<String> = str_list(doc.get("networks").unwrap_or(&Value::Null)).into_iter().collect();
    let top_volumes: HashSet<String> = str_list(doc.get("volumes").unwrap_or(&Value::Null)).into_iter().collect();
    let mut ports: Vec<Published> = Vec::new();
    let mut container_names: HashMap<String, String> = HashMap::new();

    for (k, svc) in services {
        let Some(name) = k.as_str() else { continue };
        let sl = loc.service_line(name);
        let Some(svc) = svc.as_mapping() else {
            if !svc.is_null() {
                d.push(Diagnostic::error(sl, "DC020", format!("service `{name}` must be a mapping")));
            }
            continue;
        };
        let get = |key: &str| svc.get(key);

        let has_build = get("build").is_some();
        let has_extends = get("extends").is_some();
        match get("image").and_then(Value::as_str) {
            Some(img) if !has_build => {
                if let Some((code, msg)) = check_image_tag(img) {
                    d.push(Diagnostic::warn(loc.in_service(name, Some("image"), ""), code, msg));
                }
            }
            None if !has_build && !has_extends => {
                d.push(Diagnostic::error(sl, "DC021", format!("service `{name}` has neither `image` nor `build`")));
            }
            _ => {}
        }

        if let Some(dep) = get("depends_on") {
            for dname in str_list(dep) {
                if dname == name {
                    d.push(Diagnostic::error(loc.in_service(name, Some("depends_on"), &dname), "DC022", format!("`{name}` depends on itself")));
                } else if !names.contains(&dname) {
                    d.push(Diagnostic::error(loc.in_service(name, Some("depends_on"), &dname), "DC023", format!("depends_on: no service named `{dname}`")));
                }
            }
        }

        if let Some(Value::Sequence(ps)) = get("ports") {
            for p in ps {
                if let Some(pp) = parse_port(p, name) {
                    if let Some(other) = ports.iter().find(|o| {
                        o.port == pp.port && o.proto.eq_ignore_ascii_case(&pp.proto) && (o.ip == "*" || pp.ip == "*" || o.ip == pp.ip) && !pp.port.contains('$')
                    }) {
                        let msg = if other.svc == pp.svc {
                            format!("host port {} is published twice in `{name}`", pp.port)
                        } else {
                            format!("host port {} is also published by service `{}`", pp.port, other.svc)
                        };
                        d.push(Diagnostic::error(loc.in_service(name, Some("ports"), &pp.raw), "DC024", msg));
                    }
                    ports.push(pp);
                }
            }
        }

        if let Some(cn) = get("container_name").and_then(Value::as_str) {
            if let Some(other) = container_names.insert(cn.to_string(), name.to_string()) {
                d.push(Diagnostic::error(loc.in_service(name, Some("container_name"), ""), "DC025", format!("container_name `{cn}` is also used by `{other}`")));
            }
        }

        if let (Some(b), Some(base)) = (get("build"), base_dir.as_deref()) {
            let (ctx, dockerfile, inline) = match b {
                Value::String(s) => (s.clone(), "Dockerfile".to_string(), false),
                Value::Mapping(m) => (
                    m.get("context").and_then(Value::as_str).unwrap_or(".").to_string(),
                    m.get("dockerfile").and_then(Value::as_str).unwrap_or("Dockerfile").to_string(),
                    m.get("dockerfile_inline").is_some(),
                ),
                _ => (".".into(), "Dockerfile".into(), false),
            };
            let remote = ctx.contains("://") || ctx.starts_with("git@") || ctx.contains('$');
            if !remote {
                let cdir = resolve_rel(base, &ctx);
                if !cdir.is_dir() {
                    d.push(Diagnostic::warn(loc.in_service(name, Some("build"), ""), "DC026", format!("build context `{ctx}` not found")));
                } else if !inline && !dockerfile.contains('$') && !resolve_rel(&cdir, &dockerfile).is_file() {
                    d.push(Diagnostic::warn(loc.in_service(name, Some("build"), ""), "DC027", format!("`{dockerfile}` not found in build context `{ctx}`")));
                }
            }
        }

        if let Some(n) = get("networks") {
            for net in str_list(n) {
                if net != "default" && !top_networks.contains(&net) {
                    d.push(Diagnostic::error(loc.in_service(name, Some("networks"), &net), "DC028", format!("network `{net}` is not declared under top-level `networks:`")));
                }
            }
        }

        if let Some(Value::Sequence(vols)) = get("volumes") {
            for v in vols {
                let (src, raw) = match v {
                    Value::String(s) => (volume_source(s), s.clone()),
                    Value::Mapping(m) => {
                        let t = m.get("type").and_then(Value::as_str).unwrap_or("volume");
                        let s = m.get("source").and_then(Value::as_str).map(String::from);
                        if t != "volume" && t != "bind" {
                            continue;
                        }
                        (s.clone().map(|s| if t == "bind" && is_named_volume(&s) { format!("./{s}") } else { s }), s.unwrap_or_default())
                    }
                    _ => continue,
                };
                let Some(src) = src else { continue };
                if is_named_volume(&src) {
                    if !top_volumes.contains(&src) {
                        d.push(Diagnostic::error(loc.in_service(name, Some("volumes"), &raw), "DC029", format!("named volume `{src}` is not declared under top-level `volumes:`")));
                    }
                } else if let Some(base) = base_dir.as_deref() {
                    if !src.contains('$') && !src.starts_with('~') && !src.starts_with("/var/run/docker.sock") && !resolve_rel(base, &src).exists() {
                        let p = Path::new(&src);
                        if !p.is_absolute() {
                            d.push(Diagnostic::info(
                                loc.in_service(name, Some("volumes"), &raw),
                                "DC030",
                                format!("bind source `{src}` doesn't exist — Docker will create an empty directory"),
                            ));
                        }
                    }
                }
            }
        }

        if let (Some(ef), Some(base)) = (get("env_file"), base_dir.as_deref()) {
            let files: Vec<(String, bool)> = match ef {
                Value::String(s) => vec![(s.clone(), true)],
                Value::Sequence(s) => s
                    .iter()
                    .filter_map(|x| match x {
                        Value::String(s) => Some((s.clone(), true)),
                        Value::Mapping(m) => Some((
                            m.get("path").and_then(Value::as_str)?.to_string(),
                            m.get("required").and_then(Value::as_bool).unwrap_or(true),
                        )),
                        _ => None,
                    })
                    .collect(),
                _ => vec![],
            };
            for (f, required) in files {
                if required && !f.contains('$') && !resolve_rel(base, &f).is_file() {
                    d.push(Diagnostic::warn(loc.in_service(name, Some("env_file"), &f), "DC031", format!("env_file `{f}` not found")));
                }
            }
        }

        if let Some(r) = get("restart") {
            let rs = match r {
                Value::String(s) => s.clone(),
                Value::Bool(false) => "no".into(),
                other => format!("{other:?}"),
            };
            let base = rs.split(':').next().unwrap_or("");
            if !RESTART.contains(&base) || (base != "on-failure" && rs.contains(':')) {
                d.push(Diagnostic::error(loc.in_service(name, Some("restart"), ""), "DC032", format!("restart `{rs}` — expected no, always, unless-stopped or on-failure[:N]")));
            }
        }
        if get("privileged").and_then(Value::as_bool) == Some(true) {
            d.push(Diagnostic::info(loc.in_service(name, Some("privileged"), ""), "DC033", "privileged: true gives the container full access to the host"));
        }
        for key in svc.keys().filter_map(Value::as_str) {
            if !SERVICE_KEYS.contains(&key) && !key.starts_with("x-") && !["links", "external_links", "mem_limit", "cpus", "mem_reservation", "cpu_shares", "pid", "ipc", "sysctls", "security_opt", "isolation", "runtime", "group_add", "domainname", "mac_address", "annotations", "attach", "blkio_config", "cgroup", "cgroup_parent", "cpu_count", "cpu_percent", "cpu_period", "cpu_quota", "cpu_rt_runtime", "cpu_rt_period", "cpuset", "credential_spec", "device_cgroup_rules", "dns_opt", "dns_search", "env_from", "gpus", "label_file", "memswap_limit", "mem_swappiness", "models", "oom_kill_disable", "oom_score_adj", "pids_limit", "provider", "scale", "storage_opt", "use_api_socket", "userns_mode", "uts", "volumes_from"].contains(&key) {
                d.push(Diagnostic::warn(loc.in_service(name, Some(key), ""), "DC034", format!("unknown service key `{key}`")));
            }
        }
    }

    crate::diag::sort(&mut d);
    d
}

#[cfg(test)]
mod tests {
    use super::*;
    fn l(s: &str) -> Vec<String> {
        s.lines().map(String::from).collect()
    }
    #[test]
    fn vars() {
        let v = scan_vars("image: ${REG:-docker.io}/app:$TAG $$NOT ${REQ:?set it}");
        assert_eq!(v.len(), 3);
        assert_eq!(v[0].name, "REG");
        assert_eq!(v[0].modifier, ":-");
        assert_eq!(v[0].default, "docker.io");
        assert_eq!(v[1].name, "TAG");
        assert_eq!(v[2].modifier, ":?");
    }
    #[test]
    fn structure() {
        let src = "version: '3'\nservices:\n  web:\n    image: nginx\n    ports:\n      - \"8080:80\"\n    depends_on:\n      - dbb\n    networks: [front]\n    volumes:\n      - data:/var/lib\n    restart: sometimes\n  api:\n    ports:\n      - 8080:3000\n    colour: red\n";
        let d = lint(&l(src), None);
        let codes: Vec<_> = d.iter().map(|x| x.code).collect();
        for want in ["DC011", "DI002", "DC023", "DC028", "DC029", "DC032", "DC021", "DC024", "DC034"] {
            assert!(codes.contains(&want), "missing {want}: {codes:?}");
        }
        let dep = d.iter().find(|x| x.code == "DC023").unwrap();
        assert_eq!(dep.line, 7);
        let port = d.iter().find(|x| x.code == "DC024").unwrap();
        assert_eq!(port.line, 14);
    }
    #[test]
    fn yaml_error() {
        let d = lint(&l("services:\n  web:\n    image: [oops\n"), None);
        assert_eq!(d[0].code, "DC010");
    }
}
