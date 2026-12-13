#pragma once
#include <stddef.h>
#include <stdint.h>

#include <boot/bootparams.h>

// Initialise the kernel heap. Must be called after paging_initialize().
// The heap starts right after the kernel image (__end) and grows by mapping
// additional identity-mapped pages as kmalloc needs them. Usable RAM is
// taken from the bootloader's memory map.
void mem_init(BootParams* bootParams);

// Allocate `size` bytes from the kernel heap. Returns NULL on failure.
// The returned pointer is 16-byte aligned.
void* kmalloc(size_t size);

// Return a block previously allocated with kmalloc().
void kfree(void* ptr);

// Heap statistics (for debugging).
void heap_stats(uint32_t* used, uint32_t* free, uint32_t* largest);
