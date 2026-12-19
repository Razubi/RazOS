#pragma once
#include <stdint.h>
#include <stddef.h>

// Minimal POSIX-like syscall wrappers backed by int 0x80.

typedef int ssize_t;

// Environment pointer: set by crt0 from the initial stack's envp.
// Entries are "name=value" strings.
extern char** environ;

// Look up `name` in the environment. Returns a pointer to the value, or
// NULL if not set. NULL-safe for any NULL argument.
char* getenv(const char* name);

// Write `count` bytes from `buf` to `fd`. Returns bytes written, or -1 on error.
int write(int fd, const void* buf, size_t count);

// Read up to `count` bytes from `fd` into `buf`. Returns bytes read, or 0 when
// no data is available (non-blocking).
int read(int fd, void* buf, size_t count);

// Terminate the calling process. Does not return.
void exit(int status) __attribute__((noreturn));

// Voluntarily give up the rest of the current time slice.
void yield(void);

// Monotonic tick counter since boot (100 Hz at present).
uint32_t get_ticks(void);

// Current process id.
int getpid(void);

// Sleep for approximately `ticks` timer ticks (100 Hz).
void sleep_ticks(uint32_t ticks);

// Open `path` on the FAT filesystem. Returns a new file descriptor (>= 0) or
// -1 on failure.
int open(const char* path);

// Close `fd`. Returns 0 on success, -1 on error.
int close(int fd);

// Duplicate `oldfd` onto `newfd` (closing newfd's previous entry first).
// dup(fd) allocates the lowest free fd. Return the new fd, or -1.
int dup2(int oldfd, int newfd);
int dup(int fd);

// Create a pipe: fds[0] is the read end, fds[1] the write end. 0 ok, -1 err.
int pipe(int fds[2]);

// Load and execute the program at `path` as a new ring-3 task, replacing the
// calling task. Does not return on success; returns -1 on failure.
int exec(const char* path);

// execve(path, argv, envp): replace the calling process image. `argv` must be
// NULL-terminated; if NULL, it defaults to {path, NULL}. `envp` may be NULL.
// Does not return on success; returns -1 on failure.
int execve(const char* path, char* const argv[], char* const envp[]);

// execvp(file, argv): like execve, but searches $PATH when `file` has no '/'.
// Does not return on success; returns -1 on failure.
int execvp(const char* file, char* const argv[]);

// spawn(path, argv, envp): load `path` as a new child process without replacing
// the caller. `argv` may be NULL (defaults to {path, NULL}); `envp` may be
// NULL. Returns the child PID on success, or -1 on failure.
int spawn(const char* path, char* const argv[], char* const envp[]);

// Wait for a child process. `pid` is a specific child PID, or -1 for any
// child. If `status` is non-NULL, the child's exit status is stored there.
// With WNOHANG, returns 0 instead of blocking when no matching child has
// exited yet. Otherwise returns the reaped child's PID, or -1 on error.
int waitpid(int pid, int* status, int options);

// Equivalent to waitpid(-1, status, 0).
int wait(int* status);

#include <syscall.h>
// Read a directory entry. Returns 1 if entry written, 0 if end, -1 on error.
int readdir(const char* path, unsigned int index, SyscallDirent* out);

// Open with O_* flags (O_RDONLY/O_WRONLY/O_RDWR/O_CREAT/O_TRUNC/O_APPEND).
int open_flags(const char* path, int flags);

// Create/truncate a file for writing (O_WRONLY|O_CREAT|O_TRUNC).
int creat(const char* path);

// Seek: whence SEEK_SET(0)/SEEK_CUR(1)/SEEK_END(2). Returns new position or -1.
int lseek(int fd, int offset, int whence);

// Stat by path / by fd into SyscallStat {size, isDir}.
int stat(const char* path, SyscallStat* out);
int fstat(int fd, SyscallStat* out);

// Working directory (per-process, kernel-backed).
int getcwd(char* buf, unsigned int size);
int chdir(const char* path);

// Filesystem mutations. Return 0 on success, -1 on error.
// mkdir's mode is accepted for POSIX compatibility; FAT has no permission bits.
int unlink(const char* path);
int mkdir(const char* path, unsigned int mode);
int rmdir(const char* path);
int rename(const char* oldPath, const char* newPath);
int truncate(const char* path, unsigned int newSize);

// Directory-as-fd enumeration (opendir == open_flags(path, O_RDONLY)).
int opendir(const char* path);

// Sequential readdir on an open directory fd. 1 entry, 0 end, -1 error.
// lseek(fd, 0, SEEK_SET) restarts enumeration.
int readdir_fd(int fd, SyscallDirent* out);

// Get physical memory info (frames). frameSize is 4096.
int meminfo(unsigned int* totalFrames, unsigned int* freeFrames);

int getppid(void);
// Send signal `sig` to `pid` (sig==0: existence check). Returns 0/-1.
int kill(int pid, int sig);
int ps(SyscallProcInfo* out, int max);

// Non-blocking single read attempt: bytes read, -11 if it would block, -1 err.
int read_raw(int fd, void* buf, size_t count);

// Non-blocking single write attempt: bytes written, -11 if it would block, -1 err.
int write_raw(int fd, const void* buf, size_t count);

// Poll mouse state: returns 1 and fills *out if movement/wheel/button state
// changed since the last poll, else 0 (-1 on error).
int mouse_read(SyscallMouseEvent* out);

// Present a full 80x25 text-mode frame (SYS_PRESENT_FRAME, SyscallFrame in
// syscall.h; cell = char | attr<<8). Returns 0 on success, -1 if the syscall
// is unavailable (callers may fall back to ANSI output on stdout).
int present_frame(const SyscallFrame* frame);

// Mark a pipe pair as a terminal session (SYS_TERMINAL_SESSION): master_write_fd
// is fed to the child's stdin, master_read_fd receives the child's stdout.
// cols/rows are the terminal size (0 = kernel default 61x16). 0 ok, -1 error.
int terminal_session(int master_write_fd, int master_read_fd, unsigned short cols, unsigned short rows);

// Framebuffer (SYS_FB_INFO/ENABLE/BLIT; structs in syscall.h). fb_info fills
// mode/geometry (fb_active=0 until enabled), fb_enable(mode) sets the video
// mode (FB_MODE_* in syscall.h, FB_MODE_OFF restores text), fb_blit copies a
// w*h block of 0x00RRGGBB pixels, fb_text renders VGA text cells with the
// kernel font at a pixel scale.
int fb_info(SyscallFbInfo* out);
int fb_enable(int mode);
int fb_blit(const SyscallFbBlit* blit);
int fb_text(const SyscallFbText* text);

// Copy the kernel's captured 8x16 VGA font (256 glyphs; glyph c row r at
// out[c*32 + r]). Requires the framebuffer mode to be enabled. 0 ok, -1 error.
int fb_get_font(uint8_t* out);
int fb_map(SyscallFbMap* out);

// Unified input event queue (SYS_INPUT_NEXT; InputEvent in syscall.h).
// Returns 1 and fills *out, 0 if no event pending, -1 on error.
int input_next(InputEvent* out);

// Minimal ioctl (TCGETS/TCSETS on fd 0; see termios.h).
int ioctl(int fd, unsigned long request, void* arg);

// Power management (SYS_SHUTDOWN / SYS_REBOOT): request ACPI power-off or a
// machine reset. Each returns only if the request could not be honored.
void shutdown(void);
void reboot(void);
