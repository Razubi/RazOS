# Contributing

See [docs/contributing.md](docs/contributing.md) for the full guide: workflow,
code style, commit conventions and checklists for adding syscalls, drivers,
userland programs and shell builtins.

Quick version:

```bash
./scripts/install_deps.sh
scons toolchain
./scripts/build_linux.sh
./scripts/smoke_test.sh
```

RazOS is public domain (Unlicense); contributions are under the same terms.
