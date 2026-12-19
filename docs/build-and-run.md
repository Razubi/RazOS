# Build and Run Reference

Detailed reference for building, running, debugging and testing RazOS. If you
are new, read [Getting started](getting-started.md) first.

## Prerequisites

Linux (or WSL2 on Windows) is the supported host. Install dependencies with:

```bash
./scripts/install_deps.sh [-y]
```

Package lists live in `scripts/deps/` (`debian.txt`, `fedora.txt`,
`opensuse.txt`, `arch.txt`, `macos.txt`). The `i686-elf` cross toolchain is
built separately:

```bash
scons toolchain
# or
./scripts/setup_toolchain.sh <toolchain-dir>
```

## Build entry points

| Command | Use when |
|---|---|
| `./scripts/build_linux.sh [scons args...]` | Recommended on Linux/WSL: builds on a Linux-native filesystem and copies `build/` back |
| `scons [args...]` | Toolchain is built and the tree is on a fast Linux filesystem |
| `scons` on Windows | Automatically re-runs the build inside WSL (unless `RAZOS_NATIVE_BUILD=1`) |
| `./build-docker.sh [scons args...]` | No local toolchain; Docker or Podman is available |

Examples:

```bash
./scripts/build_linux.sh
./scripts/build_linux.sh config=release
./scripts/build_linux.sh imageType=floppy imageFS=fat12
scons -j$(nproc)
```

## SCons variables

Defaults are in `build_scripts/config.py`.

| Variable | Default | Values / notes |
|---|---|---|
| `config` | `debug` | `debug`, `release` |
| `arch` | `i686` | `i686` |
| `imageType` | `disk` | `disk`, `floppy` (floppy is fixed at 1.44 MB) |
| `imageFS` | `fat32` | `fat12`, `fat16`, `fat32`, `ext2` (FAT is the kernel-supported filesystem) |
| `imageSize` | `250m` | e.g. `100m`, `250m`, `1g` (ignored for floppy) |
| `toolchain` | `../.toolchains` | Directory containing `i686-elf/` |
| `mountMethod` | `mountless` | `mountless` (mtools/mkfs, no root), `guestfs` (libguestfs), `mount` (sudo losetup/mount) |
| `warnings` | `no` | `yes` adds `-Wall -Wextra` (there are existing warnings to clean up) |

The build defaults to one job per CPU; pass `-jN` to override. Incremental
builds use timestamp+content hashing (`Decider('MD5-timestamp')`) and an
implicit dependency cache.

## SCons targets

| Target | Action |
|---|---|
| (default) | Build everything: bootloader, kernel, userland, disk image |
| `scons run` | Build, then run the image in QEMU (`scripts/run.sh`) |
| `scons debug` | Build, then run QEMU paused with a GDB stub (`scripts/debug.sh`) |
| `scons bochs` | Build, then run in Bochs (`scripts/bochs.sh`) |
| `scons test` | Build, then run the shell smoke test (`scripts/smoke_test.sh`) |
| `scons toolchain` | Build the `i686-elf` cross toolchain |
| `scons -c` | Clean generated outputs |

`scons -h` lists the variables and targets.

## Outputs

Under `build/i686_debug/` (or the `config`/`arch` variant directory):

- `image.img` - the bootable disk image (default `disk`/FAT32)
- `kernel/kernel.elf` - the kernel
- `userland/*.elf` - user programs (`gui`, `shell`, `hello`, ...)
- `stage1_<imageFS>/` - stage 1 output for the chosen filesystem

`build/` is generated and disposable; it is not source of truth.

## Run

```bash
scons run
# or directly:
./scripts/run.sh disk build/i686_debug/image.img
./scripts/run.sh floppy build/i686_debug/image.img
```

QEMU is launched with `-debugcon stdio -m 64`; kernel log output appears in the
same terminal.

## Debug

```bash
scons debug
```

Runs QEMU with `-S -gdb stdio`, writes `.vscode/.gdb_script.gdb`, and starts
`gdb` with the kernel symbols. Requires `gdb`.

Alternative emulator:

```bash
scons bochs
```

Requires Bochs with legacy BIOS/VGABIOS images.

## Testing

| Command | Checks |
|---|---|
| `./scripts/smoke_test.sh [image]` | Boots headless, drives the shell via the QEMU monitor, checks the GUI title/banner, shell builtins, filesystem commands, `/dev`, tmpfs/procfs, redirection/sequencing, and `run /bin/date.elf` |
| `python3 scripts/regress_a01.py [all\|wheel\|drag\|fb\|usb\|pty]` | GUI/input regression scenarios against the built image |
| `./scripts/run_vga_test.sh` | MBR `0x55AA` boot signature of the default image |
| `./scripts/test_arakio.sh` | Launches `/bin/arakio.elf` from the shell and verifies output |

Environment overrides: `QEMU`, `IMAGE`, `BOOT_TIMEOUT` (regression scripts).

## Helper scripts

| Script | Purpose |
|---|---|
| `scripts/install_deps.sh` | Install host packages for the detected distro (or macOS) |
| `scripts/setup_toolchain.sh <dir>` | Download and build binutils + GCC for `i686-elf` |
| `scripts/build_linux.sh` | Rsync to a native Linux dir, run SCons, copy artifacts back |
| `scripts/run.sh <type> <image>` | Run QEMU with the right drive options |
| `scripts/debug.sh <type> <image>` | Run QEMU paused with GDB |
| `scripts/bochs.sh <type> <image>` | Run Bochs |
| `scripts/smoke_test.sh` | End-to-end shell smoke test |
| `scripts/regress_a01.py` | GUI/input regression scenarios |
| `scripts/gui_capture.sh` | Boot headless, capture the 80x25 GUI text frame, quit |
| `scripts/qtest.sh`, `qtrace.sh`, `key_test.sh` | Interactive QEMU monitor/key tracing helpers |
| `scripts/vga_dump.py`, `vga_cmd.py`, `qmon_raw.py` | VGA text dumps and raw monitor access |
| `scripts/img_to_iso.sh <floppy> <iso>` | El Torito CD image from a 1.44 MB floppy image (needs xorriso) |
| `scripts/test_arakio.sh` | Arakio game boot test |

## Environment variables

| Variable | Effect |
|---|---|
| `RAZOS_BUILD_DIR` | Where `build_linux.sh` builds (default `/run/user/<uid>/razos`) |
| `RAZOS_TOOLCHAIN` | Toolchain dir used by `build_linux.sh` (default `<repo>/../.toolchains`) |
| `RAZOS_WSL_DISTRO` | WSL distro used by the Windows SCons entry point |
| `RAZOS_NATIVE_BUILD=1` | Opt out of the automatic WSL delegation on Windows |
| `DOCKER=podman` | Force Podman for `build-docker.sh` |
| `QEMU`, `IMAGE`, `BOOT_TIMEOUT` | Overrides for the test scripts |

## Notes and gotchas

- `.gitattributes` enforces LF for text files. CRLF breaks the bash scripts.
- `SConstruct` forces `TMPDIR`/`TMP`/`TEMP` to `.wsltmp/` for spawned commands
  (created automatically).
- With `mountMethod=mountless` no root is needed: FAT images are created with
  `mkfs.fat` and populated with mtools (`mmd`/`mcopy`).
- If QEMU still holds the image, stop stale QEMU processes before rebuilding.
- The kernel continues booting even if FAT/disk initialization fails; disk
  programs just cannot load.
