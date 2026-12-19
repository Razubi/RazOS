# RazOS Syscall API

## ABI (i386, `int 0x80`)

- Interrupt vector: `0x80`
- Syscall number: `EAX`
- Arguments: `EBX`, `ECX`, `EDX` (arg1..arg3). The dispatcher currently extracts only three; no wrapper passes more.
- Return value: `EAX` (negative = error)

Source of truth:
- `src/libs/syscall/syscall.h` (IDs/constants/structs)
- `src/kernel/arch/i686/isr.c` (kernel dispatcher)
- `src/userland/libuser/syscalls.c` (userland wrappers)

## File descriptors

- `0` `FD_STDIN`
- `1` `FD_STDOUT`
- `2` `FD_STDERR`
- `3` `FD_DEBUG`
- `4` `FD_SERIAL`

## Syscalls (current)

| # | Name | Args (high level) | Return | Notes |
|---:|---|---|---|---|
| 0 | `SYS_EXIT` | `status` | does not return | Terminates current task |
| 1 | `SYS_WRITE` | `fd, buf, len` | bytes written / -1 | VFS-backed write |
| 2 | `SYS_GET_TICKS` | - | tick count | Monotonic timer ticks |
| 3 | `SYS_YIELD` | - | 0 | Cooperative yield |
| 4 | `SYS_READ` | `fd, buf, len` | bytes read / 0 / -1 | VFS-backed read |
| 5 | `SYS_OPEN` | `path, flags` | fd / -1 | FAT/VFS open |
| 6 | `SYS_CLOSE` | `fd` | 0 / -1 | Close fd |
| 7 | `SYS_EXEC` | `path, argv, envp` | no return / -1 | Replaces current process image |
| 8 | `SYS_GETPID` | - | pid | Current process id |
| 9 | `SYS_SLEEP` | `ticks` | 0 | Sleep for N ticks |
| 10 | `SYS_SPAWN` | `path, argv, envp` | child pid / -1 | Creates new process |
| 11 | `SYS_WAITPID` | `pid, status_ptr, options` | child pid / 0 / -1 | `WNOHANG` supported |
| 12 | `SYS_READDIR` | `path, index, out` | 1/0/-1 | 1=entry, 0=end |
| 13 | `SYS_MEMINFO` | `total_frames_ptr, free_frames_ptr` | 0 / -1 | PMM frame counts (4 KiB frames) |
| 14 | `SYS_GETPPID` | - | ppid | Parent process id |
| 15 | `SYS_KILL` | `pid, sig` | 0 / -1 | Sends signal `sig` (0 = existence check) |
| 16 | `SYS_PS` | `out_array, max` | count / -1 | Process table snapshot |
| 17 | `SYS_LSEEK` | `fd, offset, whence` | pos / -1 | `SEEK_SET/CUR/END` |
| 18 | `SYS_STAT` | `path, out` | 0 / -1 | File metadata |
| 19 | `SYS_FSTAT` | `fd, out` | 0 / -1 | File metadata by fd |
| 20 | `SYS_GETCWD` | `buf, size` | len / -1 | Per-process CWD |
| 21 | `SYS_CHDIR` | `path` | 0 / -1 | Per-process CWD |
| 22 | `SYS_UNLINK` | `path` | 0 / -1 | Remove file |
| 23 | `SYS_MKDIR` | `path` | 0 / -1 | Create directory |
| 24 | `SYS_RMDIR` | `path` | 0 / -1 | Remove directory |
| 25 | `SYS_RENAME` | `old, new` | 0 / -1 | Rename/move |
| 26 | `SYS_TRUNCATE` | `path, new_size` | 0 / -1 | Resize file |
| 27 | `SYS_FDREADDIR` | `fd, out` | 1/0/-1 | Read dir entry from open dir fd |
| 28 | `SYS_DUP2` | `oldfd, newfd` | fd / -1 | Duplicate fd (VFS refactor support) |
| 29 | `SYS_PIPE` | `fds[2]` | 0 / -1 | Create pipe (VFS refactor support) |
| 30 | `SYS_SIGNAL` | `sig, handler, restorer` | old_disposition / -1 | `SIG_DFL`/`SIG_IGN` or handler VA; `restorer` is user `sigreturn` trampoline |
| 31 | `SYS_SIGRETURN` | `sigframe_ptr` | (restores saved frame) | Invoked by the user trampoline when a caught handler returns; `SyscallSigFrame` saved registers are restored |
| 32 | `SYS_SIGPROCMASK` | `set, how, old_out` | 0 / -1 | `how`: `SIG_BLOCK(0)`/`SIG_UNBLOCK(1)`/`SIG_SETMASK(2)`; `SIGKILL`/`SIGSTOP` unblockable |
| 33 | `SYS_IOCTL` | `fd(0), request, argp` | 0 / -1 | Termios `TCGETS`/`TCSETS` on console input; `ICANON`/`TECHO`/`TISIG` flags |
| 34 | `SYS_BRK` | `new_break` | old_break / -1 | Adjust process heap break; returns current break when `new_break == 0`; bounds-checked `[USER_HEAP_BASE, USER_HEAP_MAX]` minus user-stack guard |
| 35 | `SYS_MOUSE` | `out` | 1 if event / 0 | `SyscallMouseEvent` - x/y cell coords, dx/dy, wheel, buttons (bit0=left, bit1=right, bit2=middle), pressed/released edge masks; -1 err. While a framebuffer mode is set, only the enabling task receives events |
| 36 | `SYS_PRESENT_FRAME` | `frame` | 0 / -1 | `SyscallFrame` - 80x25 text cells (char\|attr<<8) + hardware cursor; kernel diff-copies to VGA text memory |
| 37 | `SYS_TERMINAL_SESSION` | `req` | 0 / -1 | `SyscallTerminalSession` - mark a pipe pair as a PTY-like terminal session (winsize + termios flags; line discipline in VFS) |
| 38 | `SYS_FB_INFO` | `out` | 0 / -1 | `SyscallFbInfo` - framebuffer geometry/active/mode_set |
| 39 | `SYS_FB_ENABLE` | `mode` | 0 / -1 | 0=1024x768x32, 1=1280x720x32, -1=disable + restore text |
| 40 | `SYS_FB_BLIT` | `blit` | 0 / -1 | `SyscallFbBlit` - copy w*h `0x00RRGGBB` pixels (clipped) |
| 41 | `SYS_FB_TEXT` | `text` | 0 / -1 | `SyscallFbText` - render a cols x rows text-cell grid into the framebuffer with the captured VGA font |
| 42 | `SYS_INPUT_NEXT` | `out` | 1 if event / 0 | `InputEvent` - unified queue (KEY=1 byte/sentinel, MOUSE=2 snapshot with seq/ticks); PS/2 and USB HID producers |

