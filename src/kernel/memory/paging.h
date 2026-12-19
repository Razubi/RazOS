#pragma once
#include <stdint.h>

#define PAGE_SIZE               0x1000
#define PAGE_MASK               0xFFFFF000

// How much low memory is identity mapped after paging_initialize(). This
// covers the kernel image and its BSS (including the task stacks), the VGA
// text buffer and the structures left behind by the bootloader.
// 64 MiB gives headroom for game workloads on machines booted with >= 64M RAM
// (QEMU defaults to 32M; mapping the extra range is harmless).
#define PAGING_IDENTITY_SIZE    (64 * 1024 * 1024)

// Page directory / page table entry flags.
typedef enum
{
    PAGE_PRESENT        = 0x001,
    PAGE_WRITABLE       = 0x002,
    PAGE_USER           = 0x004,
    PAGE_WRITE_THROUGH  = 0x008,
    PAGE_CACHE_DISABLE  = 0x010,
    PAGE_ACCESSED       = 0x020,
    PAGE_DIRTY          = 0x040,     // only meaningful in a page table entry
    PAGE_GLOBAL         = 0x100,     // requires CR4.PGE
    // Software-only flag (bit 9, ignored by hardware): marks MMIO mappings
    // such as the VBE linear framebuffer. These frames are NOT PMM-owned and
    // must not be freed on address-space teardown or range unmap.
    PAGE_MMIO           = 0x200,
} PAGE_FLAGS;

// Build the initial identity map and enable paging.
void paging_initialize();

// Map `size` bytes at `virt` to the physical range starting at `phys`.
// Addresses are rounded down to page boundaries. Returns 0 on success and
// -1 when the static page-table pool is exhausted.
int paging_map_range(uint32_t virt, uint32_t phys, uint32_t size, uint32_t flags);

// Map into a specific page directory (physical address).
int paging_map_range_to(uint32_t pageDirectoryPhys, uint32_t virt, uint32_t phys, uint32_t size, uint32_t flags);

// Unmap `size` bytes at `virt` in a specific page directory, freeing frames.
void paging_unmap_range_to(uint32_t pageDirectoryPhys, uint32_t virt, uint32_t size);

uint32_t paging_get_kernel_directory(void);
void paging_switch(uint32_t pageDirectoryPhys);
void paging_switch_directory(uint32_t pageDirectoryPhys);
void paging_switch_to_kernel(void);

// Create a new address space that shares the kernel identity map (PDEs covering
// the identity-mapped region). Returns physical address of the new page
// directory, or 0 on failure.
uint32_t paging_create_address_space(void);

// Free an address space directory frame. (User frames are not tracked yet.)
void paging_destroy_address_space(uint32_t pageDirectoryPhys);

// Fault recovery for kernel-side user copy routines.
// Set g_user_copy_recovery_eip to a recovery label address before copying;
// the page fault handler will redirect there on a kernel-mode fault to a
// user-range address. Single-core only.
extern volatile uint32_t g_user_copy_recovery_eip;
extern volatile uint32_t g_user_copy_fault_addr;

// Returns 1 when every page covering [addr, addr+len) is present and
// user-accessible (PAGE_USER) in the current address space, else 0.
// Used to validate user pointers before handing them to kernel code that
// has no fault-recovery hook.
int paging_is_user_range_mapped(uint32_t addr, uint32_t len);
