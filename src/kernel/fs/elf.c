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

    uint32_t phdrSize = header->ProgramHeaderTableEntrySize * header->ProgramHeaderTableEntryCount;
    if (header->ProgramHeaderTablePosition + phdrSize > fileSize)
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

    for (uint32_t i = 0; i < header->ProgramHeaderTableEntryCount; i++)
    {
        ELFProgramHeader* phdr = (ELFProgramHeader*)(image + header->ProgramHeaderTablePosition +
                                                     i * header->ProgramHeaderTableEntrySize);
        if (phdr->Type != ELF_PROGRAM_TYPE_LOAD)
            continue;

        uint32_t mapSize = phdr->MemorySize;
        if (phdr->FileSize > mapSize) mapSize = phdr->FileSize;
        if (phdr->Offset + phdr->FileSize > fileSize || phdr->Offset + phdr->FileSize < phdr->Offset)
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

    uint32_t entry = header->ProgramEntryPosition;
    kfree(image);

    log_info(MODULE, "%s loaded, entry=0x%x dir=0x%x", path, entry, dir);
    if (entryOut) *entryOut = entry;
    if (pageDirOut) *pageDirOut = dir;
    return 0;
}
