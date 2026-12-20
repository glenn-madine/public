# Wiring `EDIT` (and `LINT`) into Docker Shell

Put `dedit.exe` next to `docksh.exe` (or anywhere on PATH) and add two built-ins.
`dedit` takes over the console while it runs and restores it on exit, so the
REPL just waits for the child process.

```rust
use std::path::PathBuf;
use std::process::Command;

/// Locate dedit: next to docksh first, then PATH.
fn find_dedit() -> Option<PathBuf> {
    let name = if cfg!(windows) { "dedit.exe" } else { "dedit" };
    if let Ok(me) = std::env::current_exe() {
        let p = me.with_file_name(name);
        if p.is_file() {
            return Some(p);
        }
    }
    std::env::var_os("PATH").and_then(|paths| {
        std::env::split_paths(&paths).map(|d| d.join(name)).find(|p| p.is_file())
    })
}

/// EDIT [file | container:/path] [--reload "cmd"] [--line N]
/// LINT [file]
fn builtin_dedit(args: &[String], lint: bool) -> Result<(), String> {
    let exe = find_dedit().ok_or("dedit not found - put dedit.exe next to docksh.exe or on PATH")?;
    let mut cmd = Command::new(exe);
    if lint {
        cmd.arg("--lint");
    }
    // If your line editor leaves the terminal in raw mode between prompts,
    // call crossterm::terminal::disable_raw_mode() here first.
    let status = cmd.args(args).status().map_err(|e| format!("EDIT: {e}"))?;
    if !status.success() && !lint {
        return Err(format!("EDIT: dedit exited with {status}"));
    }
    Ok(())
}
```

In the dispatcher, next to the other DOS-style built-ins (the match is
case-insensitive, like `DIR` / `COPY`):

```rust
match verb.to_ascii_uppercase().as_str() {
    "EDIT" | "E"  => builtin_dedit(&rest, false),
    "LINT"        => builtin_dedit(&rest, true),
    // ...existing built-ins...
    _ => forward_to_docker(line),
}
```

Add to `HELP`:

```
EDIT [file|ctr:/path]   Docker-aware editor (F1 inside for keys)
LINT [file]             Lint a Dockerfile / compose file / .env
```

Ideas that tie in with what Docker Shell already has:

* `NEW`: after scaffolding, open the generated Dockerfile with
  `builtin_dedit(&[path], false)`.
* Container tab-completion: if docksh already completes container names, also
  complete `EDIT <container>:` and then paths inside it via
  `docker exec <c> ls -p <dir>`.
