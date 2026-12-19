#include "paging.h"
#include <arch/i686/isr.h>
#include <arch/i686/io.h>
#include <memory/pmm.h>
#include <debug.h>
#include <scheduler/scheduler.h>

#define MODULE                  "PAGING"

#define PAGE_DIRECTORY_ENTRIES  1024
#define PAGE_TABLE_ENTRIES      1024
#define PAGING_PAGE_TABLES      16

static uint32_t g_PageDirectory[PAGE_DIRECTORY_ENTRIES] __attribute__((aligned(PAGE_SIZE)));
static uint32_t g_PageTables[PAGING_PAGE_TABLES][PAGE_TABLE_ENTRIES] __attribute__((aligned(PAGE_SIZE)));
static uint32_t g_PageTableCount = 0;
static uint32_t g_CurrentDirectoryPhys = 0;

// Fault recovery for kernel-side user copy routines (copy_from_user/to_user).
// When set, a kernel-mode page fault on a user address redirects to the
// recovery EIP instead of panicking. Single-core only.
volatile uint32_t g_user_copy_recovery_eip = 0;
volatile uint32_t g_user_copy_fault_addr = 0;

static uint32_t paging_allocate_page_table(void)
{
    if (g_PageTableCount < PAGING_PAGE_TABLES)
    {
        uint32_t* table = g_PageTables[g_PageTableCount++];
        for (int i = 0; i < PAGE_TABLE_ENTRIES; i++)
            table[i] = 0;
        return (uint32_t)table;
    }

    uint32_t phys = pmm_alloc_frame();
    if (phys == 0)
        return 0;
    uint32_t* table = (uint32_t*)phys;
    for (int i = 0; i < PAGE_TABLE_ENTRIES; i++)
        table[i] = 0;
    return phys;
}

int paging_map_range_to(uint32_t pageDirectoryPhys, uint32_t virt, uint32_t phys, uint32_t size, uint32_t flags)
{
    if (size == 0)
        return 0;

    uint32_t* dir = (uint32_t*)pageDirectoryPhys;
    for (uint32_t offset = 0; offset < size; offset += PAGE_SIZE)
    {
        uint32_t virtAddr = (virt + offset) & PAGE_MASK;
        uint32_t physAddr = (phys + offset) & PAGE_MASK;

        uint32_t directoryIndex = virtAddr >> 22;
        uint32_t tableIndex = (virtAddr >> 12) & 0x3FF;

        // Prevent user mappings from overwriting shared kernel PDEs (identity-mapped region).
        uint32_t shared = (PAGING_IDENTITY_SIZE + 0x3FFFFF) / 0x400000;
        if (pageDirectoryPhys != (uint32_t)g_PageDirectory && directoryIndex < shared)
            return -1;

        if (!(dir[directoryIndex] & PAGE_PRESENT))
        {
            uint32_t table = paging_allocate_page_table();
            if (table == 0)
                return -1;
            dir[directoryIndex] = table | (flags & (PAGE_WRITABLE | PAGE_USER)) | PAGE_PRESENT;
        }
        else
        {
            // PDE already exists (common for shared/kernel ranges). Ensure it
            // grants the requested permissions; PTE flags alone are not enough.
            uint32_t need = (flags & (PAGE_WRITABLE | PAGE_USER));
            if (need)
                dir[directoryIndex] |= need;
        }

        uint32_t* table = (uint32_t*)(dir[directoryIndex] & PAGE_MASK);
        table[tableIndex] = physAddr | (flags & 0xFFF) | PAGE_PRESENT;
    }

    return 0;
}

int paging_map_range(uint32_t virt, uint32_t phys, uint32_t size, uint32_t flags)
{
    uint32_t dir = g_CurrentDirectoryPhys ? g_CurrentDirectoryPhys : (uint32_t)g_PageDirectory;
    return paging_map_range_to(dir, virt, phys, size, flags);
}

