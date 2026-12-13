#pragma once
#include <stdint.h>

typedef struct 
{
    // in the reverse order they are pushed:
    uint32_t ds;                                            // data segment pushed by us
    uint32_t edi, esi, ebp, useless, ebx, edx, ecx, eax;    // pusha
    uint32_t interrupt, error;                              // we push interrupt, error is pushed automatically (or our dummy)
    uint32_t eip, cs, eflags, esp, ss;                      // pushed automatically by CPU
} __attribute__((packed)) Registers;

typedef void (*ISRHandler)(Registers* regs);

// Set by i686_ISR_Handler for the duration of an interrupt/syscall so that the
// scheduler can rewrite the stacked context (eip/cs/eflags/esp/ss) when
// switching tasks from within an interrupt handler. NULL outside ISR context.
extern Registers* g_ISRRegs;

void i686_ISR_Initialize();
void i686_ISR_RegisterHandler(int interrupt, ISRHandler handler);

// Fault-safe user memory copies (used by syscalls and scheduler).
int copy_from_user(void* dst, const void* user_src, uint32_t len);
int copy_to_user(void* user_dst, const void* src, uint32_t len);
