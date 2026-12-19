#include "fpu.h"
#include <stdint.h>
#include <debug.h>

#define MODULE "FPU"

// 512-byte initial FPU state captured after fninit, used as the clean state
// for tasks that have never touched the FPU.
static uint8_t g_InitialFpuState[512] __attribute__((aligned(16)));

static inline void cpu_cpuid(uint32_t leaf, uint32_t* a, uint32_t* b, uint32_t* c, uint32_t* d)
{
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf));
}

void i686_FPU_Initialize(void)
{
    // Enable native FPU: clear EM (bit 2) and TS (bit 3), set MP (bit 1) and NE (bit 5).
    uint32_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~((1u << 2) | (1u << 3)); // EM=0, TS=0
    cr0 |= (1u << 1) | (1u << 5);    // MP=1, NE=1
    __asm__ volatile("mov %0, %%cr0" :: "r"(cr0) : "memory");

    // If FXSR is supported, set CR4.OSFXSR (bit 9) so fxsave/fxrstor work.
    uint32_t a, b, c, d;
    cpu_cpuid(1, &a, &b, &c, &d);
    if (d & (1u << 24)) // FXSR
    {
        uint32_t cr4;
        __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
        cr4 |= (1u << 9); // OSFXSR
        __asm__ volatile("mov %0, %%cr4" :: "r"(cr4) : "memory");
    }

    __asm__ volatile("fninit");
    __asm__ volatile("fxsave %0" : "=m"(g_InitialFpuState));
    log_info(MODULE, "FPU initialized (fxsave/fxrstor)");
}

void i686_FPU_Save(void* buf)
{
    __asm__ volatile("fxsave %0" : "=m"(*(uint8_t(*)[512])buf));
}

void i686_FPU_Restore(const void* buf)
{
    __asm__ volatile("fxrstor %0" :: "m"(*(const uint8_t(*)[512])buf));
}

const void* i686_FPU_InitialState(void)
{
    return g_InitialFpuState;
}
