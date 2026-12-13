#include "heap.h"
#include <memory/paging.h>
#include <memory.h>
#include <debug.h>
#include <stdint.h>

#define MODULE "HEAP"

// Block layout (16-byte header):
//   size:  total block size including the header, bit 0 = free flag
//   next:  pointer to the next free block (only valid while the block is free)
// All blocks are 16-byte aligned; the smallest splittable block is 32 bytes
// (16-byte header + 16-byte payload).
#define BLOCK_ALIGN   16
#define BLOCK_HDR     16
#define BLOCK_MIN     32
#define BLOCK_FREE    0x00000001

typedef struct BlockHeader BlockHeader;
struct BlockHeader
{
    uint32_t size;       // total size incl. header; bit0 = free
    BlockHeader* next;   // next free block (meaningful only when free)
};

// The kernel image ends at __end (exported by linker.ld). The heap starts at
// the first page-aligned address above it and grows upward by mapping
// additional identity-mapped pages.
extern uint32_t __end;

static BlockHeader* g_FreeList = NULL;   // free blocks, sorted by address
static uint32_t g_HeapStart = 0;         // page-aligned __end
static uint32_t g_HeapEnd = 0;           // current mapped end (virt == phys)
static uint32_t g_HeapMax = 0;           // top of usable identity-mapped RAM
static uint32_t g_HeapUsed = 0;          // bytes currently allocated
static uint32_t g_HeapTotal = 0;         // bytes mapped into the heap

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static BlockHeader* block_from_ptr(void* p)
{
    return (BlockHeader*)((uint8_t*)p - BLOCK_HDR);
}

static void* ptr_from_block(BlockHeader* b)
{
    return (void*)((uint8_t*)b + BLOCK_HDR);
}

static uint32_t block_size(BlockHeader* b)
{
    return b->size & ~BLOCK_FREE;
}

static int block_is_free(BlockHeader* b)
{
    return (b->size & BLOCK_FREE) != 0;
}

static void block_set_free(BlockHeader* b, int free)
{
    if (free)
        b->size |= BLOCK_FREE;
    else
        b->size &= ~BLOCK_FREE;
}

