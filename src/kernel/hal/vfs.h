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

// Copy the parent process's FD table into a freshly spawned child's slot
// (shared file descriptions; spawn inheritance semantics).
void VFS_InheritFds(int parentSlot, int childSlot);

// Close every fd owned by the given scheduler slot and reset its table to
// the default device fds. Called on process exit and slot reuse.
void VFS_CloseAllForSlot(int slot);
void VFS_ResetProcessFds(int slot);
