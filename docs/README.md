# RazOS Documentation

Welcome to the RazOS docs. This folder documents the current implementation
(source of truth: `src/`, `scripts/` and `build_scripts/`).

If you are new, pick a path below instead of reading everything in order.

## Learning paths

**I just want to build and run it**
1. [Getting started](getting-started.md)
2. [Build and run reference](build-and-run.md) (when you need options or debugging)

**I want to understand how the OS works**
1. [Architecture](architecture.md)
2. [Ecosystem map](ecosystem.md)
3. [Userland and shell](userland.md)

**I want to write programs for RazOS**
1. [API overview](api/README.md)
2. [Syscall reference](api/syscalls.md)
3. [`src/userland/README.md`](../src/userland/README.md) - libuser and program list
4. [`src/userland/tcc/README.md`](../src/userland/tcc/README.md) - compiling C on the OS

**I want to contribute**
1. [Contributing guide](contributing.md)
2. [Architecture](architecture.md) for the area you want to touch

## Index

| Document | What it covers |
|---|---|
| [Getting started](getting-started.md) | Prerequisites, toolchain, building, running, testing, troubleshooting |
| [Build and run reference](build-and-run.md) | SCons variables and targets, image options, helper scripts, outputs |
| [Ecosystem map](ecosystem.md) | The components of the project (kernel, ABI, libuser, apps, storage, toolchain, games) and how they connect |
| [Architecture](architecture.md) | Boot chain, kernel subsystems, memory/process model, VFS, syscall boundary |
| [API overview](api/README.md) | Userland programming model, conventions, examples |
| [Syscall reference](api/syscalls.md) | `int 0x80` ABI, syscall table, data structures, flags |
| [Userland and shell](userland.md) | Programs, shell builtins and language, process behavior |
| [Contributing](contributing.md) | Workflow, style, checklists for syscalls/drivers/programs, docs rules |
| [Update A-0.1](update-a-0-1.md) | Display/input architecture invariants (GUI presentation, mouse, sessions) |
| [RSF specification](rsf_spec.md) | Design of the planned Razberry Sized Filesystem |
| [Arakio game spec](arakio_game_spec.md) | Design document for the Arakio civilization game |
| [Audits and notes](audits/) | Historical audits, fix logs and GUI modernization notes (archival; may describe older tree states) |

## Status and known limitations

RazOS is experimental and actively changing. The docs describe the current
working tree behavior, including known limitations:

- Identity-mapped, shared address model (not a fully isolated VM). Anonymous
  `mmap` and a growable guarded user stack exist; file-backed/shared mappings
  and `fork` do not.
- Partial syscall pointer-safety hardening (range checks and user-buffer
  probing, not a complete fault-safe `copyin/copyout` for every kernel path).
- FAT/VFS mutation paths exist but need broader correctness testing.
- Single-core, 32-bit x86 only. No threads, sockets or dynamic linking.
- No networking stack.

## Documentation conventions

- Docs are Markdown with LF line endings (enforced by `.gitattributes`).
- `docs/audits/` is **archival**: it records past reviews and may not match the
  current tree. Prefer the documents listed above when they disagree.
- When behavior changes, update the relevant doc and add new documents to the
  index in this file.
