# P0 Correctness Fixes (from FULL_AUDIT.md)

**Date:** Wed Dec 16 2026
**Scope:** First three P0 correctness findings from the complete audit. No filesystem replacement — hardening in place, as recommended.

## Fixes applied

### 1. LFB MMIO frames double-freed on task exit
**Files:** `src/kernel/memory/paging.h`, `src/kernel/memory/paging.c`, `src/kernel/drivers/framebuffer.c`

- Added software-only PTE flag `PAGE_MMIO = 0x200` (bit 9, ignored by hardware).
- `fb_map_lfb_range_to` now maps the linear framebuffer with `PAGE_PRESENT | PAGE_WRITABLE | PAGE_MMIO`.
- `paging_destroy_address_space` and `paging_unmap_range_to` skip frames whose PTE carries `PAGE_MMIO`, so the device's frames are never returned to the PMM and reissued to a user process.
- `paging_map_range_to` already stores `flags & 0xFFF` in PTEs, so the flag survives.

### 2. SYS_EXEC did not reset the process FD table
**File:** `src/kernel/arch/i686/isr.c`

- On the successful exec path, call `VFS_ResetProcessFds(cur)` before `Scheduler_ReplaceCurrentExWithStack`.
- Releases all inherited FAT handles, pipe descriptors and terminal ends; reinitializes standard device fds 0..4 (correct close-on-exec semantics).
- Safe with the current shell: it uses `spawn` (which calls `VFS_InheritFds`) for pipelines, not `exec`.

### 3. Scheduler_SendSignal out-of-bounds on signal from non-task context
**File:** `src/kernel/scheduler/scheduler.c`

- Guarded the `self` check in the SIGSTOP/SIGTSTP default-action path with `g_CurrentTaskIndex >= 0`, preventing `&g_Tasks[-1]` when a signal originates from a timer/early-boot context.

## Verification

- `./scripts/build_linux.sh -j4` — success.
- `./scripts/smoke_test.sh` — **10 passed, 0 failed**.
- `python3 scripts/regress_a01.py fb` — **7 passed, 0 failed** (framebuffer mode still programs correctly, renders, and responds to mouse).

## Remaining P0 (not yet done)

- **Non-reentrant copy fault hook** (`paging.c:22-23`, `isr.c:117-150`): `g_user_copy_recovery_eip` is a single global with no nesting depth. Needs save/restore around each copy and clearing on nested fault.

## Next P1 items (from FULL_AUDIT.md)

- **libuser errno contract** (applied in this batch): `kill`, `waitpid`, `execve`, `spawn`, `readdir`, `readdir_fd`, `ps`, `mouse_read`, `present_frame`, `terminal_session`, `fb_info`, `fb_blit`, `fb_text`, `input_next` now all go through `wrap_err`, so `errno` is set consistently on negative kernel results.
- Add heap guard pages; drop PAGE_USER from kernel heap mappings (`memory/heap.c`).
- Harden FAT failure paths (M1–M4: handle leaks, cluster rollback, mirror sync, cache serialization).
- Shell parser fixes (multiple redirection, missing operands, PATH empty component, job ID stability).
