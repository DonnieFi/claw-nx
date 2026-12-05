# Agent Instructions

This project uses **bd** (beads) for issue tracking. Run `bd prime` for full workflow context.

> **Architecture in one line:** Issues live in a local Dolt database
> (`.beads/dolt/`); cross-machine sync uses `bd dolt push/pull` (a
> git-compatible protocol), stored under `refs/dolt/data` on your git
> remote — separate from `refs/heads/*` where your code lives.
> `.beads/issues.jsonl` is a passive export, not the wire protocol.
>
> See [SYNC_CONCEPTS.md](https://github.com/gastownhall/beads/blob/main/docs/SYNC_CONCEPTS.md)
> for the one-screen overview and anti-patterns (don't treat JSONL as the
> source of truth; don't `bd import` during normal operation; don't
> reach for third-party Dolt hosting before trying the default).

## Quick Reference

```bash
bd ready              # Find available work
bd show <id>          # View issue details
bd update <id> --claim  # Claim work atomically
bd close <id>         # Complete work
bd dolt push          # Push beads data to remote
```

## Non-Interactive Shell Commands

**ALWAYS use non-interactive flags** with file operations to avoid hanging on confirmation prompts.

Shell commands like `cp`, `mv`, and `rm` may be aliased to include `-i` (interactive) mode on some systems, causing the agent to hang indefinitely waiting for y/n input.

**Use these forms instead:**
```bash
# Force overwrite without prompting
cp -f source dest           # NOT: cp source dest
mv -f source dest           # NOT: mv source dest
rm -f file                  # NOT: rm file

# For recursive operations
rm -rf directory            # NOT: rm -r directory
cp -rf source dest          # NOT: cp -r source dest
```

**Other commands that may prompt:**
- `scp` - use `-o BatchMode=yes` for non-interactive
- `ssh` - use `-o BatchMode=yes` to fail instead of prompting
- `apt-get` - use `-y` flag
- `brew` - use `HOMEBREW_NO_AUTO_UPDATE=1` env var

## Project: claw-nx

OpenClaw + QNX 8.0 for a home lab. QNX owns local device coordination, rule evaluation and monotonic
deadlines; OpenClaw owns language, memory and external services. QNX is not Linux — read the docs
below before writing platform code, and prefer a command you ran over a pattern you remember.

**Status (2026-12-05): Core contracts (`protocol/v1/`), pure C99 rule engine (`engine/`), QNX 8.0 QEMU runtime (`/dev/clawx` resmgr daemon `qnx/daemon/`, `qnx6` durable outbox `qnx/outbox/`, adapters `qnx/ingress/`, `qnx/buoy/`, `qnx/light/`, `qnx/weather_ingress/`, 7-scenario fault matrix `qnx/harness/`, `12/12` `x86_64`/`aarch64le` QNX SDP 8.0 builds), physical device slice (ESP8266EX + DHT22 `.4`, Office Claw Buoy `.5`, standalone `ha_local` `.15`, local slice gate `.16`), QNX bonus docs (`.22`, `.23`), live OpenClaw plugin + offline zero-CDN Control Tower Console + unified deterministic QNX → `openclaw/bernie` Discord/HA 3x red flash escalation (`bridge/`, `11/11` consolidated tests, `84.15%` line coverage; `54/54` total host suites), full physical hot-air dry run (`docs/openclaw-live-trace.md`), and storyboard (`docs/storyboard.md`, `.19`, `.27`) are implemented and verified (`25` leaf beads closed). Only the final demo video + reproducible bundle (`claw-nx-pxl.9`) and reviewed Devpost submission (`claw-nx-pxl.20`) remain open.** Do not describe planned behaviour as implemented, and do not close a bead whose acceptance criteria need a running target, finished video, or submission receipt.

### Documentation map

| Doc | Use it for |
| --- | --- |
| [docs/qnx-guide.md](docs/qnx-guide.md) | Operating QNX: targets, apk, build routes, porting, hardware, images, agents on target |
| [docs/qnx-code.md](docs/qnx-code.md) | Code patterns: resmgr/pulses/timers, libcamapi, Screen+EGL, real QNX patches, APKBUILD anatomy |
| [docs/architecture.md](docs/architecture.md) | Ownership, alert lifecycle, contracts, evidence limits |
| `README.md` | Product framing and hackathon scope |

### Skills to load

Task tracking: `beads`, vendored at `.agents/skills/beads/SKILL.md`.

QNX work (everything under epic `claw-nx-pxl`, adopted in `claw-nx-pxl.24`): the
[qnx-agent-skills](https://github.com/qnx/qnx-agent-skills) pack. Load the router first, then one skill:

```text
qnx-porting (router — always read this first)
├── qnx-platform-facts      libc gaps, stack size, syscalls, macros, toolchain quirks
├── alpine-qnx-porting      APKBUILD adaptation, autotools/CMake/Meson walls
├── qnx-apk-packaging       port-to-PR workflow + validation gate
├── aports-patch-creation   patch content and mechanics (BusyBox patch, no fuzz)
├── qnx-port-reporting      after-action REPORT.md
└── skill-authoring         extending the set
```

Access: clone <https://github.com/qnx/qnx-agent-skills>, start the agent inside the clone, or run
`./setup.sh claude|codex|agents` if the client only scans a global directory. A read-only clone for
reference already exists at `/mnt/adata/opt/qnx-src/agent-skills`. Do not load the whole pack at once;
the router exists so the agent loads only the skill the task names.

The pack's universal rules bind work in this repo: prove claims with command output, never patch an
untested change, never `git push` or commit on a tree a human reviews, build natively on the target.

### Environment

- Target: QNX 8.0 x86_64 QEMU guest in an Ubuntu 24.04 container at `qnx/qemu`. `./qnx doctor|install|boot`.
- `qnx/qemu/var/home` is the container's `/root` (SDP, license, images) and is gitignored. Never edit or commit it.
- Guest network: `virbr0` `192.168.122.1/24`, DHCP `.10`–`.250`. Serial console is the launching terminal; leave with `Ctrl-A` then `x`.
- Pi 5 is the eventual hardware target. The VM cannot validate radios, GPIO, cameras or Buoys — say which target produced a result.

### Commands

```bash
bd ready                      # available work
bd show <id>; bd update <id> --claim; bd close <id>
cd qnx/qemu && ./qnx doctor   # host prerequisites
./qnx install                 # SDP, after dropping the installer in incoming/
./qnx boot                    # mkqnximage --run
python3 -m unittest discover -s protocol/v1 -v
make -C engine test
make -C qnx/ingress test
make -C qnx/buoy test
make -C qnx/light test
make -C qnx/outbox test
python3 -m unittest discover -s qnx/weather_ingress -v
npm --prefix bridge test
```

Run the host test suites above (and any QNX target checks once available) before closing a bead.

### QNX code conventions

- C99 or newer: QNX headers use `inline` and fail at `-std=c90`.
- Add `#if defined(__QNX__)` inside the file's existing platform branch, not as a parallel mechanism.
- Sockets link `-lsocket`, regex `-lregex`. Autotools may already do it — check before adding.
- `spawn` over `fork`; `poll`/`ionotify` over `epoll`; `timer_create` + `SIGEV_PULSE` over `timerfd`.
- Bound every blocking call, including frame waits and client replies.
- Never block a callback the driver owns (camera viewfinder, Screen event pump): copy and hand off.
- Rule evaluation never blocks on network, disk or logging.
- Log through `slog2` with a buffer per subsystem and event ids for correlation.

### Red lines

- Never commit `qnx/qemu/var/`, `incoming/*.run`, license keys, `.env`, or any credential.
- Never write a password into a tracked file (including `TARGET.md`); prefer SSH keys.
- Never hand-edit `.beads/` internals; use `bd`.
- Hardware and timing claims need measurement on the named target, labelled VM or Pi.

<!-- BEGIN BEADS INTEGRATION v:1 profile:minimal hash:970c3bf2 -->
## Beads Issue Tracker

This project uses **bd (beads)** for issue tracking. Run `bd prime` to see full workflow context and commands.

### Quick Reference

```bash
bd ready              # Find available work
bd show <id>          # View issue details
bd update <id> --claim  # Claim work
bd close <id>         # Complete work
```

### Rules

- Use `bd` for ALL task tracking — do NOT use TodoWrite, TaskCreate, or markdown TODO lists
- Run `bd prime` for detailed command reference and session close protocol
- Use `bd remember` for persistent knowledge — do NOT use MEMORY.md files

**Architecture in one line:** issues live in a local Dolt DB; sync uses `refs/dolt/data` on your git remote; `.beads/issues.jsonl` is a passive export. See https://github.com/gastownhall/beads/blob/main/docs/SYNC_CONCEPTS.md for details and anti-patterns.

## Agent Context Profiles

The managed Beads block is task-tracking guidance, not permission to override repository, user, or orchestrator instructions.

- **Conservative (default)**: Use `bd` for task tracking. Do not run git commits, git pushes, or Dolt remote sync unless explicitly asked. At handoff, report changed files, validation, and suggested next commands.
- **Minimal**: Keep tool instruction files as pointers to `bd prime`; use the same conservative git policy unless active instructions say otherwise.
- **Team-maintainer**: Only when the repository explicitly opts in, agents may close beads, run quality gates, commit, and push as part of session close. A current "do not commit" or "do not push" instruction still wins.

## Session Completion

This protocol applies when ending a Beads implementation workflow. It is subordinate to explicit user, repository, and orchestrator instructions.

1. **File issues for remaining work** - Create beads for anything that needs follow-up
2. **Run quality gates** (if code changed) - Tests, linters, builds
3. **Update issue status** - Close finished work, update in-progress items
4. **Handle git/sync by active profile**:
   ```bash
   # Conservative/minimal/default: report status and proposed commands; wait for approval.
   git status

   # Team-maintainer opt-in only, unless current instructions forbid it:
   git pull --rebase
   bd dolt push
   git push
   git status
   ```
5. **Hand off** - Summarize changes, validation, issue status, and any blocked sync/commit/push step

**Critical rules:**
- Explicit user or orchestrator instructions override this Beads block.
- Do not commit or push without clear authority from the active profile or the current user request.
- If a required sync or push is blocked, stop and report the exact command and error.
<!-- END BEADS INTEGRATION -->

<!-- BEGIN BEADS CODEX SETUP: generated by bd setup codex -->
## Beads Issue Tracker

Use Beads (`bd`) for durable task tracking in repositories that include it. Use the `beads` skill at `.agents/skills/beads/SKILL.md` (project install) or `~/.agents/skills/beads/SKILL.md` (global install) for Beads workflow guidance, then use the `bd` CLI for issue operations.

### Quick Reference

```bash
bd ready                # Find available work
bd show <id>            # View issue details
bd update <id> --claim  # Claim work
bd close <id>           # Complete work
bd prime                # Refresh Beads context
```

### Rules

- Use `bd` for all task tracking; do not create markdown TODO lists.
- Run `bd prime` when Beads context is missing or stale. Codex 0.129.0+ can load Beads context automatically through native hooks; use `/hooks` to inspect or toggle them.
- Keep persistent project memory in Beads via `bd remember`; do not create ad hoc memory files.

**Architecture in one line:** issues live in a local Dolt DB; sync uses `refs/dolt/data` on your git remote; `.beads/issues.jsonl` is a passive export. See https://github.com/gastownhall/beads/blob/main/docs/SYNC_CONCEPTS.md for details and anti-patterns.
<!-- END BEADS CODEX SETUP -->
