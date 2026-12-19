# RazOS Feature Audit & Gap Analysis

**Date:** Tue Dec 15 2026  
**Purpose:** Identify current state, gaps, and next-feature priorities for the RazOS hobby OS

---

## 1. Syscall API — Complete (0–42)

All 43 syscalls (numbers 0–42) are defined in `src/libs/syscall/syscall.h` and dispatched in `src/kernel/arch/i686/isr.c`.

| # | Name | Status | Notes |
|---|------|--------|-------|
| 0 | SYS_EXIT | ✅ Implemented | Kernel exit or halt |
| 1 | SYS_WRITE | ✅ Implemented | VFS-backed, chunked + copy_from_user |
| 2 | SYS_GET_TICKS | ✅ Implemented | Scheduler_GetTicks() |
| 3 | SYS_YIELD | ✅ Implemented | Cooperative; usb_poll_hid() |
| 4 | SYS_READ | ✅ Implemented | VFS-backed, chunked + copy_to_user |
| 5 | SYS_OPEN | ✅ Implemented | FAT/VFS open |
| 6 | SYS_CLOSE | ✅ Implemented | VFS_Close |
| 7 | SYS_EXEC | ✅ Implemented | ELF load, ReplaceCurrent+stack |
| 8 | SYS_GETPID | ✅ Implemented | Scheduler_GetPid() |
| 9 | SYS_SLEEP | ✅ Implemented | Scheduler_SleepTicks |
| 10 | SYS_SPAWN | ✅ Implemented | New task, FD inherit, stack map |
| 11 | SYS_WAITPID | ✅ Implemented | Scheduler_WaitPid + WNOHANG |
| 12 | SYS_READDIR | ✅ Implemented | VFS_Readdir + copy_to_user |
| 13 | SYS_MEMINFO | ✅ Implemented | PMM frame counts |
| 14 | SYS_GETPPID | ✅ Implemented | Scheduler_GetPPid() |
| 15 | SYS_KILL | ✅ Implemented | Scheduler_SendSignal |
| 16 | SYS_PS | ✅ Implemented | Scheduler_ListProcs |
| 17 | SYS_LSEEK | ✅ Implemented | VFS_Lseek |
| 18 | SYS_STAT | ✅ Implemented | VFS_Stat + copy_to_user |
| 19 | SYS_FSTAT | ✅ Implemented | VFS_Fstat + copy_to_user |
| 20 | SYS_GETCWD | ✅ Implemented | VFS_GetCwd + copy_to_user |
| 21 | SYS_CHDIR | ✅ Implemented | VFS_Chdir |
| 22 | SYS_UNLINK | ✅ Implemented | VFS_Unlink |
| 23 | SYS_MKDIR | ✅ Implemented | VFS_Mkdir |
| 24 | SYS_RMDIR | ✅ Implemented | VFS_Rmdir |
| 25 | SYS_RENAME | ✅ Implemented | VFS_Rename |
| 26 | SYS_TRUNCATE | ✅ Implemented | VFS_Truncate |
| 27 | SYS_FDREADDIR | ✅ Implemented | VFS_FdReaddir |
| 28 | SYS_DUP2 | ✅ Implemented | VFS_Dup2 (VFS refactor) |
| 29 | SYS_PIPE | ✅ Implemented | VFS_Pipe (VFS refactor) |
| 30 | SYS_SIGNAL | ✅ Implemented | Scheduler_SetSignalHandler |
| 31 | SYS_SIGRETURN | ✅ Implemented | Restore SigFrame |
| 32 | SYS_SIGPROCMASK | ✅ Implemented | Scheduler_SetSignalBlocked |
| 33 | SYS_IOCTL | ✅ Implemented | Termios + winsize on term fds; console fd 0 |
| 34 | SYS_BRK | ✅ Implemented | Scheduler_Brk |
| 35 | SYS_MOUSE | ✅ Implemented | mouse_poll(); fb mode filtering |
| 36 | SYS_PRESENT_FRAME | ✅ Implemented | VGA_present_frame |
| 37 | SYS_TERMINAL_SESSION | ✅ Implemented | VFS_MarkTerminalSession |
| 38 | SYS_FB_INFO | ✅ Implemented | fb_info() + copy_to_user |
| 39 | SYS_FB_ENABLE | ✅ Implemented | fb_enable() |
| 40 | SYS_FB_BLIT | ✅ Implemented | fb_blit() row-by-row |
| 41 | SYS_FB_TEXT | ✅ Implemented | fb_present_text() |
| 42 | SYS_INPUT_NEXT | ✅ Implemented | input_next() + copy_to_user |

