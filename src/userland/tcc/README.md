# TinyCC on RazOS

TinyCC (TCC) lets you write, compile and run C programs directly on RazOS.
It is a complete compiler with its own assembler and linker, so the OS needs
no binutils to produce executables.

## Using it on the OS

Inside the RazOS shell (the GUI terminal):

```
tcc /hello.c -o /hello.elf      # compile and link
run /hello.elf                  # execute
tcc -c /hello.c -o /hello.o      # compile only
tcc /hello.o -o /hello.elf       # link an object file
```

The runtime is installed on the image:

| Path | Contents |
|------|----------|
| `/usr/include` | RazOS libc headers (`stdio.h`, `stdlib.h`, `unistd.h`, ...) |
| `/usr/lib/tcc/include` | TCC's own headers (`stdarg.h`, `stddef.h`, ...) |
| `/usr/lib/tcc/lib` | `crt1.o`, `crti.o`, `crtn.o`, `libc.a` |
| `/usr/lib/tcc/libtcc1.a` | TCC's target runtime (64-bit helpers, alloca) |

TCC is configured with `-B /usr/lib/tcc` by default (`CONFIG_TCCDIR` in
`razos/config.h`), so no extra flags are needed. `libc.a` is libuser (the OS
syscall wrappers and stdio) plus the compatibility shims in `razos/compat.c`.

## Layout

```
src/userland/tcc/
  src/     upstream TCC 0.9.27 sources (see VERSION)
  razos/   RazOS port glue
    config.h   hand-written replacement for configure's config.h
    compat.c   missing libc pieces (setjmp/longjmp, strtod, qsort, ...)
    crti.S     init-section stubs linked by TCC
    crtn.S
```

The port builds TCC ONE_SOURCE (`tcc.c` includes the whole compiler), links
it against libuser, and adds it to `/bin/tcc.elf` on the image. Headers and
runtime libraries are installed into the image by `src/userland/SConscript`
(see `EXTRA_IMAGE_FILES`).

## Port notes / differences from upstream

- Static linking only: RazOS has no dynamic loader (`CONFIG_TCC_ELFINTERP "-"`).
- `CONFIG_TCC_STATIC` (no `dlopen`) and `CONFIG_TCCBOOT` (no gdb backtrace or
  bounds-check runtime).
- Three `open()` call sites use `open_flags()` because RazOS's `open()` takes
  no flags argument (marked with `/* RazOS ... */` comments).
- `fill_local_got_entries()` returns early when no GOT relocations were
  created: a minimal libc can produce a `.got` without relocations, which
  upstream would dereference as NULL.
- `tcc -run` is not supported yet: it resolves program symbols against the
  TCC binary's own export table, which does not cover libuser yet.
