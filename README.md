# RazOS

A small 32-bit x86 (i686) hobby operating system written in C and NASM assembly.

RazOS boots from its own MBR/stage1/stage2 bootloader into a monolithic kernel,
then drops into a ring-3 GUI that hosts an interactive shell in a terminal
window. It is meant to be readable, hackable and fun to extend: a real
preemptive multitasking kernel with a syscall ABI, a FAT filesystem, a POSIX-ish
userland libc, and a TinyCC port that compiles C programs on the OS itself.

## Highlights

- **Kernel**: GDT/IDT/ISR/IRQ, PIC, PIT, VGA text, serial, PS/2 keyboard and
  mouse, physical and virtual memory managers, kernel heap, preemptive
  round-robin scheduler, signals, pipes, per-process file descriptors and
  `int 0x80` syscalls.
- **Memory**: 64 MiB identity-mapped kernel, per-process page directories,
  page-granular heap (`sbrk`), anonymous `mmap`/`munmap` with a small VMA table,
  a guarded user stack that grows on demand, and per-task x87/SSE context.
- **Storage**: ATA PIO driver, FAT12/16/32 filesystem, VFS with a `/dev`
  namespace, a heap-backed `/tmp` and a generated read-only `/proc`.
- **Userland**: ELF programs at `0x40000000`, `libuser` (stdio, string, math,
  malloc, time, signals, mmap), an interactive shell with pipelines,
  redirection and job control, a text editor, core utilities, and TinyCC.
- **Graphics and input**: 80x25 text-cell GUI and a VBE linear framebuffer
  (1024x768 or 1280x720, 32 bpp) that games can map directly.
- **Sound**: PC speaker tones and a minimal AC'97 PCM output driver.
- **Power**: ACPI shutdown and reboot.

## Quick start (Linux / WSL)

```bash
# One-time: install host packages (scons, nasm, QEMU, mtools, ...).
./scripts/install_deps.sh

# One-time: build the i686-elf cross toolchain (into ../.toolchains).
scons toolchain

# Build the OS image.
./scripts/build_linux.sh

# Boot it in QEMU.
scons run
```

The default image is `build/i686_debug/image.img` (disk, FAT32, 250 MiB).

On Windows the SCons build automatically delegates to WSL through
`scripts/build_linux.sh`; see the docs for details.

### Docker instead

```bash
./build-docker.sh
```

Builds a container with all dependencies and the cross compiler, then builds
RazOS inside it. All arguments are forwarded to SCons
(`./build-docker.sh imageType=floppy`).

## Documentation

Start here:

- [Documentation home](docs/README.md) - learning paths and the full index
- [Getting started](docs/getting-started.md) - prerequisites, build, run, debug
- [Ecosystem map](docs/ecosystem.md) - how the pieces of the project fit together

Reference:

- [Architecture](docs/architecture.md) - boot flow, kernel subsystems, memory and process model
- [API overview](docs/api/README.md) - the userland programming model
- [Syscall reference](docs/api/syscalls.md) - the `int 0x80` ABI and every syscall
- [Userland and shell](docs/userland.md) - programs, shell language, runtime behavior
- [Build and run reference](docs/build-and-run.md) - SCons options, targets and helper scripts

Contributing:

- [Contributing guide](docs/contributing.md) - workflow, code style, adding syscalls/drivers/programs

## Project layout

```text
src/
  bootloader/      Stage 1/2 bootloader
  kernel/          Kernel: arch, drivers, fs, hal (VFS), memory, scheduler, syscalls
  libs/            Shared libraries (syscall ABI header)
  userland/        GUI, shell, libuser/crt0, programs, TinyCC port
build_scripts/     SCons helpers and configuration
scripts/           Dependency, toolchain, build, run, debug and test scripts
image/             Files copied into the disk image
docs/              Project, API, architecture and audit documentation
build/             Generated outputs (not source of truth)
```

## Status

RazOS is experimental and under active development. Things generally work, but
interfaces can change, and some paths (filesystem mutation, the VFS refactor,
fault-safe user copying) are still being hardened. See
[docs/README.md](docs/README.md#status-and-known-limitations) for the current
limitations.

## License

Public domain (the Unlicense). See [LICENSE](LICENSE).
