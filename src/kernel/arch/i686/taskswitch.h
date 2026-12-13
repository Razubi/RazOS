#pragma once
#include <stdint.h>

// Start a ring-0 task on `stackTop` with `arg` in its call frame.
extern void i686_TaskSwitch(void (*entry)(void*), void* arg, uint32_t stackTop);

// Enter ring 3 at `entry` with `arg` and `userStack` as the user stack pointer.
// Implemented with an iret frame in taskswitch_asm.asm.
extern void i686_EnterUserMode(void (*entry)(void*), void* arg, uint32_t userStack);

// Enter ring 3 at `entry` with a caller-prepared stack pointer (no fake call
// frame is written; [esp] must already hold the return address, followed by
// any arguments in cdecl order).
extern void i686_EnterUserModeWithEsp(void (*entry)(void*), uint32_t userEsp, uint32_t eflags);

// Return to a preempted ring-3 task at eip/esp without an interrupt frame.
extern void i686_ResumeUserMode(uint32_t eip, uint32_t esp, uint32_t eflags);