// Map one more identity-mapped page (virt == phys) at g_HeapEnd and add it to
// the free list. Returns 0 on success, -1 when the heap is full.
static int heap_grow(void)
{
    if (g_HeapEnd >= g_HeapMax)
        return -1;

    // PAGE_USER to match the rest of the identity map: per-task user stacks
    // are heap-allocated and must be writable from ring 3.
    // Map into the *kernel* directory: heap pages live in the shared identity
    // tables, and paging_map_range_to deliberately refuses to write shared
    // kernel PDEs from a user directory (the current PD during syscalls).
    if (paging_map_range_to(paging_get_kernel_directory(), g_HeapEnd, g_HeapEnd, PAGE_SIZE,
                            PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0)
    {
        log_err(MODULE, "Failed to map heap page at 0x%x", g_HeapEnd);
        return -1;
    }

    BlockHeader* block = (BlockHeader*)g_HeapEnd;
    block->size = PAGE_SIZE | BLOCK_FREE;

    // Insert into the free list sorted by address.
    BlockHeader* prev = NULL;
    BlockHeader* walk = g_FreeList;
    while (walk != NULL && walk < block)
    {
        prev = walk;
        walk = walk->next;
    }
    block->next = walk;
    if (prev != NULL)
        prev->next = block;
    else
        g_FreeList = block;

    // Coalesce with next
    if (walk != NULL && (BlockHeader*)((uint8_t*)block + PAGE_SIZE) == walk)
    {
        block->size = (block_size(block) + block_size(walk)) | BLOCK_FREE;
        block->next = walk->next;
        walk = block->next; // (not used further)
    }

    // Coalesce with prev
    if (prev != NULL && (BlockHeader*)((uint8_t*)prev + block_size(prev)) == block)
    {
        prev->size = (block_size(prev) + block_size(block)) | BLOCK_FREE;
        prev->next = block->next;
        // block is now merged into prev; no g_FreeList change needed unless prev was head
        if (g_FreeList == block)
            g_FreeList = prev;
    }

    g_HeapEnd += PAGE_SIZE;
    g_HeapTotal += PAGE_SIZE;

    log_debug(MODULE, "heap grew to 0x%x", g_HeapEnd);
    return 0;
}

void mem_init(BootParams* bootParams)
{
    g_HeapStart = align_up((uint32_t)&__end, PAGE_SIZE);
    g_HeapEnd = g_HeapStart;

    // Default ceiling: keep heap in lower 16 MiB so upper identity-mapped
    // memory can be used for PMM-allocated user frames.
    uint32_t maxAddr = 16 * 1024 * 1024;
    if (maxAddr > PAGING_IDENTITY_SIZE)
        maxAddr = PAGING_IDENTITY_SIZE;

    // If the bootloader gave us a memory map, lower the ceiling to the top of
    // usable RAM so we never hand out frames that don't exist.
    if (bootParams != NULL)
    {
        for (int i = 0; i < bootParams->Memory.RegionCount; i++)
        {
            MemoryRegion* r = &bootParams->Memory.Regions[i];
            // E820 type 1 = usable RAM.
            if (r->Type == 1)
            {
                uint64_t end = r->Begin + r->Length;
                if (end > (uint64_t)g_HeapStart &&
                    end <= (uint64_t)PAGING_IDENTITY_SIZE)
                {
                    uint32_t end32 = (uint32_t)end;
                    if (end32 > maxAddr)
                        maxAddr = end32;
                }
            }
        }
    }

    g_HeapMax = maxAddr;

    // Map the first heap page.
    if (heap_grow() != 0)
    {
        log_crit(MODULE, "Failed to map the initial heap page");
        return;
    }

    log_info(MODULE, "Heap initialised at 0x%x, ceiling 0x%x (%d KiB available)",
             g_HeapStart, g_HeapMax,
             (g_HeapMax - g_HeapStart) / 1024);
}

void* kmalloc(size_t size)
{
    if (size == 0)
        return NULL;

    // Round the payload up to the alignment, then add the header.
    uint32_t payload = align_up((uint32_t)size, BLOCK_ALIGN);
    uint32_t need = payload + BLOCK_HDR;
    if (need < BLOCK_MIN)
        need = BLOCK_MIN;

    for (;;)
    {
        // First-fit search over the free list.
        BlockHeader* prev = NULL;
        BlockHeader* cur = g_FreeList;
        while (cur != NULL)
        {
            uint32_t csize = block_size(cur);
            if (csize >= need)
            {
                int split = (csize - need) >= BLOCK_MIN;

                if (split)
                {
                    // Carve the remainder off as a new free block.
                    BlockHeader* remainder = (BlockHeader*)((uint8_t*)cur + need);
                    remainder->size = (csize - need) | BLOCK_FREE;
                    remainder->next = cur->next;
                    if (prev != NULL)
                        prev->next = remainder;
                    else
                        g_FreeList = remainder;
                }
                else
                {
                    // Use the whole block: unlink it from the free list.
                    if (prev != NULL)
                        prev->next = cur->next;
                    else
                        g_FreeList = cur->next;
                }

                cur->size = need;              // allocated: clear free bit
                block_set_free(cur, 0);
                g_HeapUsed += need;
                return ptr_from_block(cur);
            }
            prev = cur;
            cur = cur->next;
        }

        // No existing block fits: grow the heap. A single allocation can be
        // larger than a page (e.g. sizeof(FAT_Driver)), so loop until a
        // fitting block exists. heap_grow merges with any adjacent free
        // blocks, eventually producing a big-enough contiguous block.
        if (heap_grow() != 0)
        {
            log_warn(MODULE, "kmalloc(%u) failed: out of memory", (uint32_t)size);
            return NULL;
        }
    }
}

void kfree(void* p)
{
    if (p == NULL)
        return;

    BlockHeader* cur = block_from_ptr(p);
    uint32_t csize = block_size(cur);
    block_set_free(cur, 1);

    // Insert into the free list, sorted by address.
    BlockHeader* prev = NULL;
    BlockHeader* walk = g_FreeList;
    while (walk != NULL && walk < cur)
    {
        prev = walk;
        walk = walk->next;
    }
    cur->next = walk;
    if (prev != NULL)
        prev->next = cur;
    else
        g_FreeList = cur;

    // Coalesce with the next block if it is free and adjacent.
    if (walk != NULL &&
        (BlockHeader*)((uint8_t*)cur + csize) == walk)
    {
        cur->size = (csize + block_size(walk)) | BLOCK_FREE;
        cur->next = walk->next;
    }

    // Coalesce with the previous block if it is free and adjacent.
    if (prev != NULL)
    {
        uint32_t psize = block_size(prev);
        if ((BlockHeader*)((uint8_t*)prev + psize) == cur)
        {
            prev->size = (psize + block_size(cur)) | BLOCK_FREE;
            prev->next = cur->next;
        }
    }

    g_HeapUsed -= csize;
}

void heap_stats(uint32_t* used, uint32_t* free, uint32_t* largest)
{
    uint32_t f = 0;
    uint32_t largest_block = 0;

    for (BlockHeader* b = g_FreeList; b != NULL; b = b->next)
    {
        uint32_t s = block_size(b);
        f += s;
        if (s > largest_block)
            largest_block = s;
    }

    if (used != NULL)
        *used = g_HeapUsed;
    if (free != NULL)
        *free = f;
    if (largest != NULL)
        *largest = largest_block;
}
