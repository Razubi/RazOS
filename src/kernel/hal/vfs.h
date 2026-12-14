#pragma once
#include <stdint.h>
#include <stddef.h>
#include <syscall/syscall.h>

typedef int fd_t;

#define VFS_FD_STDIN    FD_STDIN
#define VFS_FD_STDOUT   FD_STDOUT
#define VFS_FD_STDERR   FD_STDERR
#define VFS_FD_DEBUG    FD_DEBUG
#define VFS_FD_SERIAL   FD_SERIAL

// File descriptors for FAT-backed files start here.
#define VFS_FD_FAT_BASE 5
#define VFS_MAX_FDS     16

#define VFS_PATH_MAX    128

int VFS_Write(fd_t file, uint8_t* data, size_t size);
int VFS_Read(fd_t file, uint8_t* data, size_t size);

// Resolve `path` (possibly relative) against the current task's CWD into a
// normalized absolute path in `out`. Returns 0 on success, -1 on error.
int VFS_ResolvePath(const char* path, char* out, size_t outSize);

// Open a file at `path` on the FAT volume with O_* flags. Returns a new file
// descriptor (>= 0) or -1 on failure.
fd_t VFS_Open(const char* path, int flags);

// Close a file descriptor opened with VFS_Open. Returns 0 on success, -1 if
// the fd is invalid.
int VFS_Close(fd_t file);

// Seek on an open FAT file. whence: SEEK_SET/CUR/END. Returns new position
// or -1.
int VFS_Lseek(fd_t file, int32_t offset, int whence);

// Stat by path / by fd. Returns 0 on success, -1 on error.
int VFS_Stat(const char* path, SyscallStat* out);
int VFS_Fstat(fd_t file, SyscallStat* out);

// Current working directory of the calling task. Returns length or -1.
int VFS_GetCwd(char* buf, size_t size);

// Change CWD after verifying the target is a directory. 0 ok, -1 err.
int VFS_Chdir(const char* path);

// Filesystem mutations (paths resolved against CWD). 0 ok, -1 err.
int VFS_Unlink(const char* path);
int VFS_Mkdir(const char* path);
int VFS_Rmdir(const char* path);
int VFS_Rename(const char* oldPath, const char* newPath);
int VFS_Truncate(const char* path, uint32_t newSize);

// Directory enumeration by path (index-based; legacy shell `ls`).
// Returns 1 entry written, 0 end, -1 error.
int VFS_Readdir(const char* path, uint32_t index, SyscallDirent* out);

// Directory enumeration by open directory fd (sequential; lseek(fd,0,SEEK_SET)
// restarts). Returns 1 entry, 0 end, -1 error.
int VFS_FdReaddir(fd_t file, SyscallDirent* out);

// Duplicate `oldfd` onto `newfd` in the current process's table (closing any
// entry previously at newfd). If newfd < 0, allocate the lowest free fd
// (dup() semantics). Returns the resulting fd or -1.
int VFS_Dup2(fd_t oldfd, fd_t newfd);

// Create a pipe: fills fds[0] (read end) and fds[1] (write end) in the current
// process's table. Returns 0 on success, -1 on error.
int VFS_Pipe(fd_t fds[2]);

// --- Terminal session (PTY-like pair built from two ordinary pipes) ---
//
// A terminal session links the two pipes a babysitting parent (the GUI)
// creates for a child shell: master_write_fd is the write end of the
// input pipe (parent -> child stdin) and master_read_fd is the read end
// of the output pipe (child stdout -> parent). Marking them tags both
// underlying pipe objects with a shared session id, a stored window size
// and raw-mode termios flags, and records which side (master/slave) each
// fd in the current table belongs to. The peer ends found in the current
// table are tagged slave, so a subsequent dup2 + spawn (VFS_InheritFds
// copies the whole entry) carries the slave side into the child.
// Ordinary pipes created by VFS_Pipe are never tagged and are unaffected.
// Mark before dup2-ing the slave ends onto 0/1 (the GUI sequence).
//
// cols/rows of 0 select the defaults below (the GUI viewport size).
// Returns 0 on success, -1 on error (bad fd, wrong end, pipes already
// part of a terminal session, or both fds on the same pipe).
#define VFS_TERMINAL_DEFAULT_COLS   61
#define VFS_TERMINAL_DEFAULT_ROWS   16

// Which end of a terminal session an fd belongs to.
#define VFS_TERM_SIDE_NONE    0
#define VFS_TERM_SIDE_MASTER  1   // parent (GUI) end
#define VFS_TERM_SIDE_SLAVE   2   // child (shell stdin/stdout) end

// Linux winsize layout (ws_row first). Kept structurally identical to the
// SyscallWinSize the integrator adds to syscall.h for TIOCGWINSZ/TIOCSWINSZ.
typedef struct
{
    uint16_t ws_row;
    uint16_t ws_col;
    uint16_t ws_xpixel;
    uint16_t ws_ypixel;
} VFS_WinSize;

#define VFS_TIOCGWINSZ  0x5413
#define VFS_TIOCSWINSZ  0x5414

int VFS_MarkTerminalSession(fd_t master_write_fd, fd_t master_read_fd,
                            uint16_t cols, uint16_t rows);

// 1 if `fd` (current process) is an end of a terminal session, else 0.
int VFS_TerminalIsTerminal(fd_t fd);

// VFS_TERM_SIDE_* for `fd`, or VFS_TERM_SIDE_NONE if not a terminal fd.
int VFS_TerminalSide(fd_t fd);

// Stored window size for a terminal fd (current process). 0 ok, -1 error.
int VFS_TerminalGetWinsize(fd_t fd, VFS_WinSize* out);

// Update the window size for the whole session (both pipes) via any of
// its fds. cols/rows of 0 select the defaults. 0 ok, -1 error.
int VFS_TerminalSetWinsize(fd_t fd, uint16_t cols, uint16_t rows);

// Kernel-side ioctl dispatcher for terminal fds: TIOCGWINSZ/TIOCSWINSZ
// and TCGETS/TCSETS (arg points to a VFS_WinSize / uint32_t termios flags
// in kernel space; the syscall layer copies to/from user). TCGETS returns
// the stored flags (default 0 = raw); TCSETS stores the masked flags
// (ICANON|TECHO|TISIG) and they take effect on the master->slave write
// path in VFS_Write: TECHO echoes into the peer pipe, ICANON line-buffers
// until '\n'/Ctrl+D (erase edits, Ctrl+C discards), TISIG turns Ctrl+C
// into SIGINT to the recorded slave pid (Scheduler_SendSignal). Slave
// reads and ordinary pipes are never disciplined, and flags==0 keeps the
// historical raw byte-stream behavior. Returns 0 on success, -1 if `fd`
// is not a terminal fd or the request is unsupported (caller should fall
// back to its existing handling, e.g. fd 0 keyboard).
int VFS_Ioctl(fd_t fd, unsigned long request, void* arg);

// Copy the parent process's FD table into a freshly spawned child's slot
// (shared file descriptions; spawn inheritance semantics).
void VFS_InheritFds(int parentSlot, int childSlot);

// Close every fd owned by the given scheduler slot and reset its table to
// the default device fds. Called on process exit and slot reuse.
void VFS_CloseAllForSlot(int slot);
void VFS_ResetProcessFds(int slot);
