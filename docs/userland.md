# RazOS Userland

## Runtime model

- User programs run in ring 3 and use `int 0x80` syscalls.
- Programs are ELF binaries loaded by the kernel (from embedded image / disk image paths).
- The primary interactive user program is `gui` (embedded at boot); it spawns the shell (`/bin/shell.elf`) as a child over pipes and renders output in a terminal window. Typing goes to the shell; mouse wheel scrolls scrollback; Ctrl+Q quits.

## Components

- `src/userland/libuser/crt0.c` - user entry/startup glue
- `src/userland/libuser/syscalls.c` - syscall wrappers
- `src/userland/libuser/` - minimal libc-like helpers (`stdio`, `string`, `malloc`, etc.)
- `src/userland/shell/` - interactive shell
- `src/userland/hello/` - sample program

## Shell

The GUI starts on boot; once the shell child prints, a `<cwd>$ ` prompt appears inside the terminal window.

Built-ins (current):
- `help` - list commands
- `clear` - clear screen
- `echo` - print arguments (`echo -n` suppresses trailing newline)
- `ls [path]` - list directory
- `cat <path...>` - print file contents (no args: copy stdin)
- `mem` - show memory usage
- `ps` - list processes
- `kill` - send signal: `kill [-SIG] <pid>|%job`
- `jobs` / `fg` / `wait` - job control
- `cd [path]` / `pwd` - change/show current directory
- `mkdir <path>` / `rmdir <path>` / `rm <path>` / `touch <path>` - basic filesystem operations
- `mv` / `stat` - rename / show file metadata
- `ticks` / `sleep <ticks>` - timer utilities
- `pid` / `uname` - process/system info
- `run <path>` - spawn an ELF program and wait for it
- `env` / `export K=V` / `unset K` - environment
- `sh <script>` - run a shell script
- `exit` - exit shell

Shell language: quotes + backslash escapes; `$VAR`, `${VAR}`, `$?` expansion;
pipelines `|`; redirection `>`, `>>`, `<`; sequencing `;`, `&&`, `||`; trailing
`&` backgrounds; `PATH` (default `/bin`) search. `Up/Down` walk history at
the prompt. The shell also parses wheel keys for history, but in GUI mode the
GUI is the sole wheel consumer (wheel scrolls the terminal viewport), so wheel
history is only available when the shell runs on the raw console. Tab completes;
Ctrl+U/Ctrl+K/Ctrl+A/Ctrl+E, Ctrl+L, Ctrl+C.

Notes:
- Command behavior depends on VFS/FAT availability.
- Filesystem mutation commands are present but should be validated for your image/workflow.

## Process behavior

- `spawn()` creates a child process and returns its PID.
- `exec()` replaces the current process image.
- `waitpid()` waits for a child and returns exit status.
- User-mode page faults terminate the offending process (kernel stays up).
