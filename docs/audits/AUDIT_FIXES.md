# Audit Fixes — Implementation Log

**Date:** Sat Dec 19 2026
**Scope:** Fixes and features from `FULL_AUDIT.md` and `FUNDAMENTAL_AUDIT.md`. All changes are read-tested via build + smoke + regression.

---

## Batch 1 — P0 kernel correctness (earlier this session)

| Fix | File(s) | Change |
|---|---|---|
| LFB MMIO frame double-free | `memory/paging.h/.c`, `drivers/framebuffer.c` | Added `PAGE_MMIO` software PTE flag; framebuffer mapping uses it; page teardown/unmap skips those frames |
| `SYS_EXEC` FD leak | `arch/i686/isr.c` | Calls `VFS_ResetProcessFds(cur)` before replacing the image |
| Scheduler OOB | `scheduler/scheduler.c` | Guard `g_CurrentTaskIndex >= 0` in SIGSTOP/SIGTSTP self-check |
| Non-reentrant copy hook | `arch/i686/isr.c` | All six copy/probe functions save/restore `prevHook` on normal + fault paths |
| libuser errno contract | `libuser/syscalls.c` | `wrap_err` applied to kill, waitpid, execve, spawn, readdir, readdir_fd, ps, mouse_read, present_frame, terminal_session, fb_info, fb_blit, fb_text, input_next |

## Batch 2 — Shell missing features & test coverage

| Fix | File | Change |
|---|---|---|
| Stable job IDs | `userland/shell/shell.c` | `BgJob.id` + `g_NextJobId`; `jobs_find("%n")` matches by id; `jobs`/`fg` print id; `fg` never picks a done job |
| PATH empty component | `userland/shell/shell.c` | Empty component means current directory (no bogus `/name.elf`) |
| Missing redirection operand | `userland/shell/shell.c` | `>` / `<` with no operand now reports a syntax error |
| `exit` in `&&`/`||` | `userland/shell/shell.c` | Deferred via `g_ExitRequested`/`g_ExitCode`; connector loop and script runner stop cleanly |
| Operator test coverage | `scripts/smoke_test.sh` | Added `|`, `>`, `<`, `;`, `&`, quotes, tab to KEYMAP; added pipeline/redirection/sequencing tests (10 → 13 tests) |

## Batch 3 — Filesystem hardening (`kernel/fs/fat.c`)

| Fix | Location | Change |
|---|---|---|
| `fat_dir_extend` cluster leak | ~994 | Validate firstCluster/tail **before** allocating; free cluster if link fails |
| Dead FAT32 placeholder | ~277 | Forward declaration + delegate to `fat_get_cluster32` |
| `fat_open_ex` stale handle | ~1757 | Zero the descriptor on first-sector read failure so the slot is fully released |
| `fat_truncate` orphan chain | ~1595 | On zero-fill failure, roll the chain back with `fat_truncate_chain(&fc, oldSize)`; removed dead `zero[]` buffer |
| `fat_write` partial-write leak | ~1978 | On short write, release clusters pre-allocated beyond persisted bytes (keep ≥ old size) |
| FAT read-only attribute | ~119, ~1693, ~1591 | Added `FAT_ATTR_READ_ONLY 0x01`; `fat_open_ex` refuses write/truncate/append on read-only files; `fat_truncate` refuses too |
| FAT mirror sync rollback (M5) | ~230 | If any FAT mirror write or disk flush fails, rollback previously written copies to the pre-existing sector content |

## Batch 4 — libuser / permissions / docs

| Fix | File | Change |
|---|---|---|
| `execvp` implemented in libuser | `libuser/syscalls.c` | PATH search with empty-component handling and `.elf` suffix; removed the duplicate from TCC `compat.c` (TCC links both) |
| Kernel heap PAGE_USER removed | `memory/heap.c` | Kernel heap now mapped `PAGE_PRESENT | PAGE_WRITABLE` only; corrected the stale comment |
| Doc: 6-arg ABI | `docs/api/syscalls.md:7` | Corrected to 3 args (EBX/ECX/EDX) |
| Doc: SYS_KILL args | `docs/api/syscalls.md:42` | `pid, sig` instead of `pid, status` |
| Doc: wheel history | `docs/userland.md:43-45` | Clarified GUI consumes wheel for viewport scrolling |
| Doc: errno EIO claim | `src/userland/README.md:46-47` | Now describes `wrap_err` correctly; added `execvp` to API list |
| Script drift | `scripts/regress_a01.py` | Usage includes `pty`; scenario list includes `pty`; boot docstring no longer says "boots into Manta" |

---

## Verification

- Build after every batch: success.
- `./scripts/smoke_test.sh`: **13 passed, 0 failed** (after batches 2, 3, 4 and M5).
- `python3 scripts/regress_a01.py all`: **24 passed, 0 failed** (wheel/drag/fb/usb/pty — full suite after all batches and M5).

## Not yet implemented (deferred)

- Heap guard pages: the brk layout already leaves the page above the break unmapped (a natural guard) and `USER_HEAP_MAX (0x44000000) < USER_STACK_GUARD_VA (0x4400E000)`, so a dedicated guard would add little. Documented as an acceptable design choice.
- IRQ-driven ATA and `/dev` layer — larger driver modernization.
- Networking — entire subsystem absent; needs NIC driver + sockets + TCP/IP.
- Minimal VMA/mmap — large memory-model change.
- More smoke coverage for remaining builtins/apps.
