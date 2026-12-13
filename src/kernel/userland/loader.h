#pragma once
#include <stdint.h>

// Address the user programs are linked at (see src/userland/user.ld).
#define USER_PROGRAM_BASE   0x40000000

typedef void (*UserEntry)(void* arg);

typedef struct
{
    UserEntry entry;
    uint32_t pageDirectoryPhys;
} UserProgram;

// Map the embedded user program into a new user address space and return its
// entry point + page directory. On failure entry is 0.
UserProgram userland_load_program(void);

// Size in bytes of the embedded program image.
uint32_t userland_program_size(void);
