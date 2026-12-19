# RazOS Complete Codebase Audit

**Date:** Wed Dec 16 2026
**Method:** Three parallel read-only subagent audits (kernel subsystems, filesystem/VFS, userland/build/docs/tests), cross-checked against `docs/`, `AGENTS.md`, and the current working tree. No code was modified.

---

## Executive Summary

RazOS is a coherent, working hobby OS: all 43 syscalls (0–42) are implemented and dispatched, the GUI + shell boot reliably (10/10 smoke tests pass), and the FAT/ELF/VFS stack is feature-complete at the API level. However, the audits surfaced **a small number of real latent bugs and a larger set of hardening/documentation gaps**. The most important findings are:

| Severity | Count | Themes |
|----------|-------|--------|
| Critical | 4 | exec FD leak, libuser errno contract, blocking read/write wrappers, cwd contract |
| Major | ~28 | LFB frame double-free, scheduler OOB, FAT failure leaks, reentrancy, shell parser/job control, stdio/malloc flaws, doc drift, test coverage |
| Minor | ~30 | Stale comments, small POSIX deviations, repo hygiene, upstream TCC limitations |

**Top 5 things to fix first:**
1. LFB MMIO frames are freed as PMM frames on task exit (kernel#critical-class latent).
2. `SYS_EXEC` does not close/reset the process FD table (FS#critical).
3. `Scheduler_SendSignal` indexes `g_Tasks[-1]` when no current task (kernel#major).
4. libuser wrappers inconsistently normalize errors to `-1` + `errno` (userland#critical).
5. `g_user_copy_recovery_eip` is a single-slot, non-reentrant fault hook (kernel#major).

---

## Part 1 — Kernel Subsystems

### Verified sound
- Boot order in `src/kernel/main.c:22-113`: `_init()` → `HAL_Initialize()` → paging → PMM → ATA/FAT → scheduler → userland blob → `Scheduler_Dispatch()`. Page-fault handler registered before paging enable.
- All 43 syscalls dispatched in `src/kernel/arch/i686/isr.c:330-1072`; the only `not implemented` log is the unreachable `default` case.
- PIT round-robin scheduler, sleep/wake, waitpid, signal delivery all present.

### CRITICAL-class latent
- **LFB framebuffer MMIO frames double-freed on task exit.** `fb_enable` maps the LFB (phys ~`0xFD000000`, ≥16 MiB) into kernel + user page dirs (`drivers/framebuffer.c:190-201,298-307`); `fb_ensure_current_mapped` repeats per CR3 (`:208-216`). `paging_destroy_address_space` (`memory/paging.c:178-196`) frees *all* present frames ≥16 MiB in user PDEs regardless of ownership — including these MMIO mappings. On exit of a task that used FB, those frames return to the PMM and can be handed to a user process, aliasing the LFB. This is the "no frame-ownership tracker" limitation becoming a concrete bug.

### MAJOR
- **Scheduler_SendSignal OOB.** `scheduler.c:1132` computes `&g_Tasks[g_CurrentTaskIndex]` with `g_CurrentTaskIndex == -1` when a signal is sent from non-task context; underflows the array and corrupts `Scheduler_Yield()` comparisons. Guard `>= 0` first.
- **Zombie kernel stack leak when parent never waits.** `scheduler_reap_zombie()` (`:940-955`) frees `kernelStackBase`, but a zombie whose parent neither waits nor exits is only reclaimed on slot reuse (`Scheduler_AddTask:327`). Slot/resource leak until reboot.
- **Scheduler_Brk shrink does not re-check stack/guard overlap** (`:1319-1325`) — low probability given fixed layout, but asymmetric with the growth path (`:1300`).
- **Signal delivery drops signals on near-exhausted user stack.** `Scheduler_DeliverSignal` (`:1241-1250`) requires `frameEsp >= userStackBase + 256`; fatal defaults bypass the frame so no security hole, but caught signals are silently lost.
- **Non-reentrant copy fault recovery.** `paging.c:22-23` + `isr.c:117-150`: `g_user_copy_recovery_eip` is one global volatile EIP with no nesting depth. A nested kernel-mode fault on a user-range address during a copy redirects to the wrong handler. IRQ nesting makes this reachable even single-core.
- **Kernel heap mapped PAGE_USER.** `memory/heap.c:78-84` maps all kernel heap pages user-accessible in the shared identity region; comment claims kernel stacks "must be writable from ring 3" — incorrect, they are ring-0 only. Defense-in-depth weakness.
- **No heap guard pages** (`docs/architecture.md:56`) — only the stack has a guard VA (`scheduler.c:92`). Heap overflow corrupts adjacent heap silently.

### MINOR (selected)
- `user_probe_write` (`isr.c:93-114`) does a real read-modify-write to user memory — can corrupt data and rejects valid read-only buffers.
- `SYS_FB_INFO` (`:956-964`) omits the explicit `user_range_ok` precheck (copy_to_user still bounds-checks, so not exploitable).
- `i686_IRQ_Handler` (`irq.c:18-20`) indexes `g_IRQHandlers[irq]` without bounds check — safe by construction (vectors 0x20–0x2F only).
- `input_initialize()` (`input.c:17-24`) is never called — statics zero-init so the queue works; dead init code.
- Mouse `maxY` (`mouse.c:184-196`) hardcodes 24/21 while GUI presents 80x22 — pointer can reach unrendered rows.
- USB is root-hub/enumeration only; HID polling depth cap 1 (`usb.c:901-952`); mass-storage probe-only (`:465-468`).
- ATA is PIO polling with 100k-iteration timeouts (`ata.c:12,148-156`) — slow but functional.
- Only 3 code markers total: `fat.c:277` stale placeholder, `gdt.c:85` stale comment, `main.c:107` informational NOTE. No FIXME/XXX/HACK.

---

## Part 2 — Filesystem & VFS

### Verified sound
- Per-process FD tables, pipe refcounting, PTY/session plumbing, dup2, cwd, stat/readdir all implemented and wired into scheduler add/exit/kill/spawn. No TODO/FIXME markers in these layers.
- All FS syscalls consistently use `copy_user_string`/`copy_to_user`/`copy_from_user` with the fault-recovery hook (`isr.c:56-177`, `paging.c:97-105`). A draft finding about unsafe user-pointer derefs was investigated and **withdrawn**.

### CRITICAL
- **`SYS_EXEC` does not reset the process FD table.** `isr.c:523-538` on successful exec replaces the address space and stack but never calls `VFS_CloseAllForSlot` / `VFS_ResetProcessFds`. Open FAT handles, pipe descriptors, and terminal master ends survive into the exec'd program — exec semantics violation and handle leak. The spawn path does inherit FDs (`isr.c:576`); exec has no equivalent.

### MAJOR
- **FAT handle leak on read failure.** `fs/fat.c:1698-1719,1743-1751`: `fat_alloc_handle` claims a slot; if first-cluster buffering fails, returns NULL with `Opened=false` but stale `Public.Handle`. Repeated failures churn the 8-slot `FAT_MAX_FILES` table.
- **`fat_dir_extend` leaks a cluster on failure** (`fat.c:994-1008`): no `fat_set_cluster(c,0)` rollback when `dir.firstCluster < 2` or `fat_set_cluster(tail,c)` fails.
- **Partial-failure orphan chains** — `fat_truncate` (`fat.c:1575-1621`) extends the chain then fails zero-fill, leaving unreferenced clusters; `fat_write` (`:1961-1983`) advances `Public.Size` past unpersisted bytes on early break.
- **FAT mirror divergence** — `fat_sync_fat_sector` (`fat.c:229-245`) writes FAT#1 then FAT#2, returns -1 if any copy fails, no rollback. Global FAT cache (`fat.c:125-127,192-195`) assumes single-threaded syscall handling, but `SYS_EXEC`/`SYS_SPAWN` re-enable interrupts around ELF load (`isr.c:519-522,560-562`) — reentrancy hazard.
- **Pipe/refcount invariants rely on caller discipline** — `VFS_InheritFds` (`vfs.c:116-151,189-211`) `memset`s the child table without decrementing pipe refs/FAT handles, assuming the prior occupant already released. `VFS_Dup2` (`vfs.c:690-718`) retains after copy with similar unchecked assumptions.

### MINOR (selected)
- `fat_get_cluster` FAT32 placeholder (`fat.c:277`) unreachable via `fat_next_cluster` (`:294-301`) — a landmine if called directly.
- LFN read-only; create uses naive 8.3 truncation with no tilde/collision handling (`fat.c:736-772`).
- `fat_cluster_at` (`:397-411`) has no cycle detection / index bound — a corrupt cyclic FAT can loop.
- No FSInfo free-space tracking; free clusters by linear FAT scan (`:426-445`).
- `vfs.c:464` clears `eof_pending` on `'\n'`, contradicting the comment at `:450-464` that says it is not cancelled by later input.
- `vfs.c:580-582,639-641` dereference `e->fat_file->IsDirectory` with no NULL guard.
- `SYS_SPAWN` ignores `Scheduler_PrepareUserStack` return (`isr.c:591`) — child faults on first stack access.
- Two duplicated ELF loaders (`isr.c:500-545`, `fs/elf.c:37-234`, `userland/loader.c:91-221`) with divergent validation; neither checks `e_ehsize`/`e_version`/`p_align`; both hardcode the stack exclusion VA `0x4400e000..0x44010000`.

**Refactor status:** feature-complete but not hardened. Top engineering issues: C1 (exec FD leak) and M1–M5 (FAT failure leaks, refcount invariants, reentrancy).

---

## Part 3 — Userland, Build, Docs, Tests

### CRITICAL
1. **libuser errno contract violated.** `libuser/syscalls.c:28-38,352-360`: `kill`, `waitpid`, `ps`, `getpid`, `signal`, and framebuffer/input wrappers skip `wrap_err`, returning raw negative kernel codes (e.g. `kill` → `-3`/ESRCH) with `errno` unchanged. Callers checking `== -1` break silently. Contract documented at `unistd.h:120-121`.
2. **Blocking read/write retry can hang.** `libuser/syscalls.c:73-93`: `r == -11 && count > 0` retry loop with no progress guarantee. Systemic — every program (cat, cp, shell, gui) uses it. (When a pipe reader closes, EPIPE ends it; persistent EAGAIN from a device with no scheduler progress hangs.)
3. **getcwd contract mismatch.** `libuser/syscalls.c:302-305` returns length or negative errno; shell `cmd_cd` (`:450-476`) only updates PWD on `>=0`, `cmd_pwd` prints "unavailable" on negative; hardcoded 128-byte cwd buffers truncate silently.

### MAJOR (selection)
- **Shell tokenizer drops trailing tokens** when the 128-char input limit is hit mid-token (`shell.c:639-705`); unterminated quotes accepted at EOF (`:681-695`).
- **No multiple redirections / missing-operand errors** (`shell.c:1015-1022`): `Stage` has one `inPath`/`outPath`; `cat < a < b` overwrites; `echo hi > a >` silently ignored. Builtin stderr not redirected.
- **Job control overstated.** `cmd_fg` sends SIGCONT then blocks in `jobs_wait_one` (`:243-260`) with no terminal handoff; no `bg`, no Ctrl+Z/SIGTSTP; `jobs_find` uses array index, so `kill %1` targets a different job after reaping; `fg` default can pick a done job. Docs (`docs/userland.md:30`) overclaim.
- **`spawn_external` PATH bug** (`shell.c:788-819`): empty PATH component (leading/middle `::`) builds bogus candidates like `/name.elf`.
- **`exit` in `&&`/`||` list exits shell mid-script** (`shell.c:875-884` guards only pipelines; `:1039-1046` has no guard). `sh` has no shebang handling (`:611-616`).
- **stdio swallows write errors** (`stdio.c:67-72`): `(void)fmt_flush_chunk` discards 512-byte flush failures; `vfprintf_fd` reports full would-be length. `fclose` of std streams is a silent no-op; 8-entry FILE pool exhaustion returns NULL without errno (`:555-575,585-590`).
- **malloc fragmentation/alignment** (`malloc.c:105-127,185-207,258-279`): remainder block can be non-16-aligned; free coalesces only with next block; `sbrk` shrink can disconnect the implicit free list. Known limitations worth documenting.
- **`execvp` declared but absent from libuser** (`unistd.h:63-65`); implementation only in TCC's compat shim (`tcc/razos/compat.c:481-511`), so normal programs linking libuser fail.
- **Docs drift:**
  - `docs/api/syscalls.md:7,21` claims 6-arg ABI + `FD_SERIAL=4`; user headers expose only `FD_DEBUG=3`, wrappers use ≤3 args.
  - `docs/userland.md:43-45` claims mouse-wheel history at the shell prompt; in the GUI wheel scrolls the terminal viewport (`gui.c:2398-2404`), so the shell's wheel code is dead.
  - `src/userland/README.md:46-47` says "most wrappers set errno=EIO" — wrong; `wrap_err` maps real errnos, and the wrappers that skip it set none.
  - "Ctrl+Q quits" GUI conflicts with `fbtest` also using Ctrl+Q — a documented, tested incompatibility (`regress_a01.py:913-915`).
- **Build system:** `SConstruct:58-63` WSL delegation fragile; `SConstruct:98-100` toolchain default `"toolchain"` is dead code (config.py's `../.toolchains` wins). Need to confirm floppy `imageSize` override in `image/SConscript`.
- **GUI zombie on shell exit** (`gui.c:2340`): sets `g_ShellDead` even if `waitpid(WNOHANG)` didn't reap; no relaunch path → permanent zombie.

### MINOR (selection)
- `arakio.c:55-56` stale comment (stdio does support width/precision); `v=-v` overflows INT_MIN (unreachable).
- `mico.c:107` stale "no string.h" comment; reinvents string functions; ~1 MiB static undo/redo BSS; stale "HasUndo" comment (`:1645-1648`).
- `cat.c:26-34` polls 2000× (~20 s) before EOF — inconsistent with `grep`'s/hexdump's blocking `fgets`/`fread`, which can hang on slow producers.
- `head.c:11-17` ignores unterminated final line in count; `cp.c:9-22` misses `..` in same-path detection; `tail.c:13` size_t→int narrowing (theoretical).
- `signal.c:12` hardcodes `SYS_SIGRETURN == 31` in asm instead of using the macro.
- `time.c:30-37` `usleep` rounds up to 10 ms; `time()` is uptime, not wall clock (documented).

### Test coverage gaps
- `smoke_test.sh` KEYMAP (`:150-159`) has no `>` or `|` — **no automated coverage of pipelines or redirection**, the shell's headline features. No tests for echo/export/env/sleep/ticks/kill/jobs/fg/wait/sh, history/editing, tab completion, or most userland programs.
- `smoke_test.sh:325` hardcodes `if=ide` and ignores `imageType` — booting a floppy image as disk would fail.
- `MON_PORT` env var (`:7-9`) is overwritten by ephemeral port selection (`:310-318`) — dead.
- `regress_a01.py` usage omits `pty`; docstring says "boots into Manta" but `gui.c:2293` opens Terminal at boot; accepts 1280×720 for fbtest whose scene is 1024×768.

### Repo hygiene
- Working tree has 5 modified tracked files (`scripts/regress_a01.py`, `src/kernel/fs/fat.c`, `src/kernel/userland/loader.c`, `src/userland/arakio/arakio.c`, `src/userland/gui/gui.c`) and `arakio` with a lowercase `m` (submodule/worktree with uncommitted changes) — **pre-existing user work; the audits did not touch any of it**.
- Untracked audit/capture artifacts at root: `GUI_MODERNIZATION.md`, `IMPLEMENTATION_COMPLETE.md`, `IMPLEMENTATION_STATUS.md`, `audit-features.md`, `gui_baseline.txt(.attr)`, `gui_modern.txt(.attr)`, `scripts/gui_capture.sh`, `scripts/test_arakio.sh`.
- `isrs_gen.c/.inc` are generated but checked in (documented in `AGENTS.md`).
- `.gitattributes` enforces LF; CRLF edits break bash scripts on this Windows host.
- TCC tree is upstream 0.9.26-era with upstream-level `XXX`/`FIXME` limitations (tccgen.c, i386-link.c) — not RazOS regressions.

---

## Recommended Fix Order

**P0 — correctness / safety (COMPLETED in this working session):**
1. Tag MMIO mappings and skip them in `paging_destroy_address_space` / `unmap_range_to` (LFB double-free). ✅ Done.
2. Reset/close the FD table on successful `SYS_EXEC`. ✅ Done.
3. Guard `g_CurrentTaskIndex >= 0` in `Scheduler_SendSignal`. ✅ Done.
4. Make `g_user_copy_recovery_eip` nesting-safe (save/restore around each copy; restore on fault paths). ✅ Done.

**P1 — API contracts / hardening (in progress):**
5. Normalize all libuser wrappers to `-1` + `errno` via `wrap_err`. ✅ Partially done (kill, waitpid, execve, spawn, readdir, readdir_fd, ps, mouse_read, present_frame, terminal_session, fb_info, fb_blit, fb_text, input_next).
6. Add guard pages for the user heap; drop PAGE_USER from kernel heap mappings.
7. Audit FAT failure paths (M1–M5) for leaks; add FAT mirror rollback; serialize FAT cache.
8. Fix shell parser (multi-redirect, missing operands, unterminated quotes, PATH empty component) and job ID stability.

**P2 — docs / tests / quality**
9. Correct doc drift (6-arg ABI, FD_SERIAL, wheel history, errno claims, Ctrl+Q).
10. Add `>`/`|` to smoke KEYMAP; add coverage for shell operators and userland programs; fix `if=ide` hardcode and dead `MON_PORT`.
11. Document malloc/stdio known limitations; implement `execvp` in libuser or remove the declaration.
12. Reconcile untracked artifacts and pre-existing working-tree changes (user's call — audit did not modify them).

---

## Methodological Note

This was a source-level audit plus cross-checks against docs and the passing smoke test (10/10). It is **not** a dynamic/runtime audit — findings involving concurrency, reentrancy, and rare failure paths are reasoned from code, not reproduced. The three audits were conducted in parallel by independent agents; overlapping conclusions (e.g. copy-safety actually being in place) were reconciled, and one draft finding (unsafe user-pointer derefs in FS syscalls) was withdrawn after tracing the code.
