# Ecosystem Map

RazOS is more than the kernel: it is a small ecosystem of boot code, kernel
subsystems, a shared syscall ABI, a userland runtime, applications, a build
system and a set of satellite projects. This page is the map - use it to find
where something lives before diving into a specific document.

```text
                     +-----------------------------+
                     |          Applications       |
                     | GUI, shell, mico, utils,    |
                     | TinyCC, games (Arakio)      |
                     +--------------+--------------+
                                    | libuser / headers
                     +--------------v--------------+
                     |     Userland runtime        |
                     | crt0, libuser, TCC runtime  |
                     +--------------+--------------+
                                    | int 0x80 (syscall.h)
                     +--------------v--------------+
                     |           Kernel            |
                     | sched, VFS, FAT, drivers,   |
                     | memory, arch/i686, syscalls |
                     +--------------+--------------+
                                    | ELF load / boot protocol
                     +--------------v--------------+
                     |      Boot chain + image     |
                     | stage1 (MBR), stage2, FAT,  |
                     | SCons image builder         |
                     +-----------------------------+
```

## Components

| Component | Location | What it is |
|---|---|---|
| Bootloader | `src/bootloader/` | Stage 1 MBR boot sector and FAT-aware stage 2 that loads the kernel ELF |
| Kernel core | `src/kernel/main.c`, `src/kernel/hal/` | Initialization, HAL, VFS |
| CPU/arch layer | `src/kernel/arch/i686/` | GDT, IDT, ISR/IRQ, PIC, PIT, serial, VGA text, FPU, I/O primitives, syscall dispatcher |
| Drivers | `src/kernel/drivers/` | ATA, keyboard, mouse, PCI, USB/UHCI, framebuffer, RTC, ACPI, PC speaker, AC'97 |
| Memory | `src/kernel/memory/` | Physical frame allocator, paging, kernel heap |
| Scheduler | `src/kernel/scheduler/` | Tasks/processes, context switching, signals, `brk`, `mmap`, user stacks |
| Filesystem | `src/kernel/fs/` | FAT driver and ELF loader |
| Syscall ABI | `src/libs/syscall/syscall.h` | Shared IDs, structures and constants between kernel and userland |
| Userland runtime | `src/userland/libuser/`, `src/userland/include/` | `crt0`, syscall wrappers and a small libc |
| Applications | `src/userland/{gui,shell,mico,ls,cat,...}` | Programs shipped in `/bin` |
| On-OS C compiler | `src/userland/tcc/` | TinyCC port and RazOS runtime compatibility layer |
| Build system | `SConstruct`, `build_scripts/`, `src/**/SConscript` | SCons configuration, toolchain and image generation |
| Host scripts | `scripts/` | Dependencies, toolchain setup, build/run/debug/test helpers |
| Disk image | `image/` | Files copied into the generated image |
| Documentation | `docs/` | Guides, reference, specs and historical audits |

## Contracts between the pieces

These are the stable-ish boundaries; if you change one side, check the other.

| Boundary | Contract lives in | Consumers |
|---|---|---|
| Kernel <-> userland | `src/libs/syscall/syscall.h`, `src/userland/include/unistd.h` | Kernel dispatcher (`src/kernel/arch/i686/isr.c`), libuser wrappers (`src/userland/libuser/syscalls.c`) |
| Programs <-> libc | `src/userland/include/*.h` | User programs, TinyCC runtime (`src/userland/tcc/razos/compat.c`) |
| Kernel <-> disk | FAT on the image built by `SConstruct` | Bootloader stage 2, kernel FS |
| Kernel <-> hardware | `src/kernel/drivers/`, `src/kernel/arch/i686/` | HAL initialization in `src/kernel/main.c` |
| Build <-> source | `SConstruct`, `build_scripts/config.py`, `*/SConscript` | `scripts/build_linux.sh`, `build-docker.sh` |

## Where to plug in

| I want to... | Start at |
|---|---|
| Add a syscall | `src/libs/syscall/syscall.h` -> `src/kernel/arch/i686/isr.c` -> `src/userland/libuser/syscalls.c` -> `docs/api/syscalls.md` (see the checklist in [Contributing](contributing.md#adding-a-syscall)) |
| Add a kernel driver | `src/kernel/drivers/`, initialize it from `src/kernel/main.c` |
| Add a user program | New directory under `src/userland/`, register it in `src/userland/SConscript` |
| Add a shell builtin | `src/userland/shell/shell.c` |
| Extend libc | `src/userland/libuser/` + the matching header in `src/userland/include/` |
| Change the disk layout | `image/`, `SConstruct` image section, `scripts/img_to_iso.sh` |
| Add a build option | `build_scripts/config.py`, then use it in the relevant `SConscript` |
| Write docs | `docs/` and the index in `docs/README.md` |

## Satellite projects and specs

- **Arakio** - a turn-based civilization management game for RazOS
  ([design spec](arakio_game_spec.md), project directory `arakio/`).
- **RSF (Razberry Sized Filesystem)** - a planned in-house filesystem to
  replace FAT on RazOS ([specification](rsf_spec.md)). Not implemented yet.
- **TinyCC on RazOS** - a C compiler running on the OS itself
  ([README](../src/userland/tcc/README.md)).
- **Audits and design notes** - historical reviews and GUI/display design
  records live in [audits/](audits/) and [update-a-0-1.md](update-a-0-1.md).

## Related reading

- [Architecture](architecture.md) - how the kernel subsystems interact at runtime
- [Userland and shell](userland.md) - what the applications provide
- [API overview](api/README.md) - how to write programs against the ABI
- [Contributing](contributing.md) - workflow and checklists
