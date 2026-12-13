#pragma once
#include <stdint.h>
#include <boot/bootparams.h>

// Simple physical frame allocator (4 KiB frames).
// Tracks frames with a bitmap placed in the kernel BSS.

void pmm_initialize(BootParams* bootParams, uint32_t kernelEnd);

// Allocate a single 4 KiB physical frame. Returns 0 on failure.
uint32_t pmm_alloc_frame(void);

// Free a single 4 KiB physical frame.
void pmm_free_frame(uint32_t frame);

// Allocate `count` physically-contiguous frames. Returns base address or 0.
uint32_t pmm_alloc_frames(uint32_t count);

uint32_t pmm_total_frames(void);
uint32_t pmm_free_frames(void);
