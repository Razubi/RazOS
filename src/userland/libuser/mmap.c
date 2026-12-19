#include <sys/mman.h>
#include <stdint.h>
#include <stdlib.h>
#include <errno.h>

/* Minimal anonymous mmap for RazOS userland.
 * RazOS has no VMA/MMU file-mapping API; this backs MAP_ANONYMOUS requests
 * with page-aligned sbrk() memory. munmap is a no-op (leak) because the
 * brk heap has no hole support. Enough for game ports that use mmap for
 * large anonymous allocations. */

void* mmap(void* addr, size_t len, int prot, int flags, int fd, long offset)
{
    (void)addr;
    (void)prot;
    (void)fd;
    (void)offset;

    if (len == 0)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if (!(flags & MAP_ANONYMOUS))
    {
        /* File-backed mmap not supported. */
        errno = ENOSYS;
        return MAP_FAILED;
    }

    /* Round up to page size and align via sbrk. */
    size_t page = 4096;
    size_t rounded = (len + page - 1) & ~(page - 1);

    /* Align current break to page boundary. */
    void* cur = sbrk(0);
    uintptr_t cur_addr = (uintptr_t)cur;
    uintptr_t aligned = (cur_addr + page - 1) & ~(page - 1);
    if (aligned != cur_addr)
    {
        if (sbrk((intptr_t)(aligned - cur_addr)) == (void*)-1)
        {
            errno = ENOMEM;
            return MAP_FAILED;
        }
    }

    void* mem = sbrk((intptr_t)rounded);
    if (mem == (void*)-1)
    {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return mem;
}

int munmap(void* addr, size_t len)
{
    (void)addr;
    (void)len;
    /* No hole support in brk heap; leak is acceptable for game lifetime. */
    return 0;
}

int mprotect(void* addr, size_t len, int prot)
{
    (void)addr;
    (void)len;
    (void)prot;
    /* No page-protection API; memory is already RWX in this model. */
    return 0;
}
