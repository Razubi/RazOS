// w_file_memory.c - WAD I/O for RazOS: preload the whole WAD into memory.
//
// Under emulation, every small random-access read of the WAD would otherwise
// travel through FAT/ATA PIO, making Doom's startup (which touches most
// lumps) take minutes. The WAD is instead read once, sequentially, into a
// heap buffer; all later reads are plain memory copies.
//
// Same interface as w_file_stdc.c (which it replaces in the build).

#include <stdio.h>
#include <string.h>

#include "m_misc.h"
#include "w_file.h"
#include "z_zone.h"

typedef struct
{
    wad_file_t wad;
    unsigned char *data; // whole file in memory
} memory_wad_file_t;

// Exported under the upstream name: w_file.c opens WADs through
// `stdc_wad_file` directly, and this implementation replaces w_file_stdc.c
// in the build (same interface, memory-backed storage).
extern wad_file_class_t stdc_wad_file;

static wad_file_t *W_Memory_OpenFile(char *path)
{
    FILE *fstream = fopen(path, "rb");
    if (fstream == NULL)
        return NULL;

    long length = M_FileLength(fstream);
    if (length <= 0)
    {
        fclose(fstream);
        return NULL;
    }

    // One linear read of the file; the buffer is static for the WAD's life.
    unsigned char *data = Z_Malloc((size_t)length, PU_STATIC, 0);
    size_t got = fread(data, 1, (size_t)length, fstream);
    fclose(fstream);
    if (got != (size_t)length)
    {
        Z_Free(data);
        return NULL;
    }

    memory_wad_file_t *result = Z_Malloc(sizeof(memory_wad_file_t), PU_STATIC, 0);
    result->wad.file_class = &stdc_wad_file;
    result->wad.mapped = NULL;
    result->wad.length = (unsigned int)length;
    result->data = data;
    return &result->wad;
}

static void W_Memory_CloseFile(wad_file_t *wad)
{
    memory_wad_file_t *mem_wad = (memory_wad_file_t *)wad;
    Z_Free(mem_wad->data);
    Z_Free(mem_wad);
}

size_t W_Memory_Read(wad_file_t *wad, unsigned int offset,
                     void *buffer, size_t buffer_len)
{
    memory_wad_file_t *mem_wad = (memory_wad_file_t *)wad;
    if (offset >= mem_wad->wad.length)
        return 0;
    size_t avail = mem_wad->wad.length - offset;
    if (buffer_len > avail)
        buffer_len = avail;
    memcpy(buffer, mem_wad->data + offset, buffer_len);
    return buffer_len;
}

wad_file_class_t stdc_wad_file =
{
    W_Memory_OpenFile,
    W_Memory_CloseFile,
    W_Memory_Read,
};
