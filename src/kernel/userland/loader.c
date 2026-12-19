#include "loader.h"
#include <memory/paging.h>
#include <memory/pmm.h>
#include <debug.h>
#include <memory.h>

#define MODULE "USERLAND"

#define PT_LOAD                 1
#define EM_386                  3
#define ELF_MAGIC               0x464C457F      // 0x7F 'E' 'L' 'F', little endian

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} __attribute__((packed)) Elf32_Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} __attribute__((packed)) Elf32_Phdr;

// Provided by the generated blob.asm (see src/kernel/userland/blob.asm.in).
extern uint8_t _user_program_start[];
extern uint8_t _user_program_end[];

uint32_t userland_program_size(void)
{
    return (uint32_t)(_user_program_end - _user_program_start);
}

static void zero_frame(uint32_t phys)
{
    uint8_t* p = (uint8_t*)phys;
    for (uint32_t i = 0; i < PAGE_SIZE; i++)
        p[i] = 0;
}

// Copy `len` bytes from src into a virtual range mapped in `dir`.
// Assumes the range is already mapped to identity-accessible physical frames.
static int copy_to_mapped(uint32_t dir, uint32_t virt, const uint8_t* src, uint32_t len)
{
    (void)dir;
    // Pages are mapped in `dir`, but we are running in the kernel's current
    // address space. Since we allocated frames from the identity-mapped PMM
    // range, we can copy through the physical address. We look up the phys
    // by walking the page table we just created.
    uint32_t* directory = (uint32_t*)dir;
    while (len > 0)
    {
        uint32_t vpage = virt & PAGE_MASK;
        uint32_t off = virt - vpage;
        uint32_t chunk = PAGE_SIZE - off;
        if (chunk > len) chunk = len;

        uint32_t pde = directory[vpage >> 22];
        if (!(pde & PAGE_PRESENT))
            return -1;
        uint32_t* table = (uint32_t*)(pde & PAGE_MASK);
        uint32_t pte = table[(vpage >> 12) & 0x3FF];
        if (!(pte & PAGE_PRESENT))
            return -1;
        uint32_t phys = (pte & PAGE_MASK) + off;
        memcpy((void*)phys, src, chunk);

        virt += chunk;
        src += chunk;
        len -= chunk;
    }
    return 0;
}

UserProgram userland_load_program(void)
{
    UserProgram result = { 0, 0 };

    uint32_t size = userland_program_size();
    if (size < sizeof(Elf32_Ehdr))
    {
        log_err(MODULE, "No user program embedded in the kernel");
        return result;
    }

    const uint8_t* image = _user_program_start;
    const Elf32_Ehdr* ehdr = (const Elf32_Ehdr*)image;

    if (*(const uint32_t*)ehdr->e_ident != ELF_MAGIC || ehdr->e_machine != EM_386)
    {
        log_err(MODULE, "Embedded user program is not an i386 ELF");
        return result;
    }
    if (ehdr->e_phentsize != sizeof(Elf32_Phdr) ||
        ehdr->e_phnum == 0 || ehdr->e_phnum > 256 ||
        ehdr->e_phoff > size ||
        (uint64_t)ehdr->e_phnum * sizeof(Elf32_Phdr) > (uint64_t)(size - ehdr->e_phoff))
    {
        log_err(MODULE, "Embedded ELF has no valid program headers");
        return result;
    }

    const Elf32_Phdr* phdrs = (const Elf32_Phdr*)(image + ehdr->e_phoff);

    uint32_t dir = paging_create_address_space();
    if (dir == 0)
    {
        log_err(MODULE, "Failed to create user address space");
        return result;
    }

    int anyLoad = 0;
    int entryInLoad = 0;
    for (uint16_t i = 0; i < ehdr->e_phnum; i++)
    {
        const Elf32_Phdr* ph = &phdrs[i];
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0)
            continue;
        anyLoad = 1;

        if (ph->p_filesz > ph->p_memsz || ph->p_offset > size ||
            ph->p_filesz > size - ph->p_offset ||
            (uint64_t)ph->p_vaddr + ph->p_memsz > 0xC0000000ull)
        {
            log_err(MODULE, "ELF segment %d is outside the image", i);
            paging_destroy_address_space(dir);
            return result;
        }

        uint64_t segEndAddr = (uint64_t)ph->p_vaddr + ph->p_memsz;
        if (segEndAddr < ph->p_vaddr || ph->p_vaddr < 0x02000000 || segEndAddr > 0xC0000000ull)
        {
            log_err(MODULE, "ELF segment %d outside user range", i);
            paging_destroy_address_space(dir);
            return result;
        }

        uint32_t thisLo = ph->p_vaddr & PAGE_MASK;
        uint32_t thisHi = (uint32_t)((segEndAddr + PAGE_SIZE - 1) & PAGE_MASK);
        int bad = (thisLo < 0x44010000u && thisHi > 0x4400e000u);
        for (uint16_t j = 0; j < i && !bad; j++)
        {
            const Elf32_Phdr* prev = &phdrs[j];
            if (prev->p_type != PT_LOAD || prev->p_memsz == 0)
                continue;
            uint32_t plo = prev->p_vaddr & PAGE_MASK;
            uint32_t phi = (uint32_t)((((uint64_t)prev->p_vaddr + prev->p_memsz) + PAGE_SIZE - 1) & PAGE_MASK);
            if (thisLo < phi && plo < thisHi)
                bad = 1;
        }
        if (bad)
        {
            log_err(MODULE, "ELF segment %d overlaps prior segment or user stack", i);
            paging_destroy_address_space(dir);
            return result;
        }
        if (ehdr->e_entry >= ph->p_vaddr && (uint64_t)ehdr->e_entry < segEndAddr)
            entryInLoad = 1;

        uint32_t segStart = thisLo;
        uint32_t segEnd = thisHi;

        for (uint32_t va = segStart; va < segEnd; va += PAGE_SIZE)
        {
            uint32_t frame = pmm_alloc_frame();
            if (frame == 0)
            {
                log_err(MODULE, "Out of frames mapping user program");
                paging_destroy_address_space(dir);
                return result;
            }
            zero_frame(frame);
            if (paging_map_range_to(dir, va, frame, PAGE_SIZE,
                                    PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0)
            {
                pmm_free_frame(frame);
                paging_destroy_address_space(dir);
                return result;
            }
        }

        if (ph->p_filesz > 0)
        {
            if (copy_to_mapped(dir, ph->p_vaddr, image + ph->p_offset, ph->p_filesz) != 0)
            {
                log_err(MODULE, "Failed to copy ELF segment %d", i);
                paging_destroy_address_space(dir);
                return result;
            }
        }
    }

    if (!anyLoad || !entryInLoad)
    {
        log_err(MODULE, "Embedded ELF has no LOAD segments or entry outside loads");
        paging_destroy_address_space(dir);
        return result;
    }

    log_info(MODULE, "Loaded ELF user program: %d segments, entry 0x%x (dir 0x%x)",
             ehdr->e_phnum, ehdr->e_entry, dir);
    result.entry = (UserEntry)ehdr->e_entry;
    result.pageDirectoryPhys = dir;
    return result;
}