static void paging_page_fault_handler(Registers* regs)
{
    uint32_t faultAddress;
    __asm__ volatile("mov %%cr2, %0" : "=r"(faultAddress));

    // Kernel-side user copy fault recovery: if a copy_from_user/to_user is
    // active and the fault was a kernel-mode access to a user-range address,
    // redirect to the copy's recovery label instead of panicking.
    if (g_user_copy_recovery_eip != 0 && (regs->cs & 3) == 0 && faultAddress < 0xC0000000u)
    {
        g_user_copy_fault_addr = faultAddress;
        regs->eip = g_user_copy_recovery_eip;
        return;
    }

    int userFault = (regs->error & 0x4) || ((regs->cs & 3) == 3);
    if (userFault)
    {
        log_warn(MODULE, "User page fault pid=%d addr=0x%x eip=0x%x err=0x%x (%s%s)",
                 Scheduler_GetPid(), faultAddress, regs->eip, regs->error,
                 (regs->error & 0x1) ? "protection" : "not-present",
                 (regs->error & 0x2) ? " write" : " read");
        // Kill the offending user task; do not panic the kernel.
        Scheduler_ExitWithStatus(139);
        return;
    }

    log_crit(MODULE, "Page fault at address 0x%x", faultAddress);
    log_crit(MODULE, "Error code 0x%x%s%s%s", regs->error,
             (regs->error & 0x1) ? " protection" : " not-present",
             (regs->error & 0x2) ? " write" : " read",
             (regs->error & 0x4) ? " user" : " supervisor");
    log_crit(MODULE, "EIP 0x%x", regs->eip);

    i686_Panic();
}

uint32_t paging_get_kernel_directory(void)
{
    return (uint32_t)g_PageDirectory;
}

void paging_switch(uint32_t pageDirectoryPhys)
{
    if (pageDirectoryPhys == 0)
        pageDirectoryPhys = (uint32_t)g_PageDirectory;
    g_CurrentDirectoryPhys = pageDirectoryPhys;
    __asm__ volatile("mov %0, %%cr3" : : "r"(pageDirectoryPhys) : "memory");
}

void paging_switch_directory(uint32_t pageDirectoryPhys)
{
    paging_switch(pageDirectoryPhys);
}

void paging_switch_to_kernel(void)
{
    paging_switch((uint32_t)g_PageDirectory);
}

uint32_t paging_create_address_space(void)
{
    uint32_t phys = pmm_alloc_frame();
    if (phys == 0)
        return 0;
    uint32_t* dir = (uint32_t*)phys;
    for (int i = 0; i < PAGE_DIRECTORY_ENTRIES; i++)
        dir[i] = 0;

    // Share kernel PDEs covering the identity-mapped region (64 MiB => 16 PDEs).
    uint32_t shared = (PAGING_IDENTITY_SIZE + 0x3FFFFF) / 0x400000;
    for (uint32_t i = 0; i < shared && i < 1024; i++)
        dir[i] = g_PageDirectory[i];

    return phys;
}

void paging_destroy_address_space(uint32_t pageDirectoryPhys)
{
    if (pageDirectoryPhys == 0 || pageDirectoryPhys == (uint32_t)g_PageDirectory)
        return;

    uint32_t* dir = (uint32_t*)pageDirectoryPhys;
    uint32_t shared = (PAGING_IDENTITY_SIZE + 0x3FFFFF) / 0x400000;

    // Free user-space mappings (PDEs not shared with kernel).
    for (uint32_t pde = shared; pde < PAGE_DIRECTORY_ENTRIES; pde++)
    {
        if (!(dir[pde] & PAGE_PRESENT))
            continue;
        uint32_t* table = (uint32_t*)(dir[pde] & PAGE_MASK);
        for (uint32_t pte = 0; pte < PAGE_TABLE_ENTRIES; pte++)
        {
            if (table[pte] & PAGE_PRESENT)
            {
                // Never free MMIO frames (e.g. the linear framebuffer): they
                // are device memory, not PMM-owned RAM.
                if (table[pte] & PAGE_MMIO)
                    continue;
                uint32_t frame = table[pte] & PAGE_MASK;
                // Don't free frames in the low reserved/kernel range.
                if (frame >= 16 * 1024 * 1024)
                    pmm_free_frame(frame);
            }
        }
        // Free the page table frame itself (if it was allocated from PMM).
        uint32_t tablePhys = dir[pde] & PAGE_MASK;
        if (tablePhys >= 16 * 1024 * 1024)
            pmm_free_frame(tablePhys);
        dir[pde] = 0;
    }

    pmm_free_frame(pageDirectoryPhys);
}

