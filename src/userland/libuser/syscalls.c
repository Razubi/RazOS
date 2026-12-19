#include <time.h>
#include <unistd.h>
#include <syscall.h>
#include <errno.h>
#include <termios.h>
#include <string.h>

int errno;

// getenv: search the environment (set by crt0 from the initial envp)
// for an entry of the form "name=value".
char* getenv(const char* name)
{
    if (!name || !environ)
        return (char*)0;
    size_t nlen = strlen(name);
    if (nlen == 0)
        return (char*)0;
    for (char** e = environ; e; e++)
    {
        if (!*e)
            break;
        if (strncmp(*e, name, nlen) == 0 && (*e)[nlen] == '=')
            return (char*)(*e + nlen + 1);
    }
    return (char*)0;
}

static int wrap_err(int r)
{
    if (r < 0)
    {
        // Kernel results use the negative-errno convention (-1..-255);
        // anything else is an anomaly and maps to EIO.
        int e = -r;
        errno = (e >= 1 && e <= 255) ? e : EIO;
    }
    return r;
}

// int 0x80 with up to three arguments. The compiler keeps the arguments in
// ebx/ecx/edx because of the register constraints below; eax carries both the
// syscall number in and the result out.
static int syscall3(int number, int arg1, int arg2, int arg3)
{
    int result;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "b"(arg1), "c"(arg2), "d"(arg3)
                     : "memory");
    return result;
}

static int syscall1(int number, int arg1)
{
    int result;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "b"(arg1)
                     : "memory");
    return result;
}

static int syscall2(int number, int arg1, int arg2)
{
    int result;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "b"(arg1), "c"(arg2)
                     : "memory");
    return result;
}

int write(int fd, const void* buf, size_t count)
{
    int r;
    do {
        r = syscall3(SYS_WRITE, fd, (int)(uintptr_t)buf, (int)count);
        if (r == -11) // EAGAIN: pipe full; yield and retry (blocking write)
            yield();
    } while (r == -11 && count > 0);
    return wrap_err(r);
}

int read(int fd, void* buf, size_t count)
{
    int r;
    do {
        r = syscall3(SYS_READ, fd, (int)(uintptr_t)buf, (int)count);
        if (r == -11) // EAGAIN: stdin/serial/pipe would block; yield and retry
            yield();
    } while (r == -11 && count > 0);
    return wrap_err(r);
}

// Single non-blocking read attempt: returns bytes read, -11 if would block,
// or -1 on error. Used by poll loops (GUI) that also watch other events.
int read_raw(int fd, void* buf, size_t count)
{
    return syscall3(SYS_READ, fd, (int)(uintptr_t)buf, (int)count);
}

// Single non-blocking write attempt: bytes written, -11 if it would block
// (pipe full), or -1 on error. Used by the GUI when forwarding keystrokes.
int write_raw(int fd, const void* buf, size_t count)
{
    return syscall3(SYS_WRITE, fd, (int)(uintptr_t)buf, (int)count);
}

int mouse_read(SyscallMouseEvent* out)
{
    if (!out)
        return -1;
    return wrap_err(syscall1(SYS_MOUSE, (int)(uintptr_t)out));
}

int present_frame(const SyscallFrame* frame)
{
    if (!frame)
        return -1;
    return wrap_err(syscall1(SYS_PRESENT_FRAME, (int)(uintptr_t)frame));
}

int terminal_session(int master_write_fd, int master_read_fd, unsigned short cols, unsigned short rows)
{
    SyscallTerminalSession req;
    req.master_write_fd = master_write_fd;
    req.master_read_fd = master_read_fd;
    req.cols = cols;
    req.rows = rows;
    return wrap_err(syscall1(SYS_TERMINAL_SESSION, (int)(uintptr_t)&req));
}

int fb_info(SyscallFbInfo* out)
{
    if (!out)
        return -1;
    return wrap_err(syscall1(SYS_FB_INFO, (int)(uintptr_t)out));
}

int fb_enable(int mode)
{
    return syscall1(SYS_FB_ENABLE, mode);
}

int fb_blit(const SyscallFbBlit* blit)
{
    if (!blit)
        return -1;
    return wrap_err(syscall1(SYS_FB_BLIT, (int)(uintptr_t)blit));
}

