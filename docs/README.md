# RazOS Documentation

This folder documents the current RazOS implementation (source of truth: `src/`).

## Index

- [Architecture](architecture.md) - boot flow, kernel subsystems, memory/process model
- [Syscall API](api/syscalls.md) - `int 0x80` ABI and syscall reference
- [Userland & shell](userland.md) - user programs, shell commands, runtime behavior
- [Build & run](build-and-run.md) - build, image, QEMU/run notes
- [Audits & implementation notes](audits/) - historical codebase audits, fix logs, GUI modernization notes (archival; may describe older tree states)

## Scope / status

RazOS is experimental and actively changing. The docs describe the current working tree behavior, including known limitations.

Key current limitations:
- Identity-mapped 32 MiB memory model (not a full isolated VM)
- Partial syscall pointer-safety hardening (probes/range checks, not full copyin/copyout)
- FAT/VFS mutation paths exist but need broader correctness testing
