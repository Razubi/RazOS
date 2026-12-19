# RazOS Architecture

## Overview

RazOS is a 32-bit x86 (i686) monolithic-kernel hobby OS.

Boot chain:
1. **Stage 1** MBR boot sector
2. **Stage 2** bootloader (FAT-aware, loads kernel ELF)
3. **Kernel** (`src/kernel/main.c`) initializes subsystems
4. **Userland GUI** starts as a ring-3 task; it hosts the shell in a terminal window

## Source layout (runtime-relevant)

- `src/bootloader/` - stage1/stage2 bootloader
- `src/kernel/arch/i686/` - GDT/IDT/ISR/IRQ/PIC/timer/serial/VGA/CPU entry
- `src/kernel/memory/` - PMM, paging, kernel heap
- `src/kernel/scheduler/` - task scheduler/process state
- `src/kernel/fs/` - FAT + ELF loading
- `src/kernel/hal/` - VFS layer
- `src/kernel/drivers/` - ATA, keyboard
- `src/kernel/userland/` - embedded/userland loading helpers
- `src/libs/syscall/` - shared syscall ABI header
- `src/userland/` - shell, GUI, libuser, user programs

## Boot and initialization

`start(BootParams*)` (kernel main; `kernel/linker.ld` `ENTRY(start)`) performs:
- HAL initialization (GDT/IDT/ISR/IRQ/PIC, serial, keyboard, VGA, timer)
- paging init; kernel heap init; PMM init
- ATA + FAT init (non-fatal on failure)
- scheduler init
- load embedded userland ELF (first program in `src/userland/SConscript`, currently `gui`); create task
- create minimal ring-3 `worker` demo task
- dispatch into scheduler

If FAT/disk init fails, the kernel still continues; userland and shell can run from memory, disk-backed programs can't load.

## Memory

### Physical memory (PMM)
- 4 KiB frame bitmap allocator (`memory/pmm.c`).
- Reserves low 16 MiB for kernel/early allocations.
- Allocates frames in the identity-mapped range.

### Virtual memory (paging)
- Paging enabled with 64 MiB identity map (`memory/paging.c`).
- Per-process page directories are created by cloning/sharing kernel PDEs for the identity-mapped region.
- ELF segments are mapped into process address spaces using PMM-allocated frames.

### Kernel heap
- Fixed-size kernel heap (`memory/heap.c`) used by kernel subsystems and task stacks.

### Current limitations
- No full isolated VM design (identity-mapped shared model).
- User heap uses `sbrk`/`brk` (page-granular). User stack is 128 KiB initial with
  a guard page and on-demand downward growth (up to 1 MiB) on guard faults.
- Anonymous `mmap`/`munmap` are implemented via `SYS_MMAP`/`SYS_MUNMAP` with a
  small per-task VMA table (anonymous pages, top-down mmap region).
- No full file-backed mmap, no shared mappings, no COW/fork.
- No full VMA/frame-ownership tracker beyond the small mmap VMA list (destroy walks user PDEs and frees PMM frames >= 16 MiB).
- Per-task x87 FPU/SSE state is saved/restored on context switch (`fxsave`/`fxrstor`).

## Processes and scheduling

### Tasks
- Task table with PID/PPID/name/state/quantum/sleep/exit status.
- Dynamic per-task kernel stacks (16 KiB) and guarded user stacks (128 KiB initial, grows on demand up to 1 MiB).
- Ring-3 tasks enter via iret frame; context saved/restored from ISR stack frames.

### Scheduler
- Preemptive round-robin scheduling driven by PIT timer ticks.
- Sleep/wake by tick deadlines.
- `waitpid()` blocks parent until child exits (zombie reap).
- `exec()` replaces current process image in-place (keeps PID/PPID/stacks/name).
- `spawn()` creates a new process and prepares `argc/argv/envp` on the user stack.

### Fault handling
- User-mode page faults: logged and the offending task is terminated (exit status 139).
- Kernel-mode page faults: kernel panic.

## Syscalls and user/kernel boundary

- `int 0x80` syscall ABI shared via `src/libs/syscall/syscall.h`.
- Dispatcher: `src/kernel/arch/i686/isr.c`.
- Userland wrappers: `src/userland/libuser/syscalls.c`.

Current hardening:
- Range/string checks for pointer args.
- User buffer probing before kernel reads/writes in key syscalls.

Current limitation:
- Not full fault-safe `copy_from_user`/`copy_to_user` across all kernel/VFS/FS paths.

## Filesystem / VFS

- ATA PIO block driver (`drivers/ata.c`) - IRQ14 completion waits, PIO data transfers per sector.
- FAT filesystem (`fs/fat.c`) + ELF loader (`fs/elf.c`).
- VFS layer (`hal/vfs.c`) provides fd-based I/O and path operations.
- Minimal `/dev` namespace synthesized by the VFS: `/dev/null`, `/dev/tty`,
  `/dev/console`, `/dev/serial`, `/dev/debug` (open/stat/readdir; no on-disk
  directory, mutations under `/dev` fail).
- In-memory filesystems synthesized by the VFS: `/tmp` (tmpfs - flat,
  heap-backed files with read/write/truncate/unlink) and `/proc` (read-only
  generated files: `meminfo`, `uptime`, `version`, `ps`).
- Per-process CWD is supported (scheduler-backed).

The codebase also contains in-progress VFS refactor work (pipes/per-process FD tables) in the working tree; treat VFS behavior as evolving.

## Userland

- `crt0` + `libuser` + syscall wrappers.
- Shell (`src/userland/shell/shell.c`) provides interactive commands and launches ELF programs.
- User binaries are built as ELF images and included in the disk image (`/bin/*.elf`).

## Update A-0.1 display/input

- Presentation boundary: the GUI composes a full 80x25 frame (`SyscallFrame`) in user memory and presents it via `SYS_PRESENT_FRAME`; the kernel VGA layer (`VGA_present_frame`) diff-copies it against a shadow buffer, sets the hardware cursor once per frame, and holds a frame-owner flag while the GUI owns the screen (legacy console writers back off). The GUI no longer composites via stdout ANSI escapes (ANSI remains only as a fallback).
- Input: wheel + raw mouse deltas (`dx`/`dy`) arrive on the single `SYS_MOUSE` snapshot; the GUI is the sole wheel consumer in GUI mode and applies scroll/clamp policy. Button state reports level (`buttons`) plus edge masks (`pressed`/`released`).
- Sessions: kernel pipe pairs backing a terminal session carry window size (default 61x16) and a raw-mode flag — PTY-like plumbing, not yet a full PTY line discipline.
- GUI structure: decomposed into terminal/chrome/scrollbar/status/pointer composition with damage-scoped redraws; the pointer is a non-destructive overlay composed at present time.

Details, invariants, API summary, and verification checklist: `docs/update-a-0-1.md`.

Follow-up within A-0.1: the text GUI pointer highlight was removed entirely (position is tracked for hit-testing only), a VBE framebuffer driver was added (`SYS_FB_INFO`/`SYS_FB_ENABLE`/`SYS_FB_BLIT`, modes 1024x768x32 and 1280x720x32, LFB mapped supervisor-only; the enabling task owns pointer events while graphics mode is set, and mode -1 restores text), and a minimal USB stack was added (PCI scan + UHCI root-hub bring-up and control-transfer enumeration; HID polling not yet implemented).
