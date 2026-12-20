# dedit — Docker-aware editor for Docker Shell

`dedit` is a terminal text editor that understands Dockerfiles, Compose files,
`.env` and `.dockerignore`, and also highlights shell scripts and other YAML files. It runs on its own or from Docker Shell's `EDIT` command.

```
dedit                                  # opens ./Dockerfile or ./compose.yaml (new Dockerfile if neither)
dedit compose.yaml:42                  # open at line 42
dedit web:/etc/nginx/nginx.conf --reload "nginx -s reload"
dedit --lint Dockerfile                # CI-style output, exit 1 on errors
```

## Build

```
cargo build --release        # ..\target\release\dedit.exe
```

dedit lives in the `dedit` subfolder of docksh_rust and is a member of the Docker Shell
workspace, so building here or in docksh_rust uses docksh_rust's release profile,
Cargo.lock and target folder, and `cargo build --release` in docksh_rust builds both programs.

Rust 2021. Dependencies are crossterm (terminal), serde_yaml (compose parsing),
regex and unicode-width (screen width of characters); clipboard-win is used on Windows only. No Docker SDK is needed: everything
goes through the `docker` CLI on PATH.

## What makes it Docker-aware

| Feature | Key |
|---|---|
| Highlighting that knows instructions, `\`/`` ` `` continuations, `# escape=`, heredocs, `${VAR}` | — |
| Live lint (about 40 rules) with gutter marks **E/W/i**; the message for the cursor line shows in the status bar | F2 list, F4 next |
| Completion: instructions, per-instruction flags (`--mount=type=cache…`), local images, stage names, `AS`, compose keys, services in `depends_on`, networks and volumes from the daemon, `${VARS}` from `.env` | Ctrl+Space / Ctrl+N |
| Pin `FROM nginx:1.27` → `nginx:1.27@sha256:…` (offers to pull if missing) | Ctrl+P |
| Image info: size, platform, created, digest | F7 |
| `docker build` with a live log panel; build errors jump to the Dockerfile line | F5 (Shift+F5 = pick `--target`) |
| **Layer gutter**: size from `docker history` and **C**ached/**B**uilt/FAILED for every instruction | F6 toggles |
| Compose: `docker compose config` validation | F5 |
| `${VAR}` under the cursor shows what it resolves to (from `.env` and the environment, including `:-` / `:?` defaults) | — |
| Edit a file inside a running container: `docker cp` out, then back in on every save, plus an optional reload command | `name:/path` |

### Other file types

| Type | Recognised by | Highlighting |
|---|---|---|
| Shell script | `.sh` `.bash` `.zsh` `.ksh` `.ash` `.dash`, start-up files (`.bashrc`, `.profile`, `.zshrc`…), or a `#!` line for sh/bash/zsh/ksh/dash/ash/busybox (also `#!/usr/bin/env bash`) | keywords (`if`/`then`/`fi`, `for`/`in`/`do`/`done`, `case`/`esac`, `[[ ]]`…) and built-ins where a command starts, `NAME=value`, function names, strings, `$VAR`/`${VAR}`/`$(…)`, flags, operators, comments, the `#!` line |
| YAML | any `.yml`/`.yaml` that isn't a Compose file (no top-level `services:`) — Kubernetes, GitHub Actions, Ansible… | same colours as Compose: keys, strings, numbers and `true`/`false`/`null`, `|`/`>` block markers, `&anchor`/`*alias`, `${VAR}`, comments |

`--kind shell` or `--kind yaml` forces the type (`--kind compose` still means Compose).
Neither type is linted, and Enter auto-indents after `key:` in YAML and after
`then`, `do`, `else` and `{` in shell scripts. Highlighting is line by line, so
heredoc bodies and quoted strings that span lines are coloured as ordinary script.

### Lint rules (highlights)

**Dockerfile:** unpinned or `:latest` base images; a global `ARG` used in a stage
without re-declaring it (the classic multi-stage bug); `FROM $X` with no
`ARG X`; `COPY --from=` with a typo'd stage; `apt-get` without `-y`, without
`--no-install-recommends`, without list cleanup, or `update` in its own RUN;
`apk add` without `--no-cache`; `pip` without `--no-cache-dir`; `sudo`;
`RUN cd`; `curl | sh`; `ADD` where `COPY` would do, or `ADD <url>` without
`--checksum`; secret-looking `ENV`/`ARG` names; shell-form `ENTRYPOINT`/`CMD`;
exec form with single quotes (invalid JSON, so it silently runs through a shell);
duplicate `CMD`/`ENTRYPOINT`; invalid `EXPOSE`; relative `WORKDIR`; 3 or more
consecutive `RUN`s; final stage running as root; `COPY .` with no
`.dockerignore`; `MAINTAINER`; unknown instructions; unterminated heredocs.

**Compose:** YAML errors with the line number; obsolete `version`; unknown
`depends_on` services; host-port clashes across services; undeclared named
volumes and networks; duplicate `container_name`; missing build context,
Dockerfile or `env_file`; invalid `restart`; unknown service keys; tab
indentation; unset `${VARS}` (an error for `${X:?}`).

**.env:** bad keys, spaces around `=`, unterminated quotes, duplicates.

## Editing keys

Ctrl+S save · Ctrl+O save as · Ctrl+Q / F10 quit · Ctrl+Z / Ctrl+Y undo/redo ·
Ctrl+C / X / V (whole line when nothing is selected) · Shift+arrows select ·
Ctrl+A select all · Ctrl+F find · F3 / Shift+F3 next/prev · Ctrl+R replace all ·
Ctrl+G go to line · Ctrl+D duplicate line · Ctrl+K delete line ·
Alt+Up/Down move line · Ctrl+/ toggle `#` comment · Tab / Shift+Tab indent ·
mouse click, drag and wheel (`--no-mouse` turns mouse capture off).

The editor keeps CRLF/LF line endings as it found them, and auto-indents: after a trailing `\` it indents the continuation, and when the
continuation ends it goes back to column 0. In YAML it indents after `key:`.
Pasted text is never auto-indented.

## Files and saving

* **Encoding is kept.** UTF-8 files are saved as UTF-8, with their byte-order mark if
  they had one. A file that isn't valid UTF-8 is opened as Windows-1252 (the status bar
  says so) and saved back in Windows-1252, so every byte you didn't edit stays the same.
  If you type a character Windows-1252 can't hold, Ctrl+S asks before switching the
  file to UTF-8.
* **Saves can't leave a half-written file.** dedit writes a temporary file in the same
  folder, then renames it over the original. It writes in place instead when the file
  is a symlink or hard link (so the link survives), or when the folder or a lock
  doesn't allow the rename.
* **Symlinks in containers** are followed: `dedit web:/etc/nginx/sites-enabled/default`
  edits the file the link points to (found with `readlink -f` in the container) and
  saves back to it, leaving the link alone.
* **Control characters and wide characters** display safely: control bytes show as
  `^X` (ESC as `^[`) rather than being sent to the terminal, and CJK and emoji take
  two columns. Build output is cleaned the same way.
* The screen is redrawn only when something changes, and keystrokes that arrive
  together (a paste typed into Windows Terminal) are handled before the next redraw.
* Undo keeps up to 500 steps or 64 MB of history, whichever comes first.

## Notes

* F5 saves first, then builds with the Dockerfile's folder as context and tags
  the image `dedit/<folder>:dev`. Projects on mapped drives and UNC paths
  (`\\server\share`) work.
* Find (Ctrl+F) and Replace all (Ctrl+R) both ignore case. After a replace, F3
  still searches for the text you replaced.
* The layer gutter maps the **final stage's** `docker history` entries back to
  instructions by keyword, so treat sizes on unusual Dockerfiles as approximate.
  Cached/Built/time come from BuildKit's plain progress output and cover every stage.
* Build results are cleared when you add or remove lines, since the line numbers
  no longer match.
* Container editing writes the file with `docker cp`, which gives it root
  ownership in the container.
