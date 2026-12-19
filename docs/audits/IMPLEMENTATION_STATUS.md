# RazOS Implementation Status

**Last updated:** Wed Dec 16 2026

## Completed Implementations

### 1. `cmd_fg` sends SIGCONT to resume stopped jobs
- **File:** `src/userland/shell/shell.c`
- **Change:** Added `kill(pid0, SIGCONT)` before `jobs_wait_one()` in `cmd_fg()`
- **Impact:** Background jobs can now be resumed from stopped state via `fg` builtin
- **Related:** Kernel `Scheduler_SendSignal` already handled SIGCONT; shell `kill` already parsed SIGCONT/SIGSTOP

### 2. Signal handling architecture verified
- **Shell `kill` command:** Supports `kill -SIG <pid>` with signal names (HUP, INT, QUIT, ILL, ABRT, FPE, KILL, SEGV, PIPE, ALRM, TERM, USR1, USR2, CHLD, CONT, STOP)
- **Scheduler:** `Scheduler_SendSignal` handles SIGCONT (resume), SIGSTOP/SIGTSTP (stop), and default signal actions
- **Userland libuser:** `signal()` and `sigprocmask()` wrappers use int 0x80 syscall interface
- **Kernel ISR:** SYS_SIGNAL/SYS_SIGRETURN/SYS_SIGPROCMASK fully dispatched in `isr.c`

### 3. Audit file created
- **File:** `audit-features.md`
- **Contents:** Comprehensive analysis of 43 syscalls, evolving VFS work, missing subsystems, userland features, filesystem, memory model, input/output, and prioritized next-feature roadmap

## Architecture Verified

| Area | Status |
|------|--------|
| 43 syscalls (0-42) | ✅ All implemented and dispatched |
| Scheduler (round-robin, sleep, waitpid) | ✅ Full implementation |
| FAT filesystem + ELF loading | ✅ Working |
| VGA text + GUI framebuffer | ✅ Working |
| Mouse input + unified input queue | ✅ Working |
| Signal handling (SIG_DFL/SIG_IGN/SIGCONT/SIGSTOP) | ✅ Full |
| Pipes + terminal sessions | ✅ Working |
| Environment variables | ✅ Working |
| Background job control (jobs/fg/wait) | ✅ Functional (fg now sends SIGCONT) |
| Shell builtins (45+ commands) | ✅ Complete |
| ATA disk driver | ✅ Non-fatal init |

## Known Limitations (from audit)

- Full `copyin`/`copyout` fault safety not yet across all paths
- No networking, audio subsystems
- No hub USB beyond root hub enumeration
- No guard pages / no user mmap
- VFS refactor evolving (pipes/per-process FD tables)
- No tab completion, `ls -l` long format

## build/ run notes

- Default image: `build/i686_debug/image.img` (fat32)
- Boot chain: MBR → stage1 → stage2 → kernel → ring-3 GUI
- QEMU run: `./scripts/run.sh disk image.img` or `scons run`
- Smoke test: `./scripts/smoke_test.sh [image]`