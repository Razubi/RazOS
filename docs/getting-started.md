# Getting Started

This guide takes you from a fresh clone to a running RazOS in QEMU, then shows
how to make a change, test it and debug it. For the full option list see
[Build and run reference](build-and-run.md).

## 1. What you need

RazOS is built on Linux. The recommended host setups are:

| Host | Recommendation |
|---|---|
| Linux (x86_64) | Native build, best experience |
| Windows | WSL2 (Ubuntu or similar). The SCons build automatically delegates to WSL. |
| macOS | Possible: `scripts/install_deps.sh` knows Homebrew packages, but QEMU/mtools setup varies. Linux/WSL is the supported path. |

Host packages (installed by the dependency script):

- `scons`, `python3`, `nasm`
- an `i686-elf` cross toolchain (GCC + binutils) - built by a script
- `qemu-system-i386` for running
- `mtools` + `dosfstools` for building the FAT image (default mountless method)
- `rsync` for the Linux build script
- `gdb` for debugging, `bochs` for the alternative emulator (optional)

## 2. One-time setup

```bash
# Install host packages (asks first; -y for non-interactive).
./scripts/install_deps.sh

# Build the i686-elf cross toolchain into ../.toolchains.
scons toolchain
```

`scons toolchain` downloads binutils and GCC sources and builds them - this
takes a while the first time. If you want the toolchain somewhere else:

```bash
./scripts/setup_toolchain.sh /path/to/toolchains
scons toolchain=/path/to/toolchains
```

> On Windows, run these commands inside WSL. The SCons entry point from the
> repo root will rerun the build in WSL automatically, but installing packages
> and building the toolchain are easier from a WSL shell.

## 3. Build

```bash
./scripts/build_linux.sh
```

Why this script? It rsyncs the tree to a Linux-native filesystem (for example
`/run/user/<uid>/razos`), builds there to avoid slow/flaky `/mnt/c` I/O, then
copies `build/` back. It accepts SCons arguments:

```bash
./scripts/build_linux.sh config=release
./scripts/build_linux.sh imageType=floppy imageFS=fat12
```

If the toolchain is already built, a plain `scons` from the repo root also
works on Linux:

```bash
scons -j$(nproc)
```

The default output is `build/i686_debug/image.img` (disk, FAT32, 250 MiB) plus
kernel and userland artifacts under `build/i686_debug/`.

## 4. Run

```bash
scons run
# equivalent to:
./scripts/run.sh disk build/i686_debug/image.img
```

You should see the RazOS GUI come up with a terminal window running the shell:

```text
RazOS shell
/ $
```

Things to try:

```text
help
ls /bin
uname
mem
ps
cat /test.txt
run /bin/hello.elf
mico /test.txt        # text editor: :q to quit
shutdown             # or reboot
```

The GUI window scrolls its scrollback with the mouse wheel. `Ctrl+Q` quits the
GUI (the shell child is terminated).

## 5. Make a change

Typical edit/build cycle:

1. Edit files under `src/` (kernel, userland, bootloader...).
2. Rebuild: `./scripts/build_linux.sh` (or `scons` on Linux).
3. Run again: `scons run`.

SCons rebuilds only what changed, but the disk image is regenerated when its
contents change. Kernel and userland programs are rebuilt separately, so a
libuser change relinks every user program that uses it. Builds default to one
job per CPU; pass `-jN` to change that.

Run `scons warnings=1` to surface compiler warnings while you work. The tree
still has existing warnings (that's why this is opt-in), so treat it as a
cleanup helper rather than a hard gate.

## 6. Test

There are no unit tests; the checks are booting the OS and driving it:

```bash
# Built-in shortcut: builds the image, then runs the smoke test.
scons test

# Or run the test against an existing image:
# Boot headless, drive the shell through the QEMU monitor, check banner,
# builtins, filesystem commands and run /bin/date.elf. Default image.
./scripts/smoke_test.sh

# GUI/input regression scenarios (wheel, drag, framebuffer, USB, pty).
python3 scripts/regress_a01.py all

# Verify the image has a bootable MBR signature.
./scripts/run_vga_test.sh
```

Both scripts expect the image to be already built. For the regression
scenarios you need the GUI/input paths working; `IMAGE`, `QEMU`, `BOOT_TIMEOUT`
environment variables override defaults.

## 7. Debug

**GDB stub (QEMU):**

```bash
scons debug
```

This runs `scripts/debug.sh`, which starts QEMU paused (`-S -gdb stdio`) and
writes `.vscode/.gdb_script.gdb`, then launches `gdb` with the kernel symbols.
Useful gdb snippets:

```gdb
b *0x7c00            # MBR
layout asm
continue
```

**Bochs:**

```bash
scons bochs
```

**Log output:** the kernel logs to the serial port and to QEMU's debug console.
The run scripts pass `-debugcon stdio`, so `log_*` output appears in the
terminal that launched QEMU. Helper scripts for dumping VGA text/state live in
`scripts/` (`vga_dump.py`, `vga_cmd.py`, `qmon_raw.py`, `qtest.sh`,
`qtrace.sh`, `key_test.sh`).

## 8. Configuration quick reference

SCons variables (defaults in `build_scripts/config.py`):

| Variable | Default | Values |
|---|---|---|
| `config` | `debug` | `debug`, `release` |
| `arch` | `i686` | `i686` |
| `imageType` | `disk` | `disk`, `floppy` |
| `imageFS` | `fat32` | `fat12`, `fat16`, `fat32`, `ext2` |
| `imageSize` | `250m` | any size accepted by the image tools (floppy is fixed at 1.44 MB) |
| `toolchain` | `../.toolchains` | directory containing `i686-elf` |
| `mountMethod` | `mountless` | `mountless`, `guestfs`, `mount` |

Phony targets: `scons run`, `scons debug`, `scons bochs`, `scons toolchain`.
See [Build and run reference](build-and-run.md) for details.

## 9. Docker build

If you only have Docker/Podman:

```bash
./build-docker.sh                 # builds RazOS
./build-docker.sh imageType=floppy
```

The first run builds a local image containing dependencies and the cross
compiler, which takes a while. Later runs reuse it until its inputs change.

## 10. Troubleshooting

| Symptom | Fix |
|---|---|
| `scons: command not found` | `./scripts/install_deps.sh` (or `pip install scons`) |
| `i686-elf-gcc: not found` / toolchain errors | `scons toolchain`, or pass `toolchain=<dir>` |
| `rsync: command not found` | Install rsync; `build_linux.sh` needs it (Windows: inside WSL) |
| Build is very slow or files look corrupted on `/mnt/c` | Use `./scripts/build_linux.sh` instead of a direct build on the Windows filesystem |
| `qemu-system-i386: command not found` | Install QEMU (`qemu-system-i386`) |
| QEMU complains the image is in use | Stop stale QEMU processes, then rebuild/rerun |
| Shell scripts fail with `\r` errors | The checkout has CRLF line endings; `.gitattributes` enforces LF - re-checkout or convert to LF |
| No WSL distro found | Install WSL2 with a Linux distro, or run the build inside it manually |
| QEMU window does not open under WSL | Use Windows 11 with WSLg, or an X server; the build itself still works headless |
| Boot hangs at a black screen | Run with `-debugcon stdio` (the scripts do) and read the kernel log; check `docs/architecture.md` boot flow |

## Next steps

- Read the [API overview](api/README.md) to write programs.
- Read the [Architecture](architecture.md) to understand the kernel.
- Read the [Contributing guide](contributing.md) before sending changes.
