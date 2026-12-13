# RazOS

RazOS is a small 32-bit x86 (i686) hobby operating system written in C and assembly.
It boots through a custom bootloader into a monolithic kernel; the kernel starts
a ring-3 GUI program that hosts a shell in a terminal window (the GUI spawns
`/bin/shell.elf` as a child over pipes).

## Current status

- **Bootable image**: stage1/stage2 bootloader loads the kernel; at boot the GUI (embedded user program) starts and hosts the shell in its terminal window.
- **Kernel**: GDT/IDT/ISR/IRQ, PIC, PIT timer, VGA text, serial, PS/2 keyboard, PMM, paging, kernel heap, scheduler, `int 0x80` syscalls.
- **Process model (basic)**: ring-3 user tasks, per-process page directories, preemptive round-robin scheduling, `spawn/exec/waitpid/exit/kill/ps/sleep/yield`.
- **Filesystem**: ATA PIO + FAT + VFS (read path stable; mutation APIs exist but are still being hardened).
- **Userland**: ELF programs, minimal libc/syscall wrappers, interactive shell.

See [`docs/`](docs/README.md) for architecture and API documentation.

## Quick start (Linux / WSL)

```bash
./scripts/build_linux.sh
```

This builds the OS (requires the cross toolchain; run `scons toolchain` first
if it is missing), and produces:

- `build/i686_debug/image.img`

Run with QEMU:

```bash
qemu-system-i386 -m 32 -drive file=build/i686_debug/image.img,format=raw,if=ide
```

## Docker build (alternative)

```bash
./build-docker.sh
```

The script builds a local container image with the dependencies and cross compiler, then builds RazOS.

## Shell commands

Built-ins currently include:

`help`, `clear`, `echo`, `ls`, `cat`, `mem`, `ps`, `kill`, `cd`, `pwd`, `mkdir`, `rm`, `touch`, `ticks`, `sleep`, `pid`, `uname`, `run`, `exit`, plus job control (`jobs`, `fg`, `wait`) and file system extras (`rmdir`, `mv`, `stat`, `env`, `export`, `unset`, `sh`)

Example session:

```text
$ help
$ ls /bin
$ cat /test.txt
$ run /bin/hello.elf
$ ps
$ mem
```

## Project layout

```text
src/
  bootloader/      Stage 1/2 bootloader
  kernel/          Kernel (arch, drivers, fs, memory, scheduler, syscall/VFS)
  libs/            Shared libraries (core/syscall ABI)
  userland/        Shell, user programs, libuser/crt0
build_scripts/     SCons build/config helpers
scripts/           Toolchain/deps/build/run scripts
image/             Disk image layout / files copied into image
docs/              Project documentation and API reference
build/             Generated build outputs (not source of truth)
```

## Documentation

- [Docs index](docs/README.md)
- [Architecture](docs/architecture.md)
- [Syscall API](docs/api/syscalls.md)
- [Userland & shell](docs/userland.md)
- [Build & run](docs/build-and-run.md)

## Notes

- The working tree may contain generated build artifacts in `build/`; source of truth is under `src/`, `scripts/`, `build_scripts/`, and `docs/`.
- RazOS is experimental software and is under active development.

## License

See [LICENSE](LICENSE).