void paging_unmap_range_to(uint32_t pageDirectoryPhys, uint32_t virt, uint32_t size)
{
    if (pageDirectoryPhys == 0 || size == 0)
        return;
    uint32_t* dir = (uint32_t*)pageDirectoryPhys;
    uint32_t shared = (PAGING_IDENTITY_SIZE + 0x3FFFFF) / 0x400000;
    uint32_t start = virt & PAGE_MASK;
    uint32_t end = (virt + size + PAGE_SIZE - 1) & PAGE_MASK;
    for (uint32_t va = start; va < end; va += PAGE_SIZE)
    {
        uint32_t pdIndex = va >> 22;
        // Never unmap shared kernel PDEs (identity-mapped region).
        if (pageDirectoryPhys != (uint32_t)g_PageDirectory && pdIndex < shared)
            continue;
        uint32_t pde = dir[pdIndex];
        if (!(pde & PAGE_PRESENT))
            continue;
        uint32_t* table = (uint32_t*)(pde & PAGE_MASK);
        uint32_t* pte = &table[(va >> 12) & 0x3FF];
        if (*pte & PAGE_PRESENT)
        {
            // MMIO frames are not PMM-owned; unmap without freeing.
            if (!(*pte & PAGE_MMIO))
            {
                uint32_t frame = *pte & PAGE_MASK;
                // Only free PMM-managed frames (above reserved low kernel range).
                if (frame >= 16 * 1024 * 1024)
                    pmm_free_frame(frame);
            }
            *pte = 0;
            __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
        }
    }
}

int paging_is_user_range_mapped(uint32_t addr, uint32_t len)
{
    if (len == 0)
        return 1;
    uint32_t end = addr + len;
    if (end < addr)
        return 0;

    uint32_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    uint32_t* dir = (uint32_t*)(cr3 & PAGE_MASK);

    uint32_t va = addr & PAGE_MASK;
    while (va < end)
    {
        uint32_t pde = dir[va >> 22];
        if (!(pde & PAGE_PRESENT) || !(pde & PAGE_USER))
            return 0;
        uint32_t* table = (uint32_t*)(pde & PAGE_MASK);
        uint32_t pte = table[(va >> 12) & 0x3FF];
        if (!(pte & PAGE_PRESENT) || !(pte & PAGE_USER))
            return 0;
        if (va > 0xFFFFF000u)
            break;
        va += PAGE_SIZE;
    }
    return 1;
}

void paging_initialize()
{
    for (int i = 0; i < PAGE_DIRECTORY_ENTRIES; i++)
        g_PageDirectory[i] = 0;
    g_PageTableCount = 0;
    g_CurrentDirectoryPhys = (uint32_t)g_PageDirectory;

    // Identity-map kernel memory as supervisor-only; user tasks get their own
    // mappings and must not access kernel/low memory directly.
    if (paging_map_range_to((uint32_t)g_PageDirectory, 0, 0, PAGING_IDENTITY_SIZE,
                            PAGE_PRESENT | PAGE_WRITABLE) != 0)
    {
        log_crit(MODULE, "Failed to build the identity map");
        i686_Panic();
    }

    i686_ISR_RegisterHandler(14, paging_page_fault_handler);

    __asm__ volatile("mov %0, %%cr3" : : "r"((uint32_t)g_PageDirectory) : "memory");

    uint32_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000;
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");

    log_info(MODULE, "Paging enabled, identity-mapped %d MiB (%u tables)",
             PAGING_IDENTITY_SIZE / (1024 * 1024), g_PageTableCount);
}
