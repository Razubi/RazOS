# Contributing to RazOS

Thanks for wanting to help. RazOS is a hobby OS, so contributions of all sizes
are welcome: bug reports, documentation fixes, test coverage, drivers, ports and
kernel work.

This guide covers the practical parts. For setup, see
[Getting started](getting-started.md); for the layout, see the
[Ecosystem map](ecosystem.md).

## Ways to contribute

- **Report bugs** with enough context to reproduce them (see below).
- **Improve docs** - the docs are in `docs/` and indexed in `docs/README.md`.
- **Add tests** - extend `scripts/smoke_test.sh` or the regression scenarios.
- **Fix small things** - warnings, edge cases, error handling, stale comments.
- **Build something new** - a driver, a userland program, a syscall, a port.
- **Port an application** - libuser is intentionally small but growing.

## Before you start

1. Read [Architecture](architecture.md) and, if your change touches the ABI,
   the [API overview](api/README.md).
2. Search the tree and the docs for existing work in that area - there may be a
   design note in `docs/audits/` or a spec.
3. For a large change, open an issue first describing the plan, so nobody
   duplicates or conflicts with it.

## Development workflow

```bash
# 1. Build and run the baseline first.
./scripts/install_deps.sh
scons toolchain
./scripts/build_linux.sh
scons run

# 2. Make your change on a branch.
git checkout -b my-change

# 3. Rebuild and test.
./scripts/build_linux.sh
./scripts/smoke_test.sh
python3 scripts/regress_a01.py all   # for GUI/input changes

# 4. Commit and send a patch / pull request.
```

Tips:

- Keep each commit one logical change; split refactors from behavior changes.
- If another change is in flight in your working tree, build a clean tree in a
  separate `git worktree` instead of stashing other people's work.
- Don't commit generated output (`build/`, `.sconsign.dblite`, `blob.asm`,
  `.wsltmp/`).

## Commit messages

Use an imperative subject line, optionally prefixed by the area, then a body
that explains *why*:

```text
FAT: roll back mirrored FAT writes on failure

If the second FAT copy fails to write, the first copy is left
inconsistent. Re-read the sector and restore the earlier copies
before returning the error.
```

- Subject: `area: what changed`, at most ~72 characters.
- Body: motivation, behavior change, and anything a reviewer should know
  (limitations, follow-ups).
- Reference issues/PRs when relevant.

## Code style

The codebase is C (freestanding kernel) and NASM. Match the surrounding code.

**Formatting**

- 4 spaces, no tabs. Allman braces (`{` on its own line) as in the existing
  kernel sources.
- Keep lines reasonably short (~100 chars).
- `#pragma once` in headers; include what you use.

**Kernel C**

- Fixed-width types from `<stdint.h>` (`uint32_t`, `int8_t`, ...).
- No libc in the kernel; use kernel helpers (`memory.h`, `string.h`-like
  functions provided by the kernel, `debug.h` logging).
- Return `0` on success and `-1` on error unless a count/position is more
  natural (document it in the header).
- Always check allocations (`pmm_alloc_frame`, `kmalloc`) for failure.
- Use existing primitives instead of open-coding hardware access:
  `i686_inb`/`i686_outb`, `paging_map_range_to`, `copy_from_user`,
  `user_range_ok`, `log_info`/`log_warn`/`log_err` with a `MODULE` name.
- User pointers must be validated with `user_range_ok` and copied with
  `copy_from_user`/`copy_to_user` where the path supports it.
- Free what you allocate on error paths; leave no half-initialized state.

**Userland C**

- Follow `src/userland/libuser` conventions (`wrap_err` for syscalls, `errno`
  on failure).
- Programs define `int main(int argc, char** argv, char** envp)` and let
  `crt0` handle exit.
- Prefer standard headers from `src/userland/include/` over raw syscalls.

## Checklists

### Adding a syscall

1. `src/libs/syscall/syscall.h` - add the `SYS_*` ID (next free number) and
   any structs/constants.
2. `src/kernel/arch/i686/isr.c` - implement the handler in the dispatcher
   switch: validate arguments, use `user_range_ok`/`copy_from_user`/
   `copy_to_user`, set `regs->eax`.
3. `src/userland/libuser/syscalls.c` - add the userland wrapper (use
   `wrap_err` when returning -1 + errno).
4. `src/userland/include/unistd.h` (or the appropriate header) - declare it.
5. `docs/api/syscalls.md` - add a row and any structures.
6. `scripts/smoke_test.sh` - add a shell-visible test if practical.
7. Build, run the smoke test, and test the error paths (bad pointer, bad fd).

### Adding a kernel driver

1. Create `src/kernel/drivers/<name>.c` and `.h` with an `*_initialize()`
   function (idempotent, best-effort).
2. Add it to `src/kernel/drivers/SConscript` if sources are listed explicitly.
3. Call initialization from `src/kernel/main.c` (HAL or driver section).
4. Log with a `MODULE` name; never make boot fail because an optional device
   is absent.
5. If it exposes a device node, wire it in `src/kernel/hal/vfs.c` and document
   it in `docs/architecture.md` / `docs/api/README.md`.

### Adding a userland program

1. Create `src/userland/<name>/` with the sources and a `main`.
2. Register it in `src/userland/SConscript` (`programs` list); it links against
   `libuser` and lands in `/bin/<name>.elf`.
3. Privileged or interactive programs may need a syscall; add it using the
   checklist above.
4. Document the program in `src/userland/README.md`.

### Adding a shell builtin

1. Add the command in `src/userland/shell/shell.c`.
2. Add it to `help`.
3. Cover it in `scripts/smoke_test.sh` if it is easy to drive.
4. Update [Userland and shell](userland.md).

## Tests

There are no unit tests. The expected verification is:

| Change area | Minimum check |
|---|---|
| Kernel, boot, FS, libc | `./scripts/build_linux.sh` + `./scripts/smoke_test.sh` (or `scons test`) |
| GUI, input, framebuffer, USB, terminal | Above + `python3 scripts/regress_a01.py all` |
| Bootloader / image | `./scripts/run_vga_test.sh` + boot in QEMU |

If QEMU cannot run in your environment, say so in the PR and describe what you
verified instead (build, static checks, reasoning).

## Documentation

- Update the relevant doc when behavior changes; stale docs are bugs.
- New documents must be added to the index in `docs/README.md`.
- `docs/audits/` is archival - don't rewrite history there, add new notes
  instead.
- Keep Markdown line endings LF (`.gitattributes` enforces this).

## Reporting bugs

Include:

- What you expected and what happened.
- Build configuration (`config`, `imageType`, `imageFS`, host OS/WSL).
- The QEMU command or script used.
- Kernel log output (the run scripts show `log_*` output via `-debugcon stdio`),
  a screenshot of the VGA text dump if relevant (`scripts/vga_dump.py`), and
  the crashing task/exception line if there is one.
- Steps to reproduce.

Security-sensitive issues (user pointer validation, privilege boundaries) are
best reported privately to the maintainers first; the project is a hobby OS,
so please be patient and constructive.

## License

RazOS is released into the public domain under the Unlicense. By contributing
you agree that your changes are under the same terms. See `LICENSE`.
