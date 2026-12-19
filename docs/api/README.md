# RazOS API Overview

This is the starting point for writing C programs that run on RazOS. The full
syscall list is in the [Syscall reference](syscalls.md).

## How a program talks to the OS

```text
 your program
   uses <stdio.h>, <stdlib.h>, <unistd.h>, <sys/mman.h>, ...
        |
        v
 libuser  (src/userland/libuser)  +  crt0
   thin POSIX-ish wrappers, minimal libc
        |
        v
 int 0x80  (EAX = syscall number, EBX/ECX/EDX = args)
        |
        v
 kernel dispatcher (src/kernel/arch/i686/isr.c)
        |
        v
 VFS / FAT / scheduler / drivers ...
```

- The shared ABI header is `src/libs/syscall/syscall.h` (installed to programs
  as `<syscall/syscall.h>`).
- `libuser` provides the functions declared in `src/userland/include/`.
- Programs are statically linked ELF32 executables loaded at `0x40000000`.
  There is no dynamic linking.

## Available headers

| Header | Contents |
|---|---|
| `stdio.h` | `printf` family, unbuffered `FILE*` (`fopen`, `fread`, `fwrite`, `fseek`, `ftell`, ...), `remove`, `rename` |
| `stdlib.h` | `malloc`/`calloc`/`realloc`/`free`, `sbrk`, number parsing (`atoi`, `strtol`, `strtod`, ...), `abs`, `rand`/`srand`, `qsort`/`bsearch`, `exit`, `system` |
| `string.h` | `strlen`, `strcpy`, `strcmp`, `strtok`, `strdup`, `strstr`, `memcpy`, `memset`, `memchr`, ... |
| `math.h` | `fabs`, `floor`, `ceil`, `fmod`, `sqrt`, `pow`, `sin`, `cos`, `tan`, `atan`, `atan2`, `ldexp`, `frexp` and float variants |
| `ctype.h` | Character classification macros/functions |
| `unistd.h` | Process, file, directory, time and syscall wrappers (`read`, `write`, `open`, `spawn`, `execve`, `waitpid`, `pipe`, `dup2`, `getcwd`, `chdir`, framebuffer, ...) |
| `fcntl.h` | Open flags (`O_RDONLY`, `O_CREAT`, ...) |
| `errno.h` | `errno`, `strerror`, `perror` |
| `time.h` | Tick-based `time`, `clock`, `sleep`, `usleep`, `get_time` (RTC) |
| `signal.h` | Signal numbers and `signal`-style API |
| `setjmp.h` | `setjmp`/`longjmp` |
| `sys/mman.h` | Anonymous `mmap`/`munmap`/`mprotect` |
| `syscall/syscall.h` | Raw syscall IDs and structures shared with the kernel |

Anything not listed may not exist yet. Check `src/userland/include/` before
assuming a POSIX function is available.

## Conventions

- **Return values**: many wrappers return `-1` on error and set `errno`
  (mapped by `wrap_err` from the kernel's negative result). Pure queries such
  as `getpid` always succeed. Reads/writes return byte counts.
- **Pointers are user pointers.** The kernel validates ranges for most
  pointer-taking syscalls, but not every path is fully fault-safe. Passing a
  wild pointer can still take down your process (or worse) - keep buffers
  valid.
- **File descriptors** start at `0` stdin, `1` stdout, `2` stderr, plus
  `3` debug and `4` serial. `open` returns the next free descriptor. Spawned
  children inherit descriptors (pipes and redirection rely on this).
- **No threads, `fork`, sockets or dynamic linking.** Use `spawn`/`exec` and
  `waitpid` for processes, and `pipe`/`dup2` for IPC and redirection.
- **Signals** are supported for a subset of POSIX signals via
  `signal`/`kill`/`sigprocmask`.
- **Time** is 100 Hz tick based; `get_ticks()` is monotonic, `get_time()` reads
  the RTC.
- **The heap** is `sbrk`-backed (`malloc`) and page granular. Anonymous
  `mmap` gives page-mapped regions tracked as VMAs, separate from the heap.
- **The framebuffer** is opt-in: `fb_enable(mode)` sets a graphics mode, then
  either `fb_blit`/`fb_text` copies or `fb_map` for direct rendering.

## Hello world

```c
#include <stdio.h>

int main(int argc, char** argv, char** envp)
{
    (void)argc; (void)argv; (void)envp;
    printf("Hello from RazOS!\n");
    return 0;
}
```

Build it as a userland program (see [Contributing](../contributing.md#adding-a-userland-program)),
or compile it on the OS with TinyCC:

```text
tcc /hello.c -o /hello.elf
run /hello.elf
```

## Using a raw syscall

Prefer the libuser wrapper when one exists.

```c
#include <syscall/syscall.h>
#include <stdint.h>

static inline int sys_write(int fd, const void* buf, uint32_t len)
{
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(SYS_WRITE), "b"(fd), "c"(buf), "d"(len)
                     : "memory");
    return ret;
}
```

## Allocating memory with mmap

```c
#include <sys/mman.h>
#include <string.h>

void* buf = mmap(0, 1 << 20, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
if (buf == MAP_FAILED) {
    /* out of memory or unsupported flags */
}
memset(buf, 0, 1 << 20);
/* ... */
munmap(buf, 1 << 20);
```

`mmap` is anonymous-only for now; `mprotect` does not enforce protection.

## Drawing to the framebuffer

```c
#include <unistd.h>
#include <syscall/syscall.h>

if (fb_enable(FB_MODE_1280x720x32) == 0) {
    SyscallFbMap m;
    if (fb_map(&m) == 0) {
        volatile uint32_t* px = (volatile uint32_t*)m.addr;
        /* pixel (x, y): px[y * (m.pitch / 4) + x] = 0x00RRGGBB; */
    }
}
```

Without `fb_map` you can stay in kernel-mediated copies with `fb_blit`.

## Starting another program

```c
#include <unistd.h>

char* argv[] = { "/bin/hello.elf", 0 };
int pid = spawn("/bin/hello.elf", argv, 0);
if (pid > 0) {
    int status = 0;
    waitpid(pid, &status, 0);
}
```

## Where to go next

- [Syscall reference](syscalls.md) - every syscall with arguments and notes
- [Userland and shell](../userland.md) - programs and the shell language
- [`src/userland/README.md`](../../src/userland/README.md) - libuser details and program list
- [Architecture](../architecture.md) - what happens on the kernel side
- [Contributing](../contributing.md) - extending the API