**Gaps:** None in the syscall numbering. All 43 defined syscalls have dispatch handlers.

---

## 2. Evolving / In-Progress Work

| Feature | Status | Location |
|---------|--------|----------|
| **VFS refactor** (pipes, per-process FD tables) | In-progress, evolving | `src/kernel/hal/vfs.c`, `src/kernel/arch/i686/isr.c` |
| Terminal-session PTY line discipline | Partially implemented (ICANON/TECHO/TISIG on master writes) | `src/kernel/hal/vfs.c` |
| Full fault-safe `copyin`/`copyout` across all kernel/VFS/FS paths | Not yet present | Known limitation (doc) |
| USB beyond root hub | Enumeration only; no HID polling | `src/kernel/drivers/usb.c`, `pci.c` |
| Background job control in shell | ✅ Working | `src/userland/shell/shell.c` |

**Note:** The VFS refactor (pipe refcounting, per-slot FD tables) is present in the working tree but should be treated as evolving and tested before reliance.

---

## 3. Missing Subsystems

| Subsystem | Status | Comments |
|-----------|--------|----------|
| **Networking** | ❌ Not implemented | No socket layer, TCP/IP, or network drivers visible |
| **Audio** | ❌ Not implemented | No audio driver or DAC/PWM output |
| **Full VM isolation** | ❌ Identity-mapped shared model | No guard pages, no user `mmap`, fixed user heap via brk |
| **Hub USB devices** | ❌ Root hub only | No multi-port hub, no endpoint config, no HID polling |
| **ACPI** | ❌ Not probed | Early init only; no power management |
| **APM / RTC beyond PIT** | ❌ PIT only | 100 Hz timer for scheduler |

---

## 4. Userland / Shell Feature Gaps

| Feature | Availability | Notes |
|---------|-------------|-------|
| **Pipeline (`|`)** | ✅ Shell supports `| && ||` | Built-in to shell command parser |
| **I/O redirection (`>`, `>>`, `<`)** | ✅ Supported | Shell builtin support |
| **Background jobs (`&`)** | ✅ Supported | g_Jobs table + jobs/fg/wait builtins |
| **Environment variables** | ✅ Supported | PATH, HOME, PWD, export/unset, env builtin |
| **Command history** | ⚠️ HIST_MAX=16, not fully exercised | Present in shell struct |
| **Shell script (`sh`)** | ✅ Supported | cmd_sh runs script files |
| **Job control (SIGTSTP/SIGCONT)** | ⚠️ SIGSTOP/SIGTSTP task state exists but SIGCONT not fully wired | TaskState_STOPPED exists in scheduler |
| **Disk-backed user programs** | ✅ FAT + ELF loading | Non-fatal FAT init; programs in `/bin/` on image |
| **`ls -l` / detailed listing** | ⚠️ `cmd_stat` shows metadata | `cmd_ls` basic; no long format |
| **Tab completion** | ❌ Not implemented | Not in shell |
| **Command aliasing** | ❌ Not implemented | Not in shell |

**User programs available** (in `src/userland/`): arakio, cat, cp, date, echo, fbtest, grep, gui, head, hello, hexdump, libuser, ls, mico, pytest, shell, sleep, tail, tcc

---

## 5. Filesystem

| Aspect | Status |
|--------|--------|
| **FAT12/16/32 filesystem** | ✅ Implemented (`fs/fat.c`) |
| **ELF loading** | ✅ Implemented (`fs/elf.c`) |
| **VFS layer** | ✅ Implemented (`src/kernel/hal/vfs.c`) |
| **Per-process CWD** | ✅ Supported |
| **Device fds (0–4)** | ✅ stdin, stdout, stderr, debug, serial |
| **Mutation operations** (mkdir, rmdir, rename, truncate) | ✅ Implemented |
| **Known:** FAT init is non-fatal; kernel continues without disk FS | ⚠️ |

---

## 6. Memory Model

