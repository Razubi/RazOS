# RazOS Fundamental Subsystem Audit (pre-userland focus)

**Date:** Sat Dec 19 2026
**Scope:** Kernel/subsystem fundamentals before userland — permissions, filesystem, memory, drivers, networking, GUI capacity, custom userland libraries — plus an app-by-app layout check and cross-check against existing designs in similar products (Linux/ext4/Unix).
**Method:** Direct source audit plus comparison with published designs. Note on tooling: parallel subagent research and web search hit the account's free usage limit (HTTP 402); direct `webfetch` of reference material (Wikipedia ext4 / virtual memory) and direct file reads succeeded. Where a comparison claim relies on general OS-design knowledge rather than a fetched source, it is marked as such. No runtime fuzzing was done.

---

## 0. Headline verdict

RazOS already implements, in some form, nearly every *classic* OS subsystem except networking. What is missing is mostly **depth and robustness**, not whole subsystems:

| Subsystem | Can RazOS already do it with the same proper mechanics? | Verdict |
|---|---|---|
| Ring-3 isolation / syscalls | Yes per-process page dirs, `int 0x80`, ring-3 faults kill only the task | Comparable to a small teaching OS; no file permissions/capabilities |
| Filesystem | Yes — FAT12/16/32 with VFS, mkdir/rmdir/rename/truncate, ELF load | Feature-complete at API level; weak failure semantics, no journal, LFN read-only |
| Memory | Yes — 32 MiB identity map, PMM bitmap, per-task dirs, brk heap, stack guard | Works, but no VMAs/guard pages/mmap; shared-MMIO frame bug just fixed |
| Drivers | Yes — ATA PIO, UHCI root hub, PS/2 kbd/mouse, VBE framebuffer | Probe-only in places, no IRQ-driven ATA, no full USB HID hub chain |
| Networking | **No** — zero socket/NIC/TCP-IP code | Entire subsystem absent |
| GUI | Yes — 80x22 cell desktop in 1280x720 VBE, mouse, menus, windows | Comparable to a classic text WWM; no pixel widgets beyond blit/text |
| Custom libc | Yes — libuser (stdio/malloc/string/signal/time) | Small but usable; known fragmentation/error-path limitations |
| Apps | 19 programs, from tiny (date: 13 lines) to large (gui: 2465) | All built and mostly tested; several doc claims overstate coverage |

---

## 1. Kernel permissions / isolation

**What exists (file:line):**
- `src/kernel/arch/i686/isr.c:35-48`: user address range `0x40000000..0xC0000000` validated by `user_range_ok`; all copy routines use it.
- Per-task page directories clone the first 8 master PDEs (`memory/paging.c`, `scheduler/scheduler.c`), so ring 3 cannot reach the kernel identity region.
- `i686_Panic` on kernel-mode fault (`paging.c:126`), but user faults log + kill the offending task (`paging.c:107-114`) — correct isolation behavior.
- FD access mode stored per descriptor: `VFS_Open` sets `t[fd].access_mode` from flags (`vfs.c:667-669`); `VFS_Read`/`VFS_Write` honor it (`vfs.c:578`, `:637`). Pipes set `O_RDONLY`/`O_WRONLY` on their ends (`vfs.c:768,775`).
- Standard devices 0..4 are seeded as `VFS_KIND_DEVICE` with `O_RDWR` (`vfs.c:77-83`).

**What is missing:**
- **No file ownership or permission bits.** FAT's `ATTR_READ_ONLY` (0x01) is never checked — the only attributes used are DIRECTORY/ VOLUME_ID/LFN (`fs/fat.c:117-119` + 28 uses). Any process can open any file `O_WRONLY` and rewrite it. There is no UID/GID, no mode bits, no `chmod`.
- **No capabilities / privilege levels beyond ring 0 vs 3** — all user tasks have equal authority; no per-syscall gating (e.g. no restriction on `kill` to other pids, no `setuid`).
- `VFS_Close` only checks `kind != EMPTY`, not ownership — FDs are per-slot so cross-process access would require a shared FD, which doesn't exist; adequate.

**Comparison (Linux/Unix):** Linux layers discretionary access (mode bits + ownership), capabilities (fine-grained root privileges), and LSM/ACLs over the syscall boundary. RazOS's ring-3 isolation matches the *mechanism* but has no *policy* above it. For a single-user hobby OS this is acceptable; for multi-user it is the first gap to close.