## Data structures

Defined in `src/libs/syscall/syscall.h`:

- `SyscallStat` - size, dir flag, mode, mtime
- `SyscallProcInfo` - pid, ppid, state, isUser, name
- `SyscallDirent` - name, size, isDir
- `SyscallMouseEvent` - mouse position (x,y in 80x25 cells), dx,dy, wheel, buttons
- `SyscallFrame` - 2000 packed text cells + cursor for `SYS_PRESENT_FRAME`
- `SyscallTerminalSession` / `SyscallWinSize` - terminal-session marking and `TIOCGWINSZ`/`TIOCSWINSZ`
- `SyscallFbInfo` / `SyscallFbBlit` / `SyscallFbText` - framebuffer query, pixel blit, text-grid render
- `InputEvent` - unified input queue event (`seq`, `ticks`, `type`, position/deltas/wheel/buttons/edges, `key`)
- `SyscallSigFrame` - saved user registers for signal delivery / `SYS_SIGRETURN`

## Flags / constants

- Open flags: `O_RDONLY`, `O_WRONLY`, `O_RDWR`, `O_CREAT`, `O_TRUNC`, `O_APPEND`
- Seek: `SEEK_SET`, `SEEK_CUR`, `SEEK_END`
- waitpid: `WNOHANG`

## Behavior and safety notes

- Invalid/unsupported syscalls return `-1`.
- Pointer-taking syscalls perform basic user-range/string validation and probe user buffers in key paths.
- This is not yet a full fault-safe `copyin/copyout` implementation for every kernel path.
- Filesystem mutation/pipe/dup behavior is present in the working tree but should be treated as evolving and tested before relying on it.
