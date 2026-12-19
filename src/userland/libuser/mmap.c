#include <sys/mman.h>
#include <syscall/syscall.h>
#include <stdint.h>
#include <errno.h>

/* Real anonymous mmap via SYS_MMAP (kernel VMA-tracked, page-granular). */

static inline long _syscall1(long n, long a1)
{
    long ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(n), "b"(a1) : "memory");
    return ret;
}

void* mmap(void* addr, size_t len, int prot, int flags, int fd, long offset)
{
    (void)fd;
    (void)offset;
    if (len == 0)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if (!(flags & MAP_ANONYMOUS))
    {
        errno = ENOSYS;
        return MAP_FAILED;
    }

    SyscallMmap req;
    req.addr = (uint32_t)(uintptr_t)addr;
    req.length = (uint32_t)len;
    req.prot = (uint32_t)prot;
    req.flags = (uint32_t)flags;
    req.fd = 0;
    req.offset = 0;
    req.result = 0;

    long r = _syscall1(SYS_MMAP, (long)(uintptr_t)&req);
    if (r < 0 || req.result == 0 || req.result == (uint32_t)-1)
    {
        if (errno == 0) errno = ENOMEM;
        return MAP_FAILED;
    }
    return (void*)(uintptr_t)req.result;
}

int munmap(void* addr, size_t len)
{
    if (addr == 0 || len == 0)
    {
        errno = EINVAL;
        return -1;
    }
    SyscallMunmap req;
    req.addr = (uint32_t)(uintptr_t)addr;
    req.length = (uint32_t)len;
    long r = _syscall1(SYS_MUNMAP, (long)(uintptr_t)&req);
    if (r < 0)
    {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int mprotect(void* addr, size_t len, int prot)
{
    (void)addr;
    (void)len;
    (void)prot;
    /* No page-protection enforcement in this kernel model. */
    return 0;
}