int fb_text(const SyscallFbText* text)
{
    if (!text)
        return -1;
    return wrap_err(syscall1(SYS_FB_TEXT, (int)(uintptr_t)text));
}

int fb_get_font(uint8_t* out)
{
    if (!out)
        return -1;
    return wrap_err(syscall1(SYS_FB_GET_FONT, (int)(uintptr_t)out));
}

int fb_map(SyscallFbMap* out)
{
    if (!out)
        return -1;
    return wrap_err(syscall1(SYS_FB_MAP, (int)(uintptr_t)out));
}

int input_next(InputEvent* out)
{
    if (!out)
        return -1;
    return wrap_err(syscall1(SYS_INPUT_NEXT, (int)(uintptr_t)out));
}

void yield(void)
{
    (void)syscall1(SYS_YIELD, 0);
}

uint32_t get_ticks(void)
{
    return (uint32_t)syscall1(SYS_GET_TICKS, 0);
}

int open(const char* path)
{
    return wrap_err(syscall2(SYS_OPEN, (int)(uintptr_t)path, O_RDONLY));
}

int open_flags(const char* path, int flags)
{
    return wrap_err(syscall2(SYS_OPEN, (int)(uintptr_t)path, flags));
}

int creat(const char* path)
{
    return open_flags(path, O_WRONLY | O_CREAT | O_TRUNC);
}

int close(int fd)
{
    return wrap_err(syscall1(SYS_CLOSE, fd));
}

int dup2(int oldfd, int newfd)
{
    return wrap_err(syscall2(SYS_DUP2, oldfd, newfd));
}

int dup(int fd)
{
    return dup2(fd, -1);
}

int pipe(int fds[2])
{
    return wrap_err(syscall1(SYS_PIPE, (int)(uintptr_t)fds));
}

int execve(const char* path, char* const argv[], char* const envp[])
{
    char* default_argv[2];
    char* default_envp[1];

    if (argv == NULL)
    {
        default_argv[0] = (char*)path;
        default_argv[1] = NULL;
        argv = default_argv;
    }
    if (envp == NULL)
    {
        default_envp[0] = NULL;
        envp = default_envp;
    }

    return wrap_err(syscall3(SYS_EXEC, (int)(uintptr_t)path,
                    (int)(uintptr_t)argv, (int)(uintptr_t)envp));
}

int exec(const char* path)
{
    return execve(path, NULL, NULL);
}

// execvp: search $PATH (empty components mean the current directory, matching
// the shell's spawn_external), trying the ".elf" suffix before the bare name
// because that is how programs are stored on the RazOS image.
int execvp(const char* file, char* const argv[])
{
    if (!file || !*file)
    {
        errno = ENOENT;
        return -1;
    }
    if (strchr(file, '/'))
        return execve(file, argv, environ);

    const char* path = getenv("PATH");
    if (!path || !*path)
        path = "/bin";
    char buf[256];
    const char* p = path;
    while (1)
    {
        const char* colon = strchr(p, ':');
        size_t len = colon ? (size_t)(colon - p) : strlen(p);
        const char* suffixes[2] = { ".elf", "" };
        for (int s = 0; s < 2; s++)
        {
            size_t pos = 0;
            if (len == 0)
            {
                // Empty PATH component: use the bare name (current directory).
            }
            else
            {
                if (len + 2 >= sizeof(buf))
                    continue;
                memcpy(buf, p, len);
                buf[len] = '/';
                pos = len + 1;
            }
            size_t flen = strlen(file);
            size_t slen = strlen(suffixes[s]);
            if (pos + flen + slen + 1 <= sizeof(buf))
            {
                memcpy(buf + pos, file, flen);
                memcpy(buf + pos + flen, suffixes[s], slen + 1);
                execve(buf, argv, environ); // returns only on failure
            }
        }
        if (!colon)
            break;
        p = colon + 1;
    }
    errno = ENOENT;
    return -1;
}

int spawn(const char* path, char* const argv[], char* const envp[])
{
    char* default_argv[2];
    char* default_envp[1];

    if (argv == NULL)
    {
        default_argv[0] = (char*)path;
        default_argv[1] = NULL;
        argv = default_argv;
    }
    if (envp == NULL)
    {
        default_envp[0] = NULL;
        envp = default_envp;
    }

    return wrap_err(syscall3(SYS_SPAWN, (int)(uintptr_t)path,
                    (int)(uintptr_t)argv, (int)(uintptr_t)envp));
}

