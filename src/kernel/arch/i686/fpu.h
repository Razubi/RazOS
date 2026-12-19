#pragma once
#include <stdint.h>

// Initialize x87 FPU/SSE for the kernel. Must be called before any task uses
// floating point.
void i686_FPU_Initialize(void);

// Save/restore FPU state (512-byte, 16-byte aligned buffer; fxsave/fxrstor).
void i686_FPU_Save(void* buf);
void i686_FPU_Restore(const void* buf);

// A clean initial FPU image (captured after fninit) for new tasks.
const void* i686_FPU_InitialState(void);