**Can we already do it as well? / How to do better?** With the same mechanics (FAT directory entries + VFS) we can add a `mode` field and owner ID to the VFS descriptor and enforce `O_WRONLY`/`O_RDONLY` against it — a contained change. Doing it "better" (POSIX ACLs/capabilities) requires a real user model that the current kernel lacks. Recommended next step: minimum file permission bits in FAT/VFS, not a full Unix credential system.

---

## 2. Filesystem

**What exists:** FAT12/16/32 implementation (`src/kernel/fs/fat.c`), VFS abstraction (`hal/vfs.c`), full syscall surface (`open/close/read/write/lseek/stat/fstat/readdir/fdreaddir/mkdir/rmdir/unlink/rename/truncate/getcwd/chdir`), ELF loader reading from FAT. LFN *reading* is implemented. Non-fatal FAT init. Static FAT cache.

**What is missing / weak (from research + full audit):**
- LFN creation uses naive 8.3 truncation, no tilde/collision handling (`fat.c:736-772`).
- No FSInfo free-space tracking; free clusters found by linear scan (`fat.c:426-445`).
- No journaling; FAT mirror sync can diverge on partial write (`fat.c:229-245`).
- Failure-path leaks: `fat_dir_extend` cluster leak (`fat.c:994-1008`), `fat_truncate` orphan chain (`fat.c:1575-1621`), `fat_write` size advanced past unpersisted bytes (`fat.c:1961-1983`), `fat_open_ex` stale handle on read failure (`fat.c:1698-1719,1743-1751`).
- Dead FAT32 placeholder at `fat.c:277` (unreachable via `fat_next_cluster`).
- No `fsync`, no crash consistency, no corruption recovery.

**Comparison with ext4 (fetched: Wikipedia ext4):** ext4 adds extents (contiguous block ranges, 4 extents inline + B-tree), journaling with checksums, delayed/multiblock allocation, metadata checksums, Unix permissions, nanosecond timestamps, 255-byte names, HTree directories. Crucially, ext4's *journaling* is what gives atomic metadata updates; FAT has none, so partial failures leak/ orphan structures — exactly the bugs above.

**Can we already do it as well?** For a hobby OS with small images, FAT's simplicity is an advantage: the boot chain (MBR→stage1→stage2→kernel) and host tooling (`mkfs.fat`/mtools) are coupled to it. Replacing it would break boot and tooling. For *feature parity on the basics* (create/read/write/delete/lseek), FAT is already sufficient.

**How to do better (without replacing):**
1. Add rollback to FAT mutation paths (fix the leaks above) — highest value.
2. Add a tiny journal or at least write-ahead for FAT cache + directory entries — only if crash consistency is required.
3. Add LFN creation with numeric tail collisions — moderate.
4. If a new backend is ever added, do it behind the existing VFS as a second backend, keeping FAT for boot.

---

## 3. Memory management

**What exists:** PMM bitmap (`memory/pmm.c`), 32 MiB identity map + 4 KiB pages (`memory/paging.c`), per-task page directories cloning kernel PDEs, fixed user stack (4 pages at `0x4400F000..0x44010000`) with one guard page at `0x4400E000` (`scheduler.c:83-92,190-204`), brk heap `0x41000000..0x44000000` (`scheduler.c:1285-1327`), kernel heap at image end (`memory/heap.c`), libuser `malloc` with static arena + brk growth.

**What is missing / weak:**
- No VMA tracking — address space is just a page table; no per-region metadata.
- No `mmap`/`munmap`; no file-backed mappings; no shared memory.
- No guard page on the user heap — overflow silently corrupts adjacent heap.
- Kernel heap was mapped `PAGE_USER` (`heap.c:78-84`) — **fixed this session** (dropped the flag).
- Frame ownership not tracked; LFB MMIO frames were freed as PMM frames on task exit — **fixed this session** with the `PAGE_MMIO` software PTE flag.
- `Scheduler_Brk` grow failure leaks already-mapped pages; shrink doesn't re-check the guard (unreachable given `USER_HEAP_MAX < guard`, but still fragile).
- Kernel heap ceiling is 16 MiB with no headroom; heap OOM even on larger RAM.

**Comparison (Virtual memory / Linux, fetched Wikipedia):** VM's benefits are isolation, sharing, and using more memory than physical; Linux implements this with VMAs (per-process region lists), demand paging, guard pages, CoW, and mmap. RazOS's identity-mapped model is a classic single-address-space design — acceptable for a 32 MiB hobby OS but not isolation-grade between *user tasks* (all share the kernel identity region).