| Aspect | Status |
|--------|--------|
| **PMM** | ✅ 4 KiB frame bitmap, up to 256 MiB |
| **Paging** | ✅ 32 MiB identity map |
| **Per-process page dirs** | ✅ Clone/sharing kernel PDEs |
| **User heap (`brk`)** | ✅ SYS_BRK, bounds-checked [USER_HEAP_BASE, USER_HEAP_MAX] |
| **User stack** | ✅ Fixed 16 KiB per task |
| **No guard pages / no mmap** | ⚠️ Known limitation |
| **No full VMA/frame-ownership tracker** | ⚠️ Destroy walks user PDEs |

---

## 7. Input / Output

| Aspect | Status |
|--------|--------|
| **VGA text console** | ✅ 80×22 cells, into 1280×720 VBE mode |
| **GUI framebuffer** | ✅ SYS_FB_ENABLE/SYS_FB_BLIT/SYS_FB_TEXT |
| **Mouse input** | ✅ SYS_MOUSE, SyscallMouseEvent |
| **Unified input queue (SYS_INPUT_NEXT)** | ✅ InputEvent (KEY + MOUSE) |
| **Keyboard** | ✅ IRQ1 feeds stdin |
| **Serial (COM1)** | ✅ FD_SERIAL, fd 4 |
| **USB root hub** | ✅ Enumeration only; no HID polling |
| **Terminal sessions (PTY-like)** | ✅ Pipe pairs with winsize/termios |

---

## 8. Priorities for Next Features

### High Priority (foundational, low effort)

1. **Full `copyin`/`copyout` safety** — The codebase acknowledges this is not yet fault-safe across all kernel/VFS/FS paths. A systematic `copy_from_user`/`copy_to_user` wrapper (validating user-range + probing) would raise confidence in syscall reliability, especially for `read`/`write`/`open` paths.

2. **`SIGCONT` support** — The scheduler has `TASK_STATE_STOPPED` for SIGSTOP/SIGTSTP, but `SIGCONT` to resume is likely missing or untested. This is needed for proper job control (`fg`, `bg` in shell).

3. **`dup2`/`pipe` reliability** — These are marked "VFS refactor support" and are evolving. Test thoroughly before depending on pipeline redirection or background job FD inheritance.

### Medium Priority (usability)

4. **`sh` script execution** — The shell has a `sh` builtin but it's not fully exercised. Ensure script parsing, variable expansion, and builtin execution work end-to-end.

5. **`ls` long format / `stat` integration** — `cmd_ls` does basic listing; adding `stat`-based metadata (size, permissions) would make it match the documented 45+ builtin commands.

6. **Tab completion** — Low-effort UI polish; simplifies command entry, especially with many builtins.

### Lower Priority (subsystem expansion)

7. **Networking stack** — No network drivers or socket layer present. Would require PCI/E1000 or virtio-net driver, TCP/IP stack, and network syscalls.

8. **Audio output** — No DAC/PWM or audio driver. Could use speaker timer or VBE DAC, but requires hardware bring-up.

9. **Hub USB support** — Root hub is up; adding multi-port hub with device enumeration (keyboards, mice) would improve input usability.

10. **ACPI / power management** — Not probed. Low priority for a hobby OS unless laptop/standby targets emerge.

---

## 6. Summary Checklist

### ✅ Completed
- 43 syscalls (0–42) fully dispatched
- Core boot + shell GUI
- FAT + ELF loading
- ATA disk driver (non-fatal init)
- PIT-driven preemptive round-robin scheduler
- VGA text + GUI framebuffer
- Mouse input
- Signal handling (SIG_DFL/SIG_IGN)
- Pipes and terminal sessions
- Environment variables
- Background job control in shell

### 🟡 Evolving / Needs Testing
- VFS refactor (per-process FD tables, pipe refcounting)
- `dup2` / `pipe` reliability under concurrent access
- `SIGCONT` / stopped task resume
- `sh` script end-to-end execution

### ❌ Missing
- Full `copyin`/`copyout` fault safety
- Networking, audio
- Hub USB, ACPI
- Tab completion, `ls -l`

**Next step:** Pick one high-priority item (e.g., `copyin`/`copyout` wrapper or `SIGCONT`) and implement/test it against the existing test harness (`scripts/smoke_test.sh`).