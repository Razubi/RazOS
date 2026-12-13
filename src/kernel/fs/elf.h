#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define ELF_MAGIC_0 0x7F
#define ELF_MAGIC   "\x7F" "ELF"

typedef struct
{
    uint8_t  Magic[4];
    uint8_t  Bitness;            // 1 = 32 bit, 2 = 64 bit
    uint8_t  Endianness;         // 1 = little endian, 2 = big endian
    uint8_t  ELFHeaderVersion;
    uint8_t  ABI;
    uint8_t  _Padding[8];
    uint16_t Type;               // 1 = relocatable, 2 = executable, 3 = shared, 4 = core
    uint16_t InstructionSet;
    uint32_t ELFVersion;
    uint32_t ProgramEntryPosition;
    uint32_t ProgramHeaderTablePosition;
    uint32_t SectionHeaderTablePosition;
    uint32_t Flags;
    uint16_t HeaderSize;
    uint16_t ProgramHeaderTableEntrySize;
    uint16_t ProgramHeaderTableEntryCount;
    uint16_t SectionHeaderTableEntrySize;
    uint16_t SectionHeaderTableEntryCount;
    uint16_t SectionNamesIndex;
} __attribute__((packed)) ELFHeader;

enum ELFBitness
{
    ELF_BITNESS_32BIT = 1,
    ELF_BITNESS_64BIT = 2,
};

enum ELFEndianness
{
    ELF_ENDIANNESS_LITTLE = 1,
    ELF_ENDIANNESS_BIG = 2,
};

enum ELFInstructionSet
{
    ELF_INSTRUCTION_SET_X86 = 3,
};

enum ELFType
{
    ELF_TYPE_RELOCATABLE = 1,
    ELF_TYPE_EXECUTABLE = 2,
    ELF_TYPE_SHARED = 3,
    ELF_TYPE_CORE = 4,
};

typedef struct
{
    uint32_t Type;
    uint32_t Offset;
    uint32_t VirtualAddress;
    uint32_t PhysicalAddress;
    uint32_t FileSize;
    uint32_t MemorySize;
    uint32_t Flags;
    uint32_t Align;
} ELFProgramHeader;

enum ELFProgramType
{
    ELF_PROGRAM_TYPE_NULL = 0,
    ELF_PROGRAM_TYPE_LOAD = 1,
};

// Load an ELF executable from a FAT file at `path` into memory. Each PT_LOAD
// segment is mapped with user permissions at its linked virtual address using
// paging. Returns the entry point address on success, or 0 on failure.
// Load an ELF32 executable from FAT into a new address space.
// Returns 0 on success.
int elf_load(const char* path, uint32_t* entryOut, uint32_t* pageDirOut);
