#pragma once

/* Minimal <sys/mman.h> for RazOS.
 *
 * There is no memory management unit API for mapping files, so mmap() in the
 * compat layer hands out ordinary (executable, since RazOS has no NX) heap
 * memory and munmap() frees it. Enough for TCC's -run support. */

#include <stddef.h>

#define PROT_NONE  0x0
#define PROT_READ  0x1
#define PROT_WRITE 0x2
#define PROT_EXEC  0x4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON      MAP_ANONYMOUS

#define MAP_FAILED ((void*)-1)

void* mmap(void* addr, size_t len, int prot, int flags, int fd, long offset);
int munmap(void* addr, size_t len);
int mprotect(void* addr, size_t len, int prot);
