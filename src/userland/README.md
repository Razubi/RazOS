# RazOS userland

Programs are small statically-linked ELF32 executables loaded at
`0x40000000`, built by `src/userland/SConscript` into `/bin/<name>.elf`
on the disk image. The kernel embeds and auto-starts `gui` (the first
program listed); `gui` spawns `/bin/shell.elf` as a child over pipes.
Everything else is launched from the shell by name
(`/bin` is searched via `PATH`), by path, or explicitly with `run`.

## Programs

| Program | Description |
|---|---|
| `shell` | Interactive shell (spawned by `gui` inside its terminal window). Builtins: `help clear echo ls cat run mem ps kill jobs fg wait ticks sleep pid uname cd pwd touch rm mkdir rmdir mv stat env export unset sh exit`. |
| `mico` | Vim-inspired text editor. Start with `mico <file>`. NORMAL/INSERT/COMMAND/SEARCH modes, `hjkl` + arrows, counts (`5j`, `3dd`), word motions (`w b e`, `dw`, `cw`), multi-level undo/redo, `/` search, `?` help. Save with `:w` or Ctrl+S; quit with `:q`/`:wq`/`ZZ`. Limits: 512 lines × 120 cols. |
| `ls` | List directory entries (standalone; shell `ls` is a builtin with the same behavior). |
| `cat` | Print files to stdout; with no arguments copies stdin (useful in pipelines). |
| `echo` | Print arguments (`echo -n` suppresses the trailing newline). |
| `hello` | Demo program exercising write/read/ticks/yield and argv printing. |
| `gui` | Default program (embedded, starts at boot): windowed desktop hosting the shell in a terminal window. Wheel/drag scrolls the scrollback; typing goes to the shell; click `[X]` or Ctrl+Q quits. |

## Shell language

- Tokenization handles single/double quotes and backslash escapes.
- Expansion: `$VAR`, `${VAR}`, `$?` (last exit status).
- Pipelines: `cat file | cat`, external or builtin stages.
- Redirection: `>`, `>>`, `<` for any command (via `dup2`).
- Sequencing: `;`, `&&`, `||`; trailing `&` backgrounds an external command.
- Environment: `export K=V`, `unset K`, `env`; `PATH` (default `/bin`) is
  searched for bare command names (`<dir>/<name>.elf` then `<dir>/<name>`).
- Line editing: cursor movement (arrows/Home/End/Delete), history
  (Up/Down — the mouse wheel also steps through history at the prompt),
  tab completion against CWD, Ctrl+U/Ctrl+K/Ctrl+A/Ctrl+E,
  Ctrl+L redraw, Ctrl+C cancel line.
- `sh <script>` runs a script file; `shell <script>` as argv[1] does the
  same at startup.

## libuser API

`libuser.a` provides the syscall wrappers (`unistd.h`: read/write/open/
close/lseek/stat/fstat/getcwd/chdir/unlink/mkdir/rmdir/rename/truncate/
dup/dup2/pipe/spawn/execve/execvp/waitpid/kill/ps/...), a tiny stdio
(`stdio.h`: `printf` family to stdout, unbuffered `FILE*` via
`fopen/fread/fwrite/fgets/fprintf/snprintf`), `string.h`, `stdlib.h`
(including a heap `malloc` grown via `sbrk`/`SYS_BRK`; anonymous
`mmap`/`munmap`/`mprotect` via `SYS_MMAP`/`SYS_MUNMAP` for port compatibility), `errno.h`
(`errno`, `strerror`, `perror`; `wrap_err` maps the kernel's
negative errno into `errno` for the wrappers that use it; a few pure queries
such as `getpid` always succeed), `time.h` (tick-based `time`/`clock`/
`sleep`/`usleep`), and `fcntl.h` (open flags). Programs define
`int main(int argc, char** argv, char** envp)`; `crt0` exits with
`main`’s return value.

Known limits: no `fork`, threads, sockets, or dynamic linking;
`read()` blocks until data is available (`read_raw()` offers a
non-blocking single attempt); file descriptors are
per-process with spawn inheritance, but ELF loading is slow under
emulation because the kernel reads files sector-by-sector.
