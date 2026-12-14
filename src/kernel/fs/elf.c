#include "elf.h"
#include <fs/fat.h>
#include <memory/paging.h>
#include <memory/pmm.h>
#include <memory/heap.h>
#include <memory.h>
#include <debug.h>
#include <stddef.h>

#define MODULE "ELF"

static int copy_to_dir(uint32_t dir, uint32_t virt, const uint8_t* src, uint32_t len)
{
    uint32_t* directory = (uint32_t*)dir;
    while (len > 0)
    {
        uint32_t vpage = virt & PAGE_MASK;
        uint32_t off = virt - vpage;
        uint32_t chunk = PAGE_SIZE - off;
        if (chunk > len) chunk = len;

        uint32_t pde = directory[vpage >> 22];
        if (!(pde & PAGE_PRESENT)) return -1;
        uint32_t* table = (uint32_t*)(pde & PAGE_MASK);
        uint32_t pte = table[(vpage >> 12) & 0x3FF];
        if (!(pte & PAGE_PRESENT)) return -1;
        uint32_t phys = (pte & PAGE_MASK) + off;
        memcpy((void*)phys, src, chunk);

        virt += chunk;
        src += chunk;
        len -= chunk;
    }
    return 0;
}

int elf_load(const char* path, uint32_t* entryOut, uint32_t* pageDirOut)
{
    if (entryOut) *entryOut = 0;
    if (pageDirOut) *pageDirOut = 0;
    if (path == NULL)
        return -1;

    FAT_File* file = fat_open(path);
    if (file == NULL)
    {
        log_err(MODULE, "Failed to open %s", path);
        return -1;
    }

    uint32_t fileSize = file->Size;
    if (fileSize == 0 || fileSize > 1024 * 1024)
    {
        log_err(MODULE, "%s: bad size %u", path, fileSize);
        fat_close(file);
        return -1;
    }

    uint8_t* image = (uint8_t*)kmalloc(fileSize);
    if (image == NULL)
    {
        log_err(MODULE, "%s: out of memory (%u bytes)", path, fileSize);
        fat_close(file);
        return -1;
    }

    uint32_t read = fat_read(file, fileSize, image);
    fat_close(file);
    if (read != fileSize)
    {
        log_err(MODULE, "%s: short read %u/%u", path, read, fileSize);
        kfree(image);
        return -1;
    }

    if (fileSize < sizeof(ELFHeader))
    {
        kfree(image);
        return -1;
    }

    ELFHeader* header = (ELFHeader*)image;
    if (header->Magic[0] != ELF_MAGIC_0 || header->Magic[1] != 'E' ||
        header->Magic[2] != 'L' || header->Magic[3] != 'F' ||
        header->Bitness != ELF_BITNESS_32BIT ||
        header->Endianness != ELF_ENDIANNESS_LITTLE ||
        header->Type != ELF_TYPE_EXECUTABLE ||
        header->InstructionSet != ELF_INSTRUCTION_SET_X86)
    {
        log_err(MODULE, "%s: not a supported i386 ELF executable", path);
        kfree(image);
        return -1;
    }

    // Overflow-safe program-header validation: entry size must match the
    // struct, count bounded, and the whole table must fit in the file.
    if (header->ProgramHeaderTableEntrySize != sizeof(ELFProgramHeader) ||
        header->ProgramHeaderTableEntryCount == 0 ||
        header->ProgramHeaderTableEntryCount > 256 ||
        header->ProgramHeaderTablePosition > fileSize ||
        (uint64_t)header->ProgramHeaderTableEntryCount * sizeof(ELFProgramHeader) >
            (uint64_t)(fileSize - header->ProgramHeaderTablePosition))
    {
        log_err(MODULE, "%s: invalid program headers", path);
        kfree(image);
        return -1;
    }

    uint32_t dir = paging_create_address_space();
    if (dir == 0)
    {
        kfree(image);
        return -1;
    }

    int anyLoad = 0;
    int entryInLoad = 0;
    for (uint32_t i = 0; i < header->ProgramHeaderTableEntryCount; i++)
    {
        ELFProgramHeader* phdr = (ELFProgramHeader*)(image + header->ProgramHeaderTablePosition +
                                                     i * header->ProgramHeaderTableEntrySize);
        if (phdr->Type != ELF_PROGRAM_TYPE_LOAD)
            continue;
        if (phdr->MemorySize == 0)
            continue;
        anyLoad = 1;

        uint32_t mapSize = phdr->MemorySize;
        if (phdr->FileSize > mapSize)
        {
            log_err(MODULE, "%s: segment filesz exceeds memsz", path);
            paging_destroy_address_space(dir);
            kfree(image);
            return -1;
        }
        if (phdr->Offset > fileSize || phdr->FileSize > fileSize - phdr->Offset)
        {
            log_err(MODULE, "%s: segment outside file", path);
            paging_destroy_address_space(dir);
            kfree(image);
            return -1;
        }

        uint32_t segEndAddr = phdr->VirtualAddress + mapSize;
        if (segEndAddr < phdr->VirtualAddress || phdr->VirtualAddress < 0x02000000 || segEndAddr > 0xC0000000)
        {
            log_err(MODULE, "%s: segment outside user range (vaddr=0x%x size=0x%x)", path, phdr->VirtualAddress, mapSize);
            paging_destroy_address_space(dir);
            kfree(image);
            return -1;
        }

        // Reject page-range overlap with earlier LOAD segments (shared
        // pages would be re-zeroed/remapped, leaking frames and losing
        // the first segment's bytes) and with the user stack region
        // (stack VA 0x4400f000..0x44010000 plus guard page, scheduler.c).
        {
            uint32_t thisLo = phdr->VirtualAddress & PAGE_MASK;
            uint32_t thisHi = (uint32_t)(((uint64_t)phdr->VirtualAddress + mapSize + PAGE_SIZE - 1) & PAGE_MASK);
            int bad = (thisLo < 0x44010000u && thisHi > 0x4400e000u);
            for (uint32_t j = 0; j < i && !bad; j++)
            {
                ELFProgramHeader* prev = (ELFProgramHeader*)(image + header->ProgramHeaderTablePosition +
                                                             j * header->ProgramHeaderTableEntrySize);
                if (prev->Type != ELF_PROGRAM_TYPE_LOAD || prev->MemorySize == 0)
                    continue;
                uint32_t plo = prev->VirtualAddress & PAGE_MASK;
                uint32_t phi = (uint32_t)(((uint64_t)prev->VirtualAddress + prev->MemorySize + PAGE_SIZE - 1) & PAGE_MASK);
                if (thisLo < phi && plo < thisHi)
                    bad = 1;
            }
            if (bad)
            {
                log_err(MODULE, "%s: segment overlaps prior segment or user stack", path);
                paging_destroy_address_space(dir);
                kfree(image);
                return -1;
            }
            if (header->ProgramEntryPosition >= phdr->VirtualAddress &&
                (uint64_t)header->ProgramEntryPosition < (uint64_t)phdr->VirtualAddress + phdr->MemorySize)
                entryInLoad = 1;
        }

        uint32_t segStart = phdr->VirtualAddress & PAGE_MASK;
        uint32_t segEnd = (phdr->VirtualAddress + mapSize + PAGE_SIZE - 1) & PAGE_MASK;
        for (uint32_t va = segStart; va < segEnd; va += PAGE_SIZE)
        {
            uint32_t frame = pmm_alloc_frame();
            if (frame == 0)
            {
                log_err(MODULE, "%s: out of frames", path);
                paging_destroy_address_space(dir);
                kfree(image);
                return -1;
            }
            uint8_t* p = (uint8_t*)frame;
            for (uint32_t z = 0; z < PAGE_SIZE; z++) p[z] = 0;
            if (paging_map_range_to(dir, va, frame, PAGE_SIZE, PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0)
            {
                pmm_free_frame(frame);
                paging_destroy_address_space(dir);
                kfree(image);
                return -1;
            }
        }

        if (phdr->FileSize > 0)
        {
            if (copy_to_dir(dir, phdr->VirtualAddress, image + phdr->Offset, phdr->FileSize) != 0)
            {
                log_err(MODULE, "%s: copy failed", path);
                paging_destroy_address_space(dir);
                kfree(image);
                return -1;
            }
        }
    }

    if (!anyLoad || !entryInLoad)
    {
        log_err(MODULE, "%s: no LOAD segments or entry outside loads", path);
        paging_destroy_address_space(dir);
        kfree(image);
        return -1;
    }

    uint32_t entry = header->ProgramEntryPosition;
    kfree(image);

    log_info(MODULE, "%s loaded, entry=0x%x dir=0x%x", path, entry, dir);
    if (entryOut) *entryOut = entry;
    if (pageDirOut) *pageDirOut = dir;
    return 0;
}