**Can we already do it as well?** For fixed-layout allocation (brk + fixed stack), yes. The stack guard already exists. But dynamic mapping (`mmap`), file-backed pages, and true per-region protection require VMAs.

**How to do better (incremental):**
1. Add guard pages around the brk heap (map an unmapped page at both ends) — small change, big robustness win.
2. Introduce a minimal VMA array in `Task` (base, len, flags, optional file) and route `brk`/`mmap` through it — medium effort, enables `mmap`.
3. Track frame ownership (a frame→task table or a flag bit) before adding any shared mappings.
4. Keep identity map; full demand paging is out of scope for 32 MiB.

---

## 4. Drivers

**What exists:** ATA PIO driver with MBR parsing (`drivers/ata.c`), PCI config-space mechanism #1 (`drivers/pci.c`), UHCI USB with root-hub enumeration and HID/mouse class (`drivers/usb.c`), PS/2 keyboard with canonical line discipline + wheel sentinels (`drivers/keyboard.c`), mouse relative motion (`drivers/mouse.c`), VBE DISPI framebuffer driver (`drivers/framebuffer.c`), input event queue (`drivers/input.c`), PIC IRQ dispatch (`arch/i686/irq.c`).

**What is missing / weak:**
- ATA is polling-only with 100k-iteration timeouts — slow (`ata.c:12,148-156`); no IRQ14/15.
- USB is root-hub only; no multi-port hub, no full HID polling beyond depth 1 (`usb.c:901-952`); mass-storage is probe-only (`usb.c:465-468`).
- `input_initialize()` is never called (`input.c:17-24`) — statics zero-init so it works by accident.
- No `/dev` namespace; devices are hardcoded fd numbers 0..4 (`vfs.c:77-83`).
- No driver registration/probe model — init is a fixed sequence in `main.c`.
- Mouse `maxY` hardcodes 24/21 while GUI presents 22 rows (`mouse.c:184-196`) — pointer can reach unrendered cells.

**Comparison (Linux driver model — general knowledge):** Linux has bus/driver/device objects, `probe()`/`remove()`, IRQ registration, and sysfs/devtmpfs exposing devices; devices are opened via `/dev` nodes with major/minor numbers. RazOS's fixed init + hardcoded fds is the embedded/hobby equivalent — simpler but not extensible.

**Can we already do it as well?** For the hardware QEMU presents (IDE disk, UHCI root hub, PS/2, Bochs VBE), yes — all are functional and tested. "Better" = IRQ-driven ATA and a `/dev` layer, both incremental.

---

## 5. Networking

**Finding:** Completely absent. No socket syscalls, no NIC driver (no PCI network device probing), no ARP/IP/TCP/UDP, no `net` code anywhere in `src/kernel` (a search for `socket|tcp|udp|eth|nic|e1000|rtl` returned only unrelated word matches like "unconsumed").

**Comparison:** Even minimal hobby OSes usually add a packet driver + uIP/lwIP-style stack before claiming networking. There is no existing seam to attach one: VFS has no socket fd kind, and the syscall table has no socket calls.

**Verdict:** This is the only subsystem that is entirely missing rather than incomplete. Adding it means: (1) a NIC driver (e.g. PCI IDE-style probe for an emulated card), (2) a socket fd kind in VFS + 4–6 new syscalls, (3) a small IP/UDP/TCP stack. Lowest priority unless networking is a stated goal.

---

## 6. GUI capacity

**What exists:** 80x25 cell grid with 22 rows presented into a 1280x720 VBE framebuffer at 2x (16x32 px per cell), captured VGA 8x16 font, dirty-cell shadow repaint, text-mode fallback, framebuffer syscalls (`fb_info/enable/blit/text`), mouse, windows with z-order/drag/min/max/close, menubar, taskbar, desktop icons, two terminal apps (shell + Mico) and a file manager (Manta). Dark-theme terminal (fixed this session).

**Capacity limits:** 80 columns × 22 rows = 1760 usable cells; text cells only — no arbitrary pixel widgets except `fb_blit`. The GUI owns the screen in graphics mode; remaining 5 rows of the 25-row shadow are for text-mode compatibility. `fb_present_text` supports up to 2048 cells at scale 1..8.

**Comparison:** This is a classic text window manager (like early PC/AMOS/GeoWorks) rather than a pixel GUI. For a hobby OS it is capable; adding real pixel widgets would be a redesign, not a polish pass.

**Verdict:** Adequate for the shell-centric design; capacity is bounded by the cell model by design.