int waitpid(int pid, int* status, int options)
{
    return wrap_err(syscall3(SYS_WAITPID, pid,
                    (int)(uintptr_t)status, options));
}

int wait(int* status)
{
    return waitpid(-1, status, 0);
}

int getpid(void)
{
    return syscall1(SYS_GETPID, 0);
}

void sleep_ticks(uint32_t ticks)
{
    (void)syscall1(SYS_SLEEP, (int)ticks);
}

int readdir(const char* path, unsigned int index, SyscallDirent* out)
{
    return wrap_err(syscall3(SYS_READDIR, (int)(uintptr_t)path, (int)index, (int)(uintptr_t)out));
}

int meminfo(unsigned int* totalFrames, unsigned int* freeFrames)
{
    return syscall2(SYS_MEMINFO, (int)(uintptr_t)totalFrames, (int)(uintptr_t)freeFrames);
}

int lseek(int fd, int offset, int whence)
{
    return wrap_err(syscall3(SYS_LSEEK, fd, offset, whence));
}

int stat(const char* path, SyscallStat* out)
{
    return wrap_err(syscall2(SYS_STAT, (int)(uintptr_t)path, (int)(uintptr_t)out));
}

int fstat(int fd, SyscallStat* out)
{
    return wrap_err(syscall2(SYS_FSTAT, fd, (int)(uintptr_t)out));
}

int getcwd(char* buf, unsigned int size)
{
    return wrap_err(syscall2(SYS_GETCWD, (int)(uintptr_t)buf, (int)size));
}

int chdir(const char* path)
{
    return wrap_err(syscall1(SYS_CHDIR, (int)(uintptr_t)path));
}

int unlink(const char* path)
{
    return wrap_err(syscall1(SYS_UNLINK, (int)(uintptr_t)path));
}

int mkdir(const char* path, unsigned int mode)
{
    (void)mode; // FAT has no permission bits
    return wrap_err(syscall1(SYS_MKDIR, (int)(uintptr_t)path));
}

int rmdir(const char* path)
{
    return wrap_err(syscall1(SYS_RMDIR, (int)(uintptr_t)path));
}

int rename(const char* oldPath, const char* newPath)
{
    return wrap_err(syscall2(SYS_RENAME, (int)(uintptr_t)oldPath, (int)(uintptr_t)newPath));
}

int truncate(const char* path, unsigned int newSize)
{
    return wrap_err(syscall2(SYS_TRUNCATE, (int)(uintptr_t)path, (int)newSize));
}

int opendir(const char* path)
{
    return open_flags(path ? path : ".", O_RDONLY);
}

int readdir_fd(int fd, SyscallDirent* out)
{
    return wrap_err(syscall2(SYS_FDREADDIR, fd, (int)(uintptr_t)out));
}

int getppid(void)
{
    return syscall1(SYS_GETPPID, 0);
}

int kill(int pid, int status)
{
    return wrap_err(syscall2(SYS_KILL, pid, status));
}

int ps(SyscallProcInfo* out, int max)
{
    return wrap_err(syscall2(SYS_PS, (int)(uintptr_t)out, max));
}

int ioctl(int fd, unsigned long request, void* arg)
{
    return wrap_err(syscall3(SYS_IOCTL, fd, (int)request, (int)(uintptr_t)arg));
}

int tcgetattr(int fd, termios* termiosOut)
{
    return ioctl(fd, TCGETS, termiosOut);
}

int tcsetattr(int fd, int action, const termios* termiosIn)
{
    (void)action;
    return ioctl(fd, TCSETS, (void*)termiosIn);
}

void exit(int status)
{
    (void)syscall1(SYS_EXIT, status);
    // The kernel should never return from SYS_EXIT. If it does, spin here:
    // hlt is privileged and would fault at ring 3.
    for (;;)
        ;
}

int get_time(RtcTime* time)
{
    return wrap_err(syscall1(SYS_GET_TIME, (int)(uintptr_t)time));
}

void shutdown(void)
{
    (void)syscall1(SYS_SHUTDOWN, 0);
    for (;;)
        ;
}

void reboot(void)
{
    (void)syscall1(SYS_REBOOT, 0);
    for (;;)
        ;
}
