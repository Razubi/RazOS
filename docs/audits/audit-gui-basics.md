# RazOS GUI Audit + Missing Basics

**Date:** Wed Dec 16 2026
**Scope:** `src/userland/gui/gui.c` (full review), plus a project-wide check for
missing basic subsystems/features against `src/`, `audit-features.md`,
`FULL_AUDIT.md`, `README.md` and `docs/architecture.md`.
**Verification:** built with `scripts/build_linux.sh` (WSL Ubuntu), ran
`scripts/smoke_test.sh` (10/10 pass) and `scripts/gui_capture.sh` (frame identical
to the pre-change capture).

---

## 1. GUI bugs found and fixed in this pass

Detailed in `GUI_FIX_SUMMARY.md`. Summary:

| # | Bug | Impact |
|---|-----|--------|
| 1 | `copy_file` treated EAGAIN (`-11`) as EOF | Silent truncated file copies reported as success |
| 2 | Sidebar row bound off-by-one | Last "place" entry unclickable |
| 3 | `manta_parent_path` trailing-slash regression | Navigation to `/usr/` instead of `/usr` |
| 4 | Mico child killed but never reaped | Zombie process per Mico close |
| 5 | `start_session` leaked a pipe on second `pipe()` failure | fd leak |
| 6 | Icon hit area was a fixed width, not the drawn bar | Clicks outside/inside the affordance mismatched |

## 2. GUI issues still open (found during the audit)

Ordered by practical impact:

1. **Closing Mico via `[X]` kills the editor with no save prompt** - unsaved text is lost silently.
2. **Single instance per app** - opening another file while Mico runs silently ignores the file argument (`mico_launch` returns early).
3. **No window resizing** - only maximize/restore; all window sizes are fixed at compile time.
4. **No text clipboard / terminal selection** - Manta's clipboard is a single file path; text cannot be copied between Terminal, Mico and Manta.
5. **Menubar hint is inaccurate** - it says `Tab:apps` for every app, but `Tab` only cycles apps from the desktop or inside Manta; in Terminal/Mico it is forwarded to the child.
6. **ANSI parser gaps** - `SGR 27` is handled like `SGR 7` (reverse) instead of "reset"; CSI numeric parameters can overflow `int` on long digit runs; no scroll regions, save/restore cursor, or erase-line variants.
7. **"Home" and "RazOS" sidebar places both map to `/`** - duplicate destinations.
8. **Sidebar highlight out of sync** - `g_MantaSideSel` is not updated when the path changes via `g`/goto, back (`h`), or file open.
9. **No clock in the taskbar** - nothing to show it with: no RTC driver, and `date.elf` only prints uptime.
10. **Unicode/UTF-8 unsupported** - the whole stack is 8-bit CP437/VGA-font text.
11. **Fixed limits with no paging hint** - terminal scrollback capped at 200 lines, Manta at 160 entries per directory.
12. **`maximized` flag survives close/reopen** - a closed maximized window reopens maximized with stale restore geometry.
13. **No double-click, right-click/context menus, keyboard menu navigation, or `Alt+F4`** - mouse-driven menus only; the only global shortcuts are Ctrl+Q, Alt+Tab, Alt+Shift+Tab and PgUp/PgDn.

## 3. Missing basics across the project (verified in the tree)

### Platform / kernel
| Missing | Evidence |
|---------|----------|
| Real-time clock / wall clock | No RTC driver; `date.c` says "no RTC driver yet", prints PIT uptime |
| Reboot / poweroff / shutdown | No ACPI; no reboot syscall or shell command |
| SMP / multi-core | PIT + PIC only, no APIC/LAPIC code |
| Networking | No NIC driver (`drivers/` has ata, keyboard, mouse, usb, pci, framebuffer, input); no socket syscalls |
| Audio | No audio driver |
| USB HID (keyboard/mouse) | `usb.c` root-hub enumeration only; HID polling not implemented |
| USB mass storage, AHCI, NVMe, ATA DMA | ATA PIO only |
| UEFI / GPT boot | BIOS MBR boot chain only |
| Swap / page eviction | Paging has no eviction path |
| `fork`, threads, `mmap` in kernel, shared memory | `spawn`/`exec` only; `sys/mman.h` is a libcompat `mmap` over the heap for TCC |
| File permissions, ownership, symlinks, hard links, locking | No matching syscalls (`syscall.h` 0-42) or FAT support |
| ext2/3/4 in the kernel | Kernel FS is FAT + ELF only, yet `build_scripts/config.py` documents `imageFS=ext2` image creation |
| Dynamic linking | `elf.c` has no `PT_INTERP`; all binaries are static
| Users / login / init | Kernel hardcodes launching the GUI as the first user program |
| Panic backtrace / kernel log buffer | No backtrace code; debugging is serial prints |
| Kernel modules | Monolithic image only |
| CI | No workflows; only the smoke test script |

### Userland / shell
| Missing | Notes |
|---------|-------|
| Tab completion, command aliases | `shell.c` has neither |
| `df`, `du`, `find`, `sed`, `awk`, `top` | 30-ish builtins (`help` lists them); some exist as programs (`grep`, `tail`, `head`, `cat`, `ls`, `cp`, `date`, `sleep`, `hexdump`) |
| `ls -l` long format | `cmd_stat` shows metadata, `ls` does not |
| GUI dialogs / file picker, package manager | None |
| Text editor other than Mico; terminal app separate from the shell host | Mico only; the shell lives in the Terminal window |

This table is "absent", not "broken" - several are deliberate hobby-OS scope
choices. `FULL_AUDIT.md` covers latent bugs in what does exist.

## 4. Strengths worth keeping in view

- GUI desktop + shell boot reliably; 10/10 smoke tests.
- 43 syscalls fully dispatched; preemptive scheduler with signals, pipes,
  PTY-like sessions, jobs and environment variables.
- FAT + ELF + VFS with per-process fd tables and cwd.
- A working C compiler (TCC) in userland.

## 5. Suggested next steps (highest value first)

1. **RTC + `date`/taskbar clock** - small CMOS driver unlocks real timestamps.
2. **Reboot/poweroff** - keyboard-controller reset (`0xCF9`/port `0x64`) or ACPI shutdown; one shell command each.
3. **USB HID polling** - makes keyboards/mice work on real hardware.
4. **Tab completion** in the shell.
5. **Audit remaining non-blocking I/O loops** for the `copy_file` EAGAIN class of bug (shell, mico, libuser stdio).
6. **Either add an ext2 driver or drop the `imageFS=ext2` option** so build config cannot produce an image the kernel cannot mount.