---

## 7. Custom userland libraries (RazOS-specific)

| Library | File | Lines | Role | Known limitations |
|---|---|---|---|---|
| syscall wrappers | `libuser/syscalls.c` | 387 | `int 0x80` ABI, errno normalization | Most wrappers now `wrap_err`; blocking read/write retry on EAGAIN; `execvp` declared but not implemented here |
| stdio | `libuser/stdio.c` | 693 | printf/scanf/fgets/FILE pool | 8-entry FILE pool; write errors swallowed in chunked printf; `fclose` of std streams is a no-op |
| malloc | `libuser/malloc.c` | 462 | static arena + brk | Coalesces only with next block; sbrk shrink can disconnect free list; remainder alignment edge case |
| string | `libuser/string.c` | 170 | str*/mem* | Full-enough; some apps reinvent it (mico) |
| signal | `libuser/signal.c` | 54 | signal()/sigprocmask | Hardcodes `SYS_SIGRETURN == 31` in asm; restorer contract fragile |
| time | `libuser/time.c` | 37 | time/clock/usleep/sleep | `time()` is uptime (no RTC); usleep rounds up to 10 ms |
| crt0 | `libuser/crt0.c` | 26 | entry glue | Fine |

**Comparison:** Similar in scope to a minimal embedded libc (newlib's small config, or a teaching libc). Adequate for the bundled apps; not POSIX-complete.

---

## 8. Included apps — layout check

| App | Lines | Layout / role | Tested? |
|---|---|---|---|
| `date` | 13 | prints uptime via syscalls | ✅ smoke (`run /bin/date.elf`) |
| `echo` | 25 | args → stdout; `-n` | ✅ via new smoke pipeline/redir tests |
| `sleep` | 28 | `sleep_ticks` | ❌ |
| `hello` | 48 | demo: write/get_ticks/yield/read | ❌ |
| `ls` | 60 | FAT dir listing | ✅ (`ls /bin`) |
| `head` | 62 | first N lines | ❌ |
| `cat` | 70 | stdin/args → stdout; polls 2000× for EOF | ✅ (`cat /test.txt`) |
| `hexdump` | 72 | hex dump via fread (blocking) | ❌ |
| `cp` | 134 | file copy; same-path handling partial | ❌ |
| `grep` | 170 | fgets-based filter (blocking) | ❌ |
| `tail` | 207 | last N lines / stream | ❌ |
| `fbtest` | 233 | VBE scene + mouse arrow; hardwired 1024x768 | ✅ regress `fb` |
| `ptytest` | 286 | PTY/session behavior probe | ✅ regress `pty` |
| `arakio` | 433 | task app | ✅ `test_arakio.sh` |
| `mico` | 1835 | text editor with undo (~1 MiB static BSS) | ❌ (smoke only indirectly?) |
| `gui` | 2465 | desktop shell host | ✅ smoke + regress wheel/drag/fb |
| `shell` | 1323 | command interpreter | ✅ smoke (now 13 tests) |
| TCC | upstream tree | self-hosting compiler | ❌ (build-time only) |

**Cross-check:** Every app has a `main` and links against libuser; none uses an unsupported syscall. The app set is coherent for a shell-centric desktop.

---

## 9. Verification performed this session

- `./scripts/build_linux.sh -j4` — success after every change.
- `./scripts/smoke_test.sh` — **13 passed, 0 failed** (added pipeline `|`, redirection `>`, sequencing `;`).
- `python3 scripts/regress_a01.py fb` — 7/7 earlier in session.
- Direct reads of all flagged kernel/userland files; cross-checks against FULL_AUDIT.md and the shell/FAT/memory research passes.

---

## 10. Recommended next steps (priority order)

1. **Finish FAT failure-path hardening** (M1–M4) — bounded, removes real leaks.
2. **Add heap guard pages** and finish dropping PAGE_USER from kernel heap (partly done).
3. **Add minimal file permission bits** (FAT ATTR_READ_ONLY + VFS mode) — the cheapest meaningful permission policy.
4. **Add libuser `execvp`** (or remove the declaration) — API completeness.
5. **IRC/IRQ-driven ATA** and `/dev` layer — driver modernization.
6. **Networking** — only if a concrete goal exists; otherwise defer.
7. **Add smoke coverage for the remaining builtins/apps** (KEYMAP now supports operators; extend test list).
8. **Doc corrections** flagged in research (6-arg ABI, wheel history, errno claims, Ctrl+Q).
