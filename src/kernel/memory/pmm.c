#include "pmm.h"
#include <memory/paging.h>
#include <debug.h>

#define MODULE "PMM"

// Support up to 256 MiB of physical memory (65536 frames of 4 KiB).
#define PMM_MAX_FRAMES (256 * 1024 * 1024 / PAGE_SIZE)
#define PMM_BITMAP_SIZE (PMM_MAX_FRAMES / 32)

static uint32_t g_Bitmap[PMM_BITMAP_SIZE];
static uint32_t g_TotalFrames = 0;
static uint32_t g_FreeFrames = 0;
static uint32_t g_SearchHint = 0;

static inline void bitmap_set(uint32_t frame)
{
    g_Bitmap[frame / 32] |= (1u << (frame % 32));
}

static inline void bitmap_clear(uint32_t frame)
{
    g_Bitmap[frame / 32] &= ~(1u << (frame % 32));
}

static inline int bitmap_test(uint32_t frame)
{
    return (g_Bitmap[frame / 32] & (1u << (frame % 32))) != 0;
}

static void mark_region(uint32_t base, uint32_t length, int used)
{
    uint32_t start = base / PAGE_SIZE;
    uint32_t end = (base + length + PAGE_SIZE - 1) / PAGE_SIZE;
    if (end > g_TotalFrames) end = g_TotalFrames;
    for (uint32_t f = start; f < end; f++)
    {
        if (f >= PMM_MAX_FRAMES) break;
        int was = bitmap_test(f);
        if (used && !was) { bitmap_set(f); if (g_FreeFrames) g_FreeFrames--; }
        if (!used && was) { bitmap_clear(f); g_FreeFrames++; }
    }
}

void pmm_initialize(BootParams* bootParams, uint32_t kernelEnd)
{
    for (uint32_t i = 0; i < PMM_BITMAP_SIZE; i++)
        g_Bitmap[i] = 0xFFFFFFFF; // mark all used by default

    g_TotalFrames = 0;
    g_FreeFrames = 0;

    // Determine top of RAM from memory map, but cap to identity-mapped range
    // so the kernel can access allocated frames via phys==virt.
    uint32_t top = PAGING_IDENTITY_SIZE;
    if (bootParams != NULL)
    {
        for (int i = 0; i < bootParams->Memory.RegionCount; i++)
        {
            MemoryRegion* r = &bootParams->Memory.Regions[i];
            uint32_t end = (uint32_t)(r->Begin + r->Length);
            if (r->Type == 1 && end > top)
                top = end;
        }
    }
    if (top > PAGING_IDENTITY_SIZE)
        top = PAGING_IDENTITY_SIZE;
    if (top > PMM_MAX_FRAMES * PAGE_SIZE)
        top = PMM_MAX_FRAMES * PAGE_SIZE;
    g_TotalFrames = top / PAGE_SIZE;

    // Mark all frames used, then free usable regions.
    for (uint32_t i = 0; i < PMM_BITMAP_SIZE; i++)
        g_Bitmap[i] = 0xFFFFFFFF;

    if (bootParams != NULL)
    {
        for (int i = 0; i < bootParams->Memory.RegionCount; i++)
        {
            MemoryRegion* r = &bootParams->Memory.Regions[i];
            if (r->Type != 1) continue;
            uint32_t base = (uint32_t)r->Begin;
            uint32_t len = (uint32_t)r->Length;
            uint32_t start = (base + PAGE_SIZE - 1) / PAGE_SIZE;
            uint32_t end = (base + len) / PAGE_SIZE;
            if (end > g_TotalFrames) end = g_TotalFrames;
            for (uint32_t f = start; f < end; f++)
            {
                if (f >= PMM_MAX_FRAMES) break;
                if (bitmap_test(f)) { bitmap_clear(f); g_FreeFrames++; }
            }
        }
    }
    else
    {
        // No map: free everything above kernelEnd up to identity size.
        uint32_t start = (kernelEnd + PAGE_SIZE - 1) / PAGE_SIZE;
        for (uint32_t f = start; f < g_TotalFrames; f++)
        {
            bitmap_clear(f); g_FreeFrames++;
        }
    }

    // Reserve low 16 MiB for kernel + heap (identity-mapped, virt==phys).
    // Memory above 16 MiB remains allocatable for user processes.
    uint32_t reserveEnd = (16 * 1024 * 1024) / PAGE_SIZE;
    uint32_t kernelFrames = (kernelEnd + PAGE_SIZE - 1) / PAGE_SIZE;
    if (reserveEnd < kernelFrames) reserveEnd = kernelFrames;
    if (reserveEnd > g_TotalFrames) reserveEnd = g_TotalFrames;
    for (uint32_t f = 0; f < reserveEnd; f++)
    {
        if (!bitmap_test(f)) { bitmap_set(f); if (g_FreeFrames) g_FreeFrames--; }
    }

    log_info(MODULE, "PMM: %u frames total, %u free (%u MiB free)",
             g_TotalFrames, g_FreeFrames, (g_FreeFrames * PAGE_SIZE) / (1024 * 1024));
}

uint32_t pmm_alloc_frame(void)
{
    for (uint32_t i = 0; i < g_TotalFrames; i++)
    {
        uint32_t f = (g_SearchHint + i) % g_TotalFrames;
        if (f == 0) continue;
        if (!bitmap_test(f))
        {
            bitmap_set(f);
            g_FreeFrames--;
            g_SearchHint = f + 1;
            return f * PAGE_SIZE;
        }
    }
    return 0;
}

void pmm_free_frame(uint32_t frame)
{
    uint32_t f = frame / PAGE_SIZE;
    if (f == 0 || f >= g_TotalFrames) return;
    if (bitmap_test(f))
    {
        bitmap_clear(f);
        g_FreeFrames++;
        if (f < g_SearchHint) g_SearchHint = f;
    }
}

uint32_t pmm_alloc_frames(uint32_t count)
{
    if (count == 0) return 0;
    if (count == 1) return pmm_alloc_frame();
    for (uint32_t start = 1; start + count <= g_TotalFrames; start++)
    {
        uint32_t ok = 1;
        for (uint32_t j = 0; j < count; j++)
        {
            if (bitmap_test(start + j)) { ok = 0; start = start + j; break; }
        }
        if (ok)
        {
            for (uint32_t j = 0; j < count; j++) { bitmap_set(start + j); g_FreeFrames--; }
            return start * PAGE_SIZE;
        }
    }
    return 0;
}

uint32_t pmm_total_frames(void) { return g_TotalFrames; }
uint32_t pmm_free_frames(void) { return g_FreeFrames; }
