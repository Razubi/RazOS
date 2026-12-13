# Build and Run (RazOS)

## Prerequisites

Recommended: Linux or WSL.

The build scripts can install dependencies and build the i686-elf toolchain (see `scripts/`).

## Build

```bash
./scripts/build_linux.sh
```

This produces:
- `build/i686_debug/image.img`
- kernel and userland ELF/binary artifacts under `build/i686_debug/`

## Run (QEMU)

```bash
qemu-system-i386 -m 32 -drive file=build/i686_debug/image.img,format=raw,if=ide
```

## Docker build (alternative)

```bash
./build-docker.sh
```

## Smoke test

```bash
./scripts/smoke_test.sh build/i686_debug/image.img
```

Boots QEMU headless, dumps VGA text, and checks for the RazOS banner + shell prompt.

## Notes

- `build/` contains generated artifacts and may be dirty in local working trees.
- If QEMU locks the image, ensure stale QEMU processes are stopped before rebuilding/rerunning.
- For debugging, serial output and QEMU monitor can be used (see scripts in `scripts/`).
