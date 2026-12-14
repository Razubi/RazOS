#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <syscall.h>
#include <stddef.h>
#include <stdint.h>

// First-fit allocator. The heap grows on demand via SYS_BRK (growable user
// heap above the program image); a static arena is the fallback if brk is
// unavailable. Blocks are walked implicitly via their headers; free blocks
// coalesce with the following block on free().

#define ARENA_SIZE (128 * 1024)
#define BLOCK_ALIGN 16u
#define HDR_SIZE 8u
#define BRK_CHUNK (64 * 1024u)

typedef struct
{
    uint32_t totalSize; // including header
    uint32_t isFree;
} BlockHdr;

static unsigned char g_StaticArena[ARENA_SIZE] __attribute__((aligned(16)));
static unsigned char* g_RegionStart = (void*)0;
static unsigned char* g_RegionEnd = (void*)0;
static int g_ArenaInit = 0;
static int g_UseBrk = 0;

static uint32_t sys_brk(uint32_t newTop)
{
    int r;
    __asm__ volatile("int $0x80"
                     : "=a"(r)
                     : "a"(SYS_BRK), "b"((int)newTop)
                     : "memory");
    return (uint32_t)r;
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static BlockHdr* block_at(unsigned char* p)
{
    return (BlockHdr*)p;
}

static unsigned char* block_next(BlockHdr* b)
{
    return (unsigned char*)b + b->totalSize;
}

// Grow the brk region by `chunk` bytes; returns the old end (new block start)
// or NULL on failure.
static unsigned char* brk_grow(uint32_t chunk)
{
    uint32_t cur = sys_brk(0);
    if (cur == (uint32_t)-1)
        return (void*)0;
    if (sys_brk(cur + chunk) != cur)
        return (void*)0;
    return (unsigned char*)cur;
}

static void arena_init(void)
{
    if (g_ArenaInit)
        return;

    unsigned char* region = brk_grow(BRK_CHUNK);
    if (region != (void*)0)
    {
        g_UseBrk = 1;
        g_RegionStart = region;
        g_RegionEnd = region + BRK_CHUNK;
    }
    else
    {
        g_UseBrk = 0;
        g_RegionStart = g_StaticArena;
        g_RegionEnd = g_StaticArena + ARENA_SIZE;
    }

    BlockHdr* b = block_at(g_RegionStart);
    b->totalSize = (uint32_t)(g_RegionEnd - g_RegionStart);
    b->isFree = 1;
    g_ArenaInit = 1;
}

void* malloc(size_t size)
{
    if (size == 0)
        size = 1;
    // Reject requests whose aligned size would wrap 32-bit arithmetic
    // (need/chunk computations below are uint32_t).
    if (size > (size_t)0x40000000u)
    {
        errno = ENOMEM;
        return (void*)0;
    }
    arena_init();

    uint32_t need = HDR_SIZE + align_up((uint32_t)size, BLOCK_ALIGN);

    for (int attempt = 0; attempt < 2; attempt++)
    {
        unsigned char* end = g_RegionEnd;
        unsigned char* p = g_RegionStart;

        while (p + HDR_SIZE <= end)
        {
            BlockHdr* b = block_at(p);
            if (b->totalSize < HDR_SIZE || p + b->totalSize > end)
                break;
            if (b->isFree && b->totalSize >= need)
            {
                if (b->totalSize - need >= HDR_SIZE + BLOCK_ALIGN)
                {
                    BlockHdr* rem = block_at(p + need);
                    rem->totalSize = b->totalSize - need;
                    rem->isFree = 1;
                    b->totalSize = need;
                }
                b->isFree = 0;
                return (void*)(p + HDR_SIZE);
            }
            p += b->totalSize;
        }

        // No fit: grow by brk (once) and retry the walk.
        if (!g_UseBrk)
            break;
        uint32_t chunk = need > BRK_CHUNK ? align_up(need, 4096u) : BRK_CHUNK;
        unsigned char* nb = brk_grow(chunk);
        if (nb == (void*)0)
            break;
        BlockHdr* b = block_at(nb);
        b->totalSize = chunk;
        b->isFree = 1;
        g_RegionEnd = nb + chunk;
    }

    errno = ENOMEM;
    return (void*)0;
}

void* calloc(size_t nmemb, size_t size)
{
    if (nmemb == 0 || size == 0)
        return malloc(1);
    if (nmemb > (size_t)-1 / size)
    {
        errno = ENOMEM;
        return (void*)0;
    }
    size_t total = nmemb * size;
    void* p = malloc(total);
    if (p)
        memset(p, 0, total);
    return p;
}

// Validate that `ptr` points at the data area of a block inside the heap
// region, with a sane header (totalSize within the region). Returns the
// block header, or NULL if `ptr` is not a valid heap block.
static BlockHdr* heap_block_of(void* ptr)
{
    if (!ptr || g_RegionStart == (void*)0 || g_RegionEnd == (void*)0)
        return (BlockHdr*)0;
    unsigned char* p = (unsigned char*)ptr;
    if (p < g_RegionStart)
        return (BlockHdr*)0;
    if ((size_t)(p - g_RegionStart) < HDR_SIZE)
        return (BlockHdr*)0;
    BlockHdr* b = block_at(p - HDR_SIZE);
    if ((unsigned char*)b < g_RegionStart || (unsigned char*)b >= g_RegionEnd)
        return (BlockHdr*)0;
    if (b->totalSize < HDR_SIZE || (unsigned char*)b + b->totalSize > g_RegionEnd)
        return (BlockHdr*)0;
    return b;
}

void free(void* ptr)
{
    if (!ptr)
        return;
    arena_init();
    BlockHdr* b = heap_block_of(ptr);
    if (!b || b->isFree)
        return; // not a valid heap block, or double free
    b->isFree = 1;

    // Coalesce with the following block if free.
    unsigned char* nxt = block_next(b);
    unsigned char* end = g_RegionEnd;
    if (nxt + HDR_SIZE <= end)
    {
        BlockHdr* nb = block_at(nxt);
        if (nb->isFree && nb->totalSize >= HDR_SIZE &&
            nxt + nb->totalSize <= end)
        {
            b->totalSize += nb->totalSize;
        }
    }
}

// --- sbrk over SYS_BRK ---

// Truncate the block list at `newEnd`: shrink (or drop) the block that
// straddles the new end so the walk in malloc() stays in bounds.
static void region_truncate(unsigned char* newEnd)
{
    unsigned char* p = g_RegionStart;
    unsigned char* prev = (unsigned char*)0;
    while (p + HDR_SIZE <= newEnd)
    {
        BlockHdr* b = block_at(p);
        if (b->totalSize < HDR_SIZE || p + b->totalSize > newEnd)
        {
            if ((uint32_t)(newEnd - p) < HDR_SIZE + BLOCK_ALIGN && prev != (unsigned char*)0)
            {
                // Remainder too small for a header: absorb it into the
                // previous block so the walk still reaches the region end
                // (and blocks appended by later growth stay reachable).
                BlockHdr* pb = block_at(prev);
                pb->totalSize = (uint32_t)(newEnd - prev);
            }
            else
            {
                b->totalSize = (uint32_t)(newEnd - p);
            }
            break;
        }
        prev = p;
        p += b->totalSize;
    }
}

void* sbrk(intptr_t increment)
{
    uint32_t cur = sys_brk(0);
    if (cur == (uint32_t)-1)
    {
        errno = ENOMEM;
        return (void*)0;
    }
    if (increment == 0)
        return (void*)cur;
    int64_t want64 = (int64_t)cur + (int64_t)increment;
    if (want64 < 0 || want64 > (int64_t)UINT32_MAX)
    {
        errno = ENOMEM;
        return (void*)0;
    }
    uintptr_t want = (uintptr_t)want64;
    if (want < (uintptr_t)g_RegionEnd)
    {
        // Shrinking the break below g_RegionEnd is only partially
        // supported: the kernel brk is moved down and g_RegionEnd is
        // clamped to the new top, and the block list is truncated at
        // the new top. Blocks that already lie beyond the new top
        // become unreachable (limitation).
        if (sys_brk((uint32_t)want) != cur)
        {
            errno = ENOMEM;
            return (void*)0;
        }
        // The kernel rounds the break up to a page boundary; adopt its
        // actual top so libuser bounds match mapped memory exactly.
        {
            uint32_t actual = sys_brk(0);
            g_RegionEnd = (unsigned char*)(actual != (uint32_t)-1 ? actual : want);
        }
        if (g_RegionStart != (void*)0)
            region_truncate(g_RegionEnd);
        return (void*)want;
    }
    if (sys_brk((uint32_t)want) != cur)
    {
        errno = ENOMEM;
        return (void*)0;
    }
    return (void*)cur;
}

void* realloc(void* ptr, size_t size)
{
    if (!ptr)
        return malloc(size);
    if (size == 0)
    {
        free(ptr);
        return malloc(1);
    }
    BlockHdr* b = heap_block_of(ptr);
    if (!b || b->isFree)
    {
        errno = ENOMEM;
        return (void*)0; // not a valid live heap block (incl. double-free use)
    }
    uint32_t have = b->totalSize - HDR_SIZE;
    if (have >= size)
        return ptr;
    void* np = malloc(size);
    if (!np)
        return (void*)0;
    memcpy(np, ptr, have < size ? have : size);
    free(ptr);
    return np;
}

// --- conversions & misc ---

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

long strtol(const char* s, char** endptr, int base)
{
    if (!s)
        return 0;
    while (is_space(*s))
        s++;
    int neg = 0;
    if (*s == '-' || *s == '+')
    {
        neg = (*s == '-');
        s++;
    }
    if (base == 0)
    {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
            base = 16;
        else if (s[0] == '0')
            base = 8;
        else
            base = 10;
    }
    else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    {
        s += 2;
    }

    unsigned long long acc = 0;
    int any = 0;
    while (*s)
    {
        int digit;
        if (*s >= '0' && *s <= '9')
            digit = *s - '0';
        else if (*s >= 'a' && *s <= 'z')
            digit = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z')
            digit = *s - 'A' + 10;
        else
            break;
        if (digit >= base)
            break;
        acc = acc * (unsigned)base + (unsigned)digit;
        any = 1;
        s++;
    }
    if (endptr)
        *endptr = any ? (char*)s : (char*)0;
    if (!any)
        return 0;
    if (neg)
        return -(long)acc;
    return (long)acc;
}

unsigned long strtoul(const char* s, char** endptr, int base)
{
    // Reuse strtol logic on magnitude by negating the sign handling: simplest
    // correct-enough implementation for this platform's ranges.
    if (!s)
        return 0;
    while (is_space(*s))
        s++;
    int neg = 0;
    if (*s == '-' || *s == '+')
    {
        neg = (*s == '-');
        s++;
    }
    if (base == 0)
    {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
            base = 16;
        else if (s[0] == '0')
            base = 8;
        else
            base = 10;
    }
    else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    {
        s += 2;
    }
    unsigned long acc = 0;
    int any = 0;
    while (*s)
    {
        int digit;
        if (*s >= '0' && *s <= '9')
            digit = *s - '0';
        else if (*s >= 'a' && *s <= 'z')
            digit = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z')
            digit = *s - 'A' + 10;
        else
            break;
        if (digit >= base)
            break;
        acc = acc * (unsigned)base + (unsigned)digit;
        any = 1;
        s++;
    }
    if (endptr)
        *endptr = any ? (char*)s : (char*)0;
    return neg ? (unsigned long)(-(long)acc) : acc;
}

int atoi(const char* s)
{
    return (int)strtol(s, (char**)0, 10);
}

long atol(const char* s)
{
    return strtol(s, (char**)0, 10);
}

long long atoll(const char* s)
{
    return (long long)strtol(s, (char**)0, 10);
}

int abs(int x)
{
    return x < 0 ? -x : x;
}

long labs(long x)
{
    return x < 0 ? -x : x;
}

static unsigned int g_RandState = 1;

int rand(void)
{
    g_RandState = g_RandState * 1103515245u + 12345u;
    return (int)((g_RandState >> 16) & 0x7FFF);
}

void srand(unsigned int seed)
{
    g_RandState = seed ? seed : 1;
}
