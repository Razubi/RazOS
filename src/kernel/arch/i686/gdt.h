#pragma once
#include <stdint.h>

#define i686_GDT_CODE_SEGMENT 0x08
#define i686_GDT_DATA_SEGMENT 0x10
#define i686_GDT_TSS_SEGMENT   0x18

// user segments: GDT entry 4 -> selector 0x23, entry 5 -> selector 0x2B (both ring 3, RPL 3)
#define i686_GDT_USER_CODE_SEGMENT 0x23
#define i686_GDT_USER_DATA_SEGMENT 0x2B

// 32-bit TSS. Only ss0/esp0 (ring-0 interrupt stack) and ss3/esp3 are used
// by this kernel, but the full layout is required so the descriptor is valid.
typedef struct {
    uint32_t prev_tss;
    uint32_t esp0;      // ring 0 stack (loaded on interrupt from ring 3)
    uint32_t ss0;
    uint32_t esp1;
    uint32_t ss1;
    uint32_t esp2;
    uint32_t ss2;
    uint32_t cr3;
    uint32_t eip;
    uint32_t eflags;
    uint32_t eax, ecx, edx, ebx;
    uint32_t esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs;
    uint32_t ldt;
    uint16_t trap;
    uint16_t iomap_base;
} __attribute__((packed)) TSS32;

extern TSS32 g_TSS;

void i686_GDT_Initialize();
void i686_GDT_SetTaskStack(uint16_t ss, uint32_t esp);
