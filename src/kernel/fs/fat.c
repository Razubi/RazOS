#include "fat.h"
#include <memory/paging.h>
#include <memory/heap.h>
#include <memory.h>
#include <debug.h>
#include <stddef.h>

#define MODULE "FAT"

// ---------------------------------------------------------------------------
// Minimal string/memory helpers (no libc in the kernel)
// ---------------------------------------------------------------------------

static size_t fat_strlen(const char* s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static int fat_memcmp(const void* a, const void* b, size_t n)
{
    const uint8_t* u = (const uint8_t*)a;
    const uint8_t* v = (const uint8_t*)b;
    for (size_t i = 0; i < n; i++)
    {
        if (u[i] != v[i])
            return u[i] - v[i];
    }
    return 0;
}

static void fat_memcpy(void* dst, const void* src, size_t n)
{
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    for (size_t i = 0; i < n; i++)
        d[i] = s[i];
}

static void fat_memset(void* dst, uint8_t v, size_t n)
{
    uint8_t* d = (uint8_t*)dst;
    for (size_t i = 0; i < n; i++)
        d[i] = v;
}

// ---------------------------------------------------------------------------
// Boot sector structures (packed, matching the on-disk layout)
// ---------------------------------------------------------------------------

typedef struct
{
    uint8_t  BootJumpInstruction[3];
    uint8_t  OemIdentifier[8];
    uint16_t BytesPerSector;
    uint8_t  SectorsPerCluster;
    uint16_t ReservedSectors;
    uint8_t  FatCount;
    uint16_t DirEntryCount;
    uint16_t TotalSectors;
    uint8_t  MediaDescriptorType;
    uint16_t SectorsPerFat16;
    uint16_t SectorsPerTrack;
    uint16_t Heads;
    uint32_t HiddenSectors;
    uint32_t LargeSectorCount;

    union
    {
        struct
        {
            uint8_t  DriveNumber;
            uint8_t  _Reserved1;
            uint8_t  Signature;
            uint32_t VolumeId;
            uint8_t  VolumeLabel[11];
            uint8_t  SystemId[8];
        } EBR1216;

        struct
        {
            uint32_t SectorsPerFat;
            uint16_t Flags;
            uint16_t FatVersion;
            uint32_t RootDirectoryCluster;
            uint16_t FSInfoSector;
            uint16_t BackupBootSector;
            uint8_t  _Reserved2[12];
            uint8_t  DriveNumber;
            uint8_t  _Reserved3;
            uint8_t  Signature;
            uint32_t VolumeId;
            uint8_t  VolumeLabel[11];
            uint8_t  SystemId[8];
        } EBR32;
    };
} __attribute__((packed)) FAT_BootSector;

typedef struct
{
    uint8_t  Name[11];
    uint8_t  Attributes;
    uint8_t  _Reserved;
    uint8_t  CreatedTimeTenths;
    uint16_t CreatedTime;
    uint16_t CreatedDate;
    uint16_t AccessedDate;
    uint16_t FirstClusterHigh;
    uint16_t ModifiedTime;
    uint16_t ModifiedDate;
    uint16_t FirstClusterLow;
    uint32_t Size;
} __attribute__((packed)) FAT_DirectoryEntry;

#define FAT_ATTR_READ_ONLY 0x01
#define FAT_ATTR_DIRECTORY 0x10
#define FAT_ATTR_VOLUME_ID 0x08
#define FAT_ATTR_LFN       0x0F
#define FAT_NAME_DELETED   0xE5
#define FAT_NAME_END       0x00

static FAT_Driver* g_FatDriver = NULL;

// Scratch sector for direct FAT-table byte access (FS calls are serialized by
// virtue of single-threaded syscall handling in this kernel).
static uint8_t g_FatSector[FAT_SECTOR_SIZE];

// ---------------------------------------------------------------------------
// Low-level sector access (absolute disk LBAs; fat.c tracks the partition
// offset itself in DataSectionLba/FatStartLba/RootDirLba)
// ---------------------------------------------------------------------------

static bool fat_read_sectors(uint32_t lba, uint8_t sectorCount, void* dataOut)
{
    return ata_read_sectors_raw(lba, sectorCount, dataOut);
}

static bool fat_write_sectors(uint32_t lba, uint8_t sectorCount, const void* dataIn)
{
    return ata_write_sectors_raw(lba, sectorCount, dataIn);
}

static uint32_t fat_cluster_bytes(void)
{
    return (uint32_t)g_FatDriver->SectorsPerCluster * FAT_SECTOR_SIZE;
}

static int fat_cluster_valid(uint32_t cluster)
{
    return cluster >= 2 && cluster < g_FatDriver->ClusterCount + 2;
}

static uint32_t fat_cluster_to_lba(uint32_t cluster)
{
    if (!fat_cluster_valid(cluster))
        return 0;
    return g_FatDriver->DataSectionLba + (cluster - 2) * g_FatDriver->SectorsPerCluster;
}

static int fat_is_eoc(uint32_t cluster)
{
    if (g_FatDriver->FatType == 12)
        return cluster >= 0x0FF8;
    if (g_FatDriver->FatType == 16)
        return cluster >= 0xFFF8;
    return cluster >= 0x0FFFFFF8;
}

static uint32_t fat_eoc_value(void)
{
    if (g_FatDriver->FatType == 12)
        return 0x0FFF;
    if (g_FatDriver->FatType == 16)
        return 0xFFFF;
    return 0x0FFFFFFF;
}

// ---------------------------------------------------------------------------
// FAT table access (direct sector RMW on FAT #1, mirrored to FAT #2)
// ---------------------------------------------------------------------------

static uint32_t fat_entry_offset(uint32_t cluster)
{
    if (g_FatDriver->FatType == 12)
        return cluster * 3 / 2;
    if (g_FatDriver->FatType == 16)
        return cluster * 2;
    return cluster * 4;
}

// FAT table access via a small cached window (FAT_CACHE_SIZE sectors of
// FAT #1). Writes go through the cache and are flushed to every FAT copy.
static uint32_t g_FatCacheCount = 0;

static int fat_cache_load(uint32_t sectorInFat)
{
    if (g_FatDriver->FatCachePosition != 0xFFFFFFFF &&
        sectorInFat >= g_FatDriver->FatCachePosition &&
        sectorInFat < g_FatDriver->FatCachePosition + g_FatCacheCount)
    {
        return 0;
    }
    if (sectorInFat >= g_FatDriver->SectorPerFat)
        return -1;
    uint32_t remaining = g_FatDriver->SectorPerFat - sectorInFat;
    uint32_t count = remaining > FAT_CACHE_SIZE ? FAT_CACHE_SIZE : remaining;
    if (count == 0)
        return -1;
    if (!fat_read_sectors(g_FatDriver->FatStartLba + sectorInFat,
                          (uint8_t)count, g_FatDriver->FatCache))
    {
        return -1;
    }
    g_FatDriver->FatCachePosition = sectorInFat;
    g_FatCacheCount = count;
    return 0;
}

static int fat_read_fat_byte(uint32_t fatIndex, uint8_t* out)
{
    uint32_t sectorInFat = fatIndex / FAT_SECTOR_SIZE;
    if (fat_cache_load(sectorInFat) != 0)
        return -1;
    *out = g_FatDriver->FatCache[fatIndex - g_FatDriver->FatCachePosition * FAT_SECTOR_SIZE];
    return 0;
}

static int fat_sync_fat_sector(uint32_t sectorInFat)
{
    if (g_FatDriver->FatCachePosition == 0xFFFFFFFF ||
        sectorInFat < g_FatDriver->FatCachePosition ||
        sectorInFat >= g_FatDriver->FatCachePosition + g_FatCacheCount)
        return -1;
    uint32_t off = (sectorInFat - g_FatDriver->FatCachePosition) * FAT_SECTOR_SIZE;

    // Read back existing sector contents from copy 0 (or whichever copy fails
    // first) so we can roll back all previously written copies if a later copy
    // write fails.
    uint8_t oldSector[FAT_SECTOR_SIZE];
    uint32_t primaryLba = g_FatDriver->FatStartLba + sectorInFat;
    bool hasOld = fat_read_sectors(primaryLba, 1, oldSector);

    for (uint32_t copy = 0; copy < g_FatDriver->FatCount; copy++)
    {
        uint32_t lba = g_FatDriver->FatStartLba + copy * g_FatDriver->SectorPerFat + sectorInFat;
        if (!fat_write_sectors(lba, 1, g_FatDriver->FatCache + off))
        {
            // Roll back any previously written copies up to `copy - 1` to the old content
            if (hasOld)
            {
                for (uint32_t r = 0; r < copy; r++)
                {
                    uint32_t rlba = g_FatDriver->FatStartLba + r * g_FatDriver->SectorPerFat + sectorInFat;
                    fat_write_sectors(rlba, 1, oldSector);
                }
                ata_flush();
            }
            return -1;
        }
    }
    if (!ata_flush())
    {
        if (hasOld)
        {
            for (uint32_t r = 0; r < g_FatDriver->FatCount; r++)
            {
                uint32_t rlba = g_FatDriver->FatStartLba + r * g_FatDriver->SectorPerFat + sectorInFat;
                fat_write_sectors(rlba, 1, oldSector);
            }
            ata_flush();
        }
        return -1;
    }
    return 0;
}

static int fat_write_fat_byte(uint32_t fatIndex, uint8_t value)
{
    uint32_t sectorInFat = fatIndex / FAT_SECTOR_SIZE;
    if (fat_cache_load(sectorInFat) != 0)
        return -1;
    uint32_t cacheOff = fatIndex - g_FatDriver->FatCachePosition * FAT_SECTOR_SIZE;
    g_FatDriver->FatCache[cacheOff] = value;
    return fat_sync_fat_sector(sectorInFat);
}

static uint32_t fat_get_cluster32(uint32_t cluster); // forward decl for FAT32 delegation

static uint32_t fat_get_cluster(uint32_t cluster)
{
    uint32_t off = fat_entry_offset(cluster);
    uint8_t b0 = 0, b1 = 0;
    if (fat_read_fat_byte(off, &b0) != 0)
        return fat_eoc_value();

    if (g_FatDriver->FatType == 12)
    {
        if (fat_read_fat_byte(off + 1, &b1) != 0)
            return fat_eoc_value();
        uint16_t raw = b0 | ((uint16_t)b1 << 8);
        if (cluster % 2 == 0)
            return raw & 0x0FFF;
        return raw >> 4;
    }
    if (fat_read_fat_byte(off + 1, &b1) != 0)
        return fat_eoc_value();
    if (g_FatDriver->FatType == 16)
        return b0 | ((uint16_t)b1 << 8);
    // FAT32: delegate to the full 4-byte reader (normally routed here by
    // fat_next_cluster, but safe for any direct caller too).
    return fat_get_cluster32(cluster);
}

static uint32_t fat_get_cluster32(uint32_t cluster)
{
    uint32_t off = fat_entry_offset(cluster);
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
    {
        uint8_t b = 0;
        if (fat_read_fat_byte(off + (uint32_t)i, &b) != 0)
            return fat_eoc_value();
        v |= (uint32_t)b << (i * 8);
    }
    return v & 0x0FFFFFFF;
}

static uint32_t fat_next_cluster(uint32_t cluster)
{
    if (!fat_cluster_valid(cluster))
        return fat_eoc_value();
    if (g_FatDriver->FatType == 32)
        return fat_get_cluster32(cluster);
    return fat_get_cluster(cluster);
}

static int fat_set_cluster(uint32_t cluster, uint32_t value)
{
    uint32_t off = fat_entry_offset(cluster);

    if (g_FatDriver->FatType == 12)
    {
        uint8_t b0 = 0, b1 = 0;
        if (fat_read_fat_byte(off, &b0) != 0 || fat_read_fat_byte(off + 1, &b1) != 0)
            return -1;
        uint16_t raw = b0 | ((uint16_t)b1 << 8);
        if (cluster % 2 == 0)
            raw = (raw & 0xF000) | (value & 0x0FFF);
        else
            raw = (raw & 0x000F) | ((value & 0x0FFF) << 4);

        uint32_t s0 = off / FAT_SECTOR_SIZE;
        uint32_t s1 = (off + 1) / FAT_SECTOR_SIZE;
        if (fat_cache_load(s0) != 0) return -1;
        g_FatDriver->FatCache[off - g_FatDriver->FatCachePosition * FAT_SECTOR_SIZE] = (uint8_t)(raw & 0xFF);
        if (s1 == s0)
        {
            g_FatDriver->FatCache[(off + 1) - g_FatDriver->FatCachePosition * FAT_SECTOR_SIZE] = (uint8_t)(raw >> 8);
            return fat_sync_fat_sector(s0);
        }
        if (fat_sync_fat_sector(s0) != 0) return -1;
        if (fat_cache_load(s1) != 0) return -1;
        g_FatDriver->FatCache[(off + 1) - g_FatDriver->FatCachePosition * FAT_SECTOR_SIZE] = (uint8_t)(raw >> 8);
        return fat_sync_fat_sector(s1);
    }

    if (g_FatDriver->FatType == 16)
    {
        uint32_t s0 = off / FAT_SECTOR_SIZE;
        uint32_t s1 = (off + 1) / FAT_SECTOR_SIZE;
        if (fat_cache_load(s0) != 0) return -1;
        g_FatDriver->FatCache[off - g_FatDriver->FatCachePosition * FAT_SECTOR_SIZE] = (uint8_t)(value & 0xFF);
        if (s1 == s0)
        {
            g_FatDriver->FatCache[(off + 1) - g_FatDriver->FatCachePosition * FAT_SECTOR_SIZE] = (uint8_t)((value >> 8) & 0xFF);
            return fat_sync_fat_sector(s0);
        }
        if (fat_sync_fat_sector(s0) != 0) return -1;
        if (fat_cache_load(s1) != 0) return -1;
        g_FatDriver->FatCache[(off + 1) - g_FatDriver->FatCachePosition * FAT_SECTOR_SIZE] = (uint8_t)((value >> 8) & 0xFF);
        return fat_sync_fat_sector(s1);
    }

    // FAT32: preserve top 4 reserved bits.
    uint8_t cur[4];
    for (int i = 0; i < 4; i++)
    {
        if (fat_read_fat_byte(off + (uint32_t)i, &cur[i]) != 0)
            return -1;
    }
    uint32_t reserved = ((uint32_t)cur[3] & 0xF0) << 24;
    uint32_t v = (value & 0x0FFFFFFF) | reserved;

    // Update bytes in cache, syncing when we cross a sector boundary.
    uint32_t curSector = 0xFFFFFFFF;
    for (int i = 0; i < 4; i++)
    {
        uint32_t idx = off + (uint32_t)i;
        uint32_t sec = idx / FAT_SECTOR_SIZE;
        if (sec != curSector)
        {
            if (curSector != 0xFFFFFFFF)
            {
                if (fat_sync_fat_sector(curSector) != 0) return -1;
            }
            if (fat_cache_load(sec) != 0) return -1;
            curSector = sec;
        }
        g_FatDriver->FatCache[idx - g_FatDriver->FatCachePosition * FAT_SECTOR_SIZE] = (uint8_t)((v >> (i * 8)) & 0xFF);
    }
    if (curSector != 0xFFFFFFFF)
    {
        if (fat_sync_fat_sector(curSector) != 0) return -1;
    }
    return 0;
}

static uint32_t fat_cluster_count_in_chain(uint32_t first)
{
    uint32_t count = 0;
    uint32_t cur = first;
    while (cur >= 2 && !fat_is_eoc(cur) && count < g_FatDriver->ClusterCount + 2)
    {
        count++;
        cur = fat_next_cluster(cur);
    }
    return count;
}

// Cluster number at `index` in the chain starting at `first`, or 0 if beyond.
static uint32_t fat_cluster_at(uint32_t first, uint32_t index)
{
    uint32_t cur = first;
    if (!fat_cluster_valid(cur))
        return 0;
    for (uint32_t i = 0; i < index; i++)
    {
        if (fat_is_eoc(cur) || !fat_cluster_valid(cur))
            return 0;
        cur = fat_next_cluster(cur);
        if (fat_is_eoc(cur) || !fat_cluster_valid(cur))
            return 0;
    }
    return cur;
}

static int fat_zero_cluster(uint32_t cluster)
{
    uint8_t zero[FAT_SECTOR_SIZE];
    fat_memset(zero, 0, sizeof(zero));
    uint32_t lba = fat_cluster_to_lba(cluster);
    for (uint32_t i = 0; i < g_FatDriver->SectorsPerCluster; i++)
    {
        if (!fat_write_sectors(lba + i, 1, zero))
            return -1;
    }
    return 0;
}

static uint32_t fat_alloc_cluster(void)
{
    uint32_t maxCluster = g_FatDriver->ClusterCount + 2;
    for (uint32_t c = 2; c < maxCluster; c++)
    {
        uint32_t v = fat_next_cluster(c);
        if (v == 0)
        {
            if (fat_set_cluster(c, fat_eoc_value()) != 0)
                return 0;
            if (fat_zero_cluster(c) != 0)
            {
                fat_set_cluster(c, 0);
                return 0;
            }
            return c;
        }
    }
    return 0;
}

static void fat_free_chain(uint32_t first)
{
    uint32_t cur = first;
    uint32_t guard = 0;
    while (cur >= 2 && !fat_is_eoc(cur) && guard++ < g_FatDriver->ClusterCount + 2)
    {
        uint32_t next = fat_next_cluster(cur);
        fat_set_cluster(cur, 0);
        cur = next;
    }
}

// Ensure the chain starting at *firstCluster has at least `needed` clusters.
// New clusters are zeroed. Returns 0 on success.
static int fat_ensure_clusters(uint32_t* firstCluster, uint32_t needed)
{
    if (needed == 0)
        return 0;

    if (*firstCluster < 2)
    {
        uint32_t c = fat_alloc_cluster();
        if (c == 0)
            return -1;
        *firstCluster = c;
    }

    uint32_t have = fat_cluster_count_in_chain(*firstCluster);
    while (have < needed)
    {
        uint32_t tail = fat_cluster_at(*firstCluster, have - 1);
        if (tail == 0)
            return -1;
        uint32_t c = fat_alloc_cluster();
        if (c == 0)
            return -1;
        if (fat_set_cluster(tail, c) != 0)
        {
            fat_set_cluster(c, 0); // release the orphaned new cluster
            return -1;
        }
        have++;
    }
    return 0;
}

// Truncate a chain to `size` bytes (freeing excess clusters). Updates
// *firstCluster (may become 0 when size==0). Returns 0 on success.
static int fat_truncate_chain(uint32_t* firstCluster, uint32_t size)
{
    uint32_t clusterBytes = fat_cluster_bytes();
    uint32_t needed = (size + clusterBytes - 1) / clusterBytes;

    if (*firstCluster < 2)
        return 0;

    if (needed == 0)
    {
        fat_free_chain(*firstCluster);
        *firstCluster = 0;
        return 0;
    }

    uint32_t have = fat_cluster_count_in_chain(*firstCluster);
    if (have <= needed)
        return 0;

    uint32_t cut = fat_cluster_at(*firstCluster, needed - 1);
    if (cut == 0)
        return -1;
    uint32_t rest = fat_next_cluster(cut);
    if (fat_set_cluster(cut, fat_eoc_value()) != 0)
        return -1;
    if (rest >= 2 && !fat_is_eoc(rest))
        fat_free_chain(rest);
    return 0;
}

// ---------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------

static void fat_disable(void)
{
    if (g_FatDriver != NULL)
    {
        if (g_FatDriver->FatCache != NULL)
        {
            kfree(g_FatDriver->FatCache);
            g_FatDriver->FatCache = NULL;
        }
        kfree(g_FatDriver);
        g_FatDriver = NULL;
    }
}

bool fat_initialize(void)
{
    if (g_FatDriver != NULL)
        return true;

    g_FatDriver = (FAT_Driver*)kmalloc(sizeof(FAT_Driver));
    if (g_FatDriver == NULL)
    {
        log_crit(MODULE, "Out of memory allocating FAT driver");
        return false;
    }
    memset(g_FatDriver, 0, (uint16_t)sizeof(FAT_Driver));

    g_FatDriver->FatCache = (uint8_t*)kmalloc(FAT_CACHE_SIZE * FAT_SECTOR_SIZE);
    if (g_FatDriver->FatCache == NULL)
    {
        log_crit(MODULE, "Out of memory allocating FAT cache");
        fat_disable();
        return false;
    }
    g_FatDriver->FatCachePosition = 0xFFFFFFFF;
    for (int i = 0; i < FAT_MAX_FILES; i++)
        g_FatDriver->OpenedFiles[i].BufferedLba = 0xFFFFFFFF;

    uint8_t bootSector[FAT_SECTOR_SIZE];
    if (!fat_read_sectors(ata_partition_offset(), 1, bootSector))
    {
        log_crit(MODULE, "Failed to read FAT boot sector");
        fat_disable();
        return false;
    }

    FAT_BootSector bs;
    fat_memcpy(&bs, bootSector, sizeof(FAT_BootSector));

    uint16_t signature = *(uint16_t*)(bootSector + 510);
    if (signature != 0xAA55)
    {
        log_warn(MODULE, "Invalid boot sector signature 0x%x (expected 0xAA55)", signature);
        fat_disable();
        return false;
    }
    if (bs.BytesPerSector != FAT_SECTOR_SIZE)
    {
        log_warn(MODULE, "Unsupported bytes/sector %u", bs.BytesPerSector);
        fat_disable();
        return false;
    }
    if (bs.SectorsPerCluster == 0 || bs.FatCount == 0 || bs.ReservedSectors == 0)
    {
        log_warn(MODULE, "Invalid FAT BPB (spc=%u fats=%u rsv=%u)",
                 bs.SectorsPerCluster, bs.FatCount, bs.ReservedSectors);
        fat_disable();
        return false;
    }

    g_FatDriver->SectorCount = bs.TotalSectors;
    if (g_FatDriver->SectorCount == 0)
        g_FatDriver->SectorCount = bs.LargeSectorCount;

    g_FatDriver->SectorsPerCluster = bs.SectorsPerCluster;
    g_FatDriver->ReservedSectors = bs.ReservedSectors;
    g_FatDriver->FatCount = bs.FatCount;
    g_FatDriver->FatStartLba = ata_partition_offset() + bs.ReservedSectors;

    bool isFat32 = false;
    g_FatDriver->SectorPerFat = bs.SectorsPerFat16;
    if (g_FatDriver->SectorPerFat == 0)
    {
        isFat32 = true;
        g_FatDriver->SectorPerFat = bs.EBR32.SectorsPerFat;
    }

    if (g_FatDriver->SectorPerFat == 0 || g_FatDriver->SectorCount == 0)
    {
        log_warn(MODULE, "Invalid FAT parameters (spf=%u total=%u), disabling FAT",
                 g_FatDriver->SectorPerFat, g_FatDriver->SectorCount);
        fat_disable();
        return false;
    }

    // Geometry sanity: SPC must be a power of two, and the FAT area must
    // fit inside the volume (all in 64-bit to avoid wrap/underflow).
    if ((bs.SectorsPerCluster & (bs.SectorsPerCluster - 1)) != 0 ||
        (uint64_t)g_FatDriver->SectorPerFat * g_FatDriver->FatCount >
            (uint64_t)g_FatDriver->SectorCount)
    {
        log_warn(MODULE, "Invalid FAT geometry (spc=%u spf=%u fats=%u total=%u)",
                 bs.SectorsPerCluster, g_FatDriver->SectorPerFat,
                 g_FatDriver->FatCount, g_FatDriver->SectorCount);
        fat_disable();
        return false;
    }

    uint32_t dataSection = g_FatDriver->FatStartLba +
        g_FatDriver->SectorPerFat * g_FatDriver->FatCount;

    if (isFat32)
    {
        g_FatDriver->DataSectionLba = dataSection;
        g_FatDriver->RootDirCluster = bs.EBR32.RootDirectoryCluster;
        g_FatDriver->FatType = 32;
        g_FatDriver->RootDirLba = 0;
        g_FatDriver->RootDirSize = 0;
    }
    else
    {
        uint32_t rootDirSize = sizeof(FAT_DirectoryEntry) * bs.DirEntryCount;
        uint32_t rootDirSectors =
            (rootDirSize + FAT_SECTOR_SIZE - 1) / FAT_SECTOR_SIZE;
        g_FatDriver->RootDirLba = dataSection;
        g_FatDriver->RootDirSize = rootDirSize;
        g_FatDriver->DataSectionLba = dataSection + rootDirSectors;
        g_FatDriver->RootDirCluster = 0;
        if (g_FatDriver->DataSectionLba - ata_partition_offset() >= g_FatDriver->SectorCount)
        {
            log_warn(MODULE, "FAT data section outside volume, disabling FAT");
            fat_disable();
            return false;
        }
        uint32_t dataClusters =
            (g_FatDriver->SectorCount - (g_FatDriver->DataSectionLba - ata_partition_offset())) /
            g_FatDriver->SectorsPerCluster;
        g_FatDriver->FatType = dataClusters < 0xFF5 ? 12 : 16;
    }

    if (g_FatDriver->DataSectionLba - ata_partition_offset() >= g_FatDriver->SectorCount)
    {
        log_warn(MODULE, "FAT data section outside volume, disabling FAT");
        fat_disable();
        return false;
    }
    uint32_t dataSectors = g_FatDriver->SectorCount -
        (g_FatDriver->DataSectionLba - ata_partition_offset());
    g_FatDriver->ClusterCount = dataSectors / g_FatDriver->SectorsPerCluster;

    log_info(MODULE, "FAT%u initialized: %u sectors, %u sectors/cluster, data at LBA %u",
             g_FatDriver->FatType, g_FatDriver->SectorCount,
             g_FatDriver->SectorsPerCluster, g_FatDriver->DataSectionLba);

    FAT_FileData* root = &g_FatDriver->OpenedFiles[0];
    root->Public.Handle = 0;
    root->Public.IsDirectory = true;
    root->Public.Position = 0;
    root->Public.Size = 0;
    root->Opened = true;
    root->Writable = false;
    root->Append = false;
    root->BufferedLba = 0xFFFFFFFF;
    root->Path[0] = '\0';
    root->CurrentSectorInCluster = 0;

    if (isFat32)
    {
        root->FirstCluster = g_FatDriver->RootDirCluster;
        root->CurrentCluster = g_FatDriver->RootDirCluster;
    }
    else
    {
        root->FirstCluster = g_FatDriver->RootDirLba;
        root->CurrentCluster = g_FatDriver->RootDirLba;
    }

    {
        uint32_t rootLba = isFat32 ? fat_cluster_to_lba(root->CurrentCluster)
                                   : g_FatDriver->RootDirLba;
        if (!fat_read_sectors(rootLba, 1, root->Buffer))
        {
            log_crit(MODULE, "Failed to read root directory");
            fat_disable();
            return false;
        }
        root->BufferedLba = rootLba;
    }

    for (int i = 1; i < FAT_MAX_FILES; i++)
    {
        g_FatDriver->OpenedFiles[i].Opened = false;
        g_FatDriver->OpenedFiles[i].BufferedLba = 0xFFFFFFFF;
    }

    return true;
}

FAT_Driver* fat_driver(void)
{
    return g_FatDriver;
}

// ---------------------------------------------------------------------------
// Short-name handling
// ---------------------------------------------------------------------------

static void fat_get_short_name(const char* name, char shortName[12])
{
    for (int i = 0; i < 11; i++)
        shortName[i] = ' ';
    shortName[11] = '\0';

    const char* ext = 0;
    for (const char* p = name; *p; p++)
    {
        if (*p == '.')
        {
            ext = p;
            break;
        }
    }
    if (ext == 0)
        ext = name + 11;

    for (int i = 0; i < 8 && name[i] && name + i < ext; i++)
    {
        char c = name[i];
        if (c >= 'a' && c <= 'z')
            c -= 32;
        shortName[i] = c;
    }

    if (ext != name + 11)
    {
        for (int i = 0; i < 3 && ext[i + 1]; i++)
        {
            char c = ext[i + 1];
            if (c >= 'a' && c <= 'z')
                c -= 32;
            shortName[i + 8] = c;
        }
    }
}

static void fat_format_short_name(const uint8_t name11[11], char* out, size_t outSize)
{
    if (outSize == 0)
        return;
    size_t n = 0;
    int nameLen = 8;
    while (nameLen > 0 && name11[nameLen - 1] == ' ')
        nameLen--;
    for (int i = 0; i < nameLen && n + 1 < outSize; i++)
    {
        char c = (char)name11[i];
        if (c >= 'A' && c <= 'Z')
            c = c - 'A' + 'a';
        out[n++] = c;
    }
    int extLen = 3;
    while (extLen > 0 && name11[8 + extLen - 1] == ' ')
        extLen--;
    if (extLen > 0 && n + 1 < outSize)
    {
        out[n++] = '.';
        for (int i = 0; i < extLen && n + 1 < outSize; i++)
        {
            char c = (char)name11[8 + i];
            if (c >= 'A' && c <= 'Z')
                c = c - 'A' + 'a';
            out[n++] = c;
        }
    }
    out[n] = 0;
}

static uint32_t fat_entry_first_cluster(const FAT_DirectoryEntry* e)
{
    return e->FirstClusterLow + ((uint32_t)e->FirstClusterHigh << 16);
}

static void fat_entry_set_first_cluster(FAT_DirectoryEntry* e, uint32_t cluster)
{
    e->FirstClusterLow = (uint16_t)(cluster & 0xFFFF);
    e->FirstClusterHigh = (uint16_t)(cluster >> 16);
}

// ---------------------------------------------------------------------------
// Directory streams: load a whole directory into a kmalloc'd buffer so entry
// lookup/update is straightforward. Directories in this OS are small.
// ---------------------------------------------------------------------------

typedef struct
{
    uint32_t firstCluster;  // unused for the FAT12/16 root directory
    int isFat16Root;
} FatDirRef;

static FatDirRef fat_root_ref(void)
{
    FatDirRef r;
    if (g_FatDriver->FatType == 32)
    {
        r.firstCluster = g_FatDriver->RootDirCluster;
        r.isFat16Root = 0;
    }
    else
    {
        r.firstCluster = 0;
        r.isFat16Root = 1;
    }
    return r;
}

static int fat_dir_ref_equal(FatDirRef a, FatDirRef b)
{
    return a.isFat16Root == b.isFat16Root && a.firstCluster == b.firstCluster;
}

// Load directory contents. Caller frees *outBuf. Returns 0 on success.
static int fat_load_dir(FatDirRef dir, uint8_t** outBuf, uint32_t* outSize)
{
    uint32_t size;
    uint8_t* buf;

    if (dir.isFat16Root)
    {
        size = g_FatDriver->RootDirSize;
        if (size == 0)
            return -1;
        uint32_t sectors = (size + FAT_SECTOR_SIZE - 1) / FAT_SECTOR_SIZE;
        // Allocate whole sectors: reading `sectors` full sectors into a
        // `size`-byte buffer overflows when size is not 512-aligned.
        buf = (uint8_t*)kmalloc(sectors * FAT_SECTOR_SIZE);
        if (buf == NULL)
            return -1;
        for (uint32_t done = 0; done < sectors; done++)
        {
            if (!fat_read_sectors(g_FatDriver->RootDirLba + done, 1,
                                  buf + done * FAT_SECTOR_SIZE))
            {
                kfree(buf);
                return -1;
            }
        }
        *outBuf = buf;
        *outSize = size;
        return 0;
    }

    uint32_t clusters = fat_cluster_count_in_chain(dir.firstCluster);
    if (clusters == 0)
        return -1;
    size = clusters * fat_cluster_bytes();
    if (size > 4 * 1024 * 1024)
        return -1;
    buf = (uint8_t*)kmalloc(size);
    if (buf == NULL)
        return -1;

    uint32_t cur = dir.firstCluster;
    uint32_t offset = 0;
    while (cur >= 2 && !fat_is_eoc(cur) && offset < size)
    {
        uint32_t lba = fat_cluster_to_lba(cur);
        for (uint32_t s = 0; s < g_FatDriver->SectorsPerCluster && offset < size; s++)
        {
            if (!fat_read_sectors(lba + s, 1, buf + offset))
            {
                kfree(buf);
                return -1;
            }
            offset += FAT_SECTOR_SIZE;
        }
        cur = fat_next_cluster(cur);
    }

    *outBuf = buf;
    *outSize = size;
    return 0;
}

// Map a byte offset within a directory to its on-disk LBA + sector offset.
static int fat_dir_offset_to_lba(FatDirRef dir, uint32_t offset,
                                 uint32_t* lbaOut, uint32_t* offOut)
{
    if (dir.isFat16Root)
    {
        if (offset >= g_FatDriver->RootDirSize)
            return -1;
        *lbaOut = g_FatDriver->RootDirLba + offset / FAT_SECTOR_SIZE;
        *offOut = offset % FAT_SECTOR_SIZE;
        return 0;
    }

    uint32_t clusterBytes = fat_cluster_bytes();
    uint32_t cluster = fat_cluster_at(dir.firstCluster, offset / clusterBytes);
    if (cluster == 0)
        return -1;
    *lbaOut = fat_cluster_to_lba(cluster) + (offset % clusterBytes) / FAT_SECTOR_SIZE;
    *offOut = offset % FAT_SECTOR_SIZE;
    return 0;
}

// Write one 32-byte directory entry at byteOffset in directory `dir`.
static int fat_write_dir_entry(FatDirRef dir, uint32_t byteOffset,
                               const FAT_DirectoryEntry* entry)
{
    uint32_t lba, off;
    if (fat_dir_offset_to_lba(dir, byteOffset, &lba, &off) != 0)
        return -1;
    uint8_t sector[FAT_SECTOR_SIZE];
    if (!fat_read_sectors(lba, 1, sector))
        return -1;
    fat_memcpy(sector + off, entry, sizeof(FAT_DirectoryEntry));
    if (!fat_write_sectors(lba, 1, sector))
        return -1;
    if (!ata_flush())
        return -1;
    return 0;
}

// Find an entry by 8.3 name in a loaded directory buffer. Returns entry index
// (byte offset = index*32) or -1.
static int fat_dir_find_in_buf(const uint8_t* buf, uint32_t size,
                               const char shortName[12], uint32_t* offsetOut)
{
    for (uint32_t off = 0; off + sizeof(FAT_DirectoryEntry) <= size; off += sizeof(FAT_DirectoryEntry))
    {
        const FAT_DirectoryEntry* e = (const FAT_DirectoryEntry*)(buf + off);
        if (e->Name[0] == FAT_NAME_END)
            return -1;
        if ((uint8_t)e->Name[0] == FAT_NAME_DELETED)
            continue;
        // Never match LFN fragments or the volume label as a file name.
        if (e->Attributes == FAT_ATTR_LFN || (e->Attributes & FAT_ATTR_VOLUME_ID))
            continue;
        if (fat_memcmp(shortName, e->Name, 11) == 0)
        {
            if (offsetOut)
                *offsetOut = off;
            return 0;
        }
    }
    return -1;
}

// Find first free slot (deleted or end marker) in a loaded directory.
static int fat_dir_free_slot(const uint8_t* buf, uint32_t size, uint32_t* offsetOut)
{
    for (uint32_t off = 0; off + sizeof(FAT_DirectoryEntry) <= size; off += sizeof(FAT_DirectoryEntry))
    {
        const FAT_DirectoryEntry* e = (const FAT_DirectoryEntry*)(buf + off);
        if (e->Name[0] == FAT_NAME_END || (uint8_t)e->Name[0] == FAT_NAME_DELETED)
        {
            *offsetOut = off;
            return 0;
        }
    }
    return -1;
}

// Append one zeroed cluster to a (non-root) directory chain. Returns the new
// cluster or 0.
static uint32_t fat_dir_extend(FatDirRef dir)
{
    if (dir.isFat16Root)
        return 0;
    // Validate and find the tail BEFORE allocating, so a failure cannot
    // orphan a freshly allocated cluster.
    if (dir.firstCluster < 2)
        return 0; // caller handles empty dirs separately; shouldn't happen
    uint32_t count = fat_cluster_count_in_chain(dir.firstCluster);
    uint32_t tail = fat_cluster_at(dir.firstCluster, count - 1);
    if (tail == 0)
        return 0;
    uint32_t c = fat_alloc_cluster();
    if (c == 0)
        return 0;
    if (fat_set_cluster(tail, c) != 0)
    {
        fat_set_cluster(c, 0); // release the orphaned new cluster
        return 0;
    }
    return c;
}

// ---------------------------------------------------------------------------
// Path lookup (absolute paths; VFS normalizes "." / ".." / cwd before calling,
// but "." and ".." components are also handled here for robustness)
// ---------------------------------------------------------------------------

typedef struct
{
    FAT_DirectoryEntry entry;   // valid when found
    FatDirRef parentDir;        // directory containing the entry
    uint32_t entryOffset;       // byte offset of entry inside parentDir
    int found;
    int isRoot;                 // path was "/" itself
} FatLookup;

#define FAT_MAX_COMPONENTS 16

static void fat_copy_component(const char* src, uint32_t len, char* dst, uint32_t dstSize)
{
    if (len >= dstSize)
        len = dstSize - 1;
    fat_memcpy(dst, src, len);
    dst[len] = '\0';
}

// Resolve absolute `path` to its directory entry. Returns 0 and fills *out
// (out->found set) or -1 on error.
static int fat_lookup(const char* path, FatLookup* out)
{
    fat_memset(out, 0, sizeof(*out));
    if (g_FatDriver == NULL || path == NULL)
        return -1;

    FatDirRef stack[FAT_MAX_COMPONENTS];
    int depth = 0;
    FatDirRef current = fat_root_ref();
    stack[depth++] = current;

    const char* p = path;
    while (*p == '/')
        p++;
    if (*p == '\0')
    {
        out->found = 1;
        out->isRoot = 1;
        fat_memset(&out->entry, 0, sizeof(out->entry));
        out->entry.Attributes = FAT_ATTR_DIRECTORY;
        fat_entry_set_first_cluster(&out->entry,
            g_FatDriver->FatType == 32 ? g_FatDriver->RootDirCluster : 0);
        return 0;
    }

    int components = 0;
    while (*p)
    {
        const char* slash = p;
        while (*slash && *slash != '/')
            slash++;
        uint32_t len = (uint32_t)(slash - p);
        char comp[64];
        fat_copy_component(p, len, comp, sizeof(comp));

        // Advance to next component first.
        const char* next = *slash ? slash + 1 : slash;
        while (*next == '/')
            next++;
        int isLast = (*next == '\0');

        if (len == 1 && comp[0] == '.')
        {
            p = next;
            continue;
        }
        if (len == 2 && comp[0] == '.' && comp[1] == '.')
        {
            if (depth > 1)
                depth--;
            current = stack[depth - 1];
            p = next;
            continue;
        }

        if (components >= FAT_MAX_COMPONENTS)
            return -1;
        components++;

        char shortName[12];
        fat_get_short_name(comp, shortName);

        uint8_t* buf = 0;
        uint32_t size = 0;
        if (fat_load_dir(current, &buf, &size) != 0)
            return -1;

        uint32_t off = 0;
        int found = fat_dir_find_in_buf(buf, size, shortName, &off);
        if (found != 0)
        {
            kfree(buf);
            out->found = 0;
            out->parentDir = current;
            out->entryOffset = 0;
            // Report the leaf name via entry.Name for create-checks: store the
            // short name so callers can distinguish "not found" cleanly.
            fat_memcpy(out->entry.Name, shortName, 11);
            return 0;
        }

        FAT_DirectoryEntry entry;
        fat_memcpy(&entry, buf + off, sizeof(entry));
        kfree(buf);

        if (isLast)
        {
            out->found = 1;
            out->entry = entry;
            out->parentDir = current;
            out->entryOffset = off;
            return 0;
        }

        if (!(entry.Attributes & FAT_ATTR_DIRECTORY))
            return -1;

        FatDirRef sub;
        uint32_t fc = fat_entry_first_cluster(&entry);
        if (fc < 2)
            return -1; // corrupt subdir entry: do not silently resolve to root
        sub.firstCluster = fc;
        sub.isFat16Root = 0;

        if (depth < FAT_MAX_COMPONENTS)
            stack[depth++] = sub;
        current = sub;
        p = next;
    }

    // Path ended with "." / ".." etc.: current directory itself.
    out->found = 1;
    out->isRoot = fat_dir_ref_equal(current, fat_root_ref());
    fat_memset(&out->entry, 0, sizeof(out->entry));
    out->entry.Attributes = FAT_ATTR_DIRECTORY;
    fat_entry_set_first_cluster(&out->entry, current.isFat16Root ? 0 : current.firstCluster);
    out->parentDir = current;
    return 0;
}

// Split absolute path into parent path + leaf component. parentOut receives
// "/" when there is no intermediate directory.
static int fat_split_path(const char* path, char* parentOut, uint32_t parentSize,
                          char* leafOut, uint32_t leafSize)
{
    if (path == NULL || parentOut == NULL || leafOut == NULL)
        return -1;
    uint32_t len = (uint32_t)fat_strlen(path);
    while (len > 1 && path[len - 1] == '/')
        len--;
    if (len == 0 || (len == 1 && path[0] == '/') || len >= 128)
        return -1;

    int lastSlash = -1;
    for (uint32_t i = 0; i < len; i++)
    {
        if (path[i] == '/')
            lastSlash = (int)i;
    }

    uint32_t parentLen = (lastSlash <= 0) ? 1 : (uint32_t)lastSlash;
    if (parentLen + 1 > parentSize)
        return -1;
    if (lastSlash <= 0)
    {
        parentOut[0] = '/';
        parentOut[parentLen] = '\0';
    }
    else
    {
        fat_memcpy(parentOut, path, parentLen);
        parentOut[parentLen] = '\0';
    }

    uint32_t leafStart = (uint32_t)(lastSlash + 1);
    uint32_t leafLen = len - leafStart;
    if (leafLen == 0 || leafLen + 1 > leafSize)
        return -1;
    fat_memcpy(leafOut, path + leafStart, leafLen);
    leafOut[leafLen] = '\0';
    return 0;
}

// Resolve the parent directory of `path` and prepare a slot for a new entry.
// On success fills *parentOut/*slotOffset/*shortNameOut. If an entry already
// exists at the leaf, returns 1 with *existingOut filled.
static int fat_prepare_create(const char* path, FatDirRef* parentOut,
                              uint32_t* slotOffsetOut, char shortNameOut[12],
                              FatLookup* existingOut)
{
    char parentPath[128];
    char leaf[64];
    if (fat_split_path(path, parentPath, sizeof(parentPath), leaf, sizeof(leaf)) != 0)
        return -1;

    FatLookup parentLookup;
    if (fat_lookup(parentPath, &parentLookup) != 0 || !parentLookup.found)
        return -1;
    if (!(parentLookup.entry.Attributes & FAT_ATTR_DIRECTORY))
        return -1;

    FatDirRef parent;
    if (parentLookup.isRoot)
    {
        parent = fat_root_ref();
    }
    else
    {
        uint32_t fc = fat_entry_first_cluster(&parentLookup.entry);
        if (fc < 2)
            return -1; // corrupt parent entry: fail rather than create in root
        parent.firstCluster = fc;
        parent.isFat16Root = 0;
    }

    fat_get_short_name(leaf, shortNameOut);

    uint8_t* buf = 0;
    uint32_t size = 0;
    if (fat_load_dir(parent, &buf, &size) != 0)
        return -1;

    uint32_t off = 0;
    if (fat_dir_find_in_buf(buf, size, shortNameOut, &off) == 0)
    {
        if (existingOut != 0)
        {
            fat_memcpy(&existingOut->entry, buf + off, sizeof(FAT_DirectoryEntry));
            existingOut->parentDir = parent;
            existingOut->entryOffset = off;
            existingOut->found = 1;
        }
        kfree(buf);
        *parentOut = parent;
        *slotOffsetOut = off;
        return 1;
    }

    if (fat_dir_free_slot(buf, size, &off) != 0)
    {
        // No free slot: extend the directory chain (not possible for the
        // FAT12/16 root directory) and retry once.
        kfree(buf);
        uint32_t nc = fat_dir_extend(parent);
        if (nc == 0)
            return -1;
        if (fat_load_dir(parent, &buf, &size) != 0)
            return -1;
        if (fat_dir_free_slot(buf, size, &off) != 0)
        {
            kfree(buf);
            return -1;
        }
    }

    kfree(buf);
    *parentOut = parent;
    *slotOffsetOut = off;
    return 0;
}

static void fat_init_entry(FAT_DirectoryEntry* e, const char shortName[12],
                           uint8_t attributes, uint32_t firstCluster, uint32_t size)
{
    fat_memset(e, 0, sizeof(*e));
    fat_memcpy(e->Name, shortName, 11);
    e->Attributes = attributes;
    fat_entry_set_first_cluster(e, firstCluster);
    e->Size = size;
}

// ---------------------------------------------------------------------------
// Path-based operations
// ---------------------------------------------------------------------------

// Decode FAT date/time fields to seconds since 1970-01-01 (UTC).
static uint32_t fat_decode_datetime(uint16_t date, uint16_t time)
{
    int year = ((date >> 9) & 0x7F) + 1980;
    int month = (date >> 5) & 0x0F;
    int day = date & 0x1F;
    int hour = (time >> 11) & 0x1F;
    int min = (time >> 5) & 0x3F;
    int sec = (time & 0x1F) * 2;
    if (month < 1 || month > 12 || day < 1 || day > 31)
        return 0;
    // Days from civil (Howard Hinnant's algorithm), relative to 1970-01-01.
    int y = year - (month <= 2 ? 1 : 0);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (unsigned)(month + (month > 2 ? -3 : 9)) + 2) / 5 + (unsigned)day - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
    if (days < 0)
        return 0;
    return (uint32_t)(days * 86400 + hour * 3600 + min * 60 + sec);
}

int fat_stat(const char* path, FAT_Stat* out)
{
    if (out == 0)
        return -1;
    FatLookup lk;
    if (fat_lookup(path, &lk) != 0 || !lk.found)
        return -1;
    out->isDir = (lk.entry.Attributes & FAT_ATTR_DIRECTORY) ? 1 : 0;
    out->size = out->isDir ? 0 : lk.entry.Size;
    out->firstCluster = fat_entry_first_cluster(&lk.entry);
    out->mode = out->isDir ? (0040755u) : (0100644u);
    out->mtime = lk.isRoot ? 0 : fat_decode_datetime(lk.entry.ModifiedDate, lk.entry.ModifiedTime);
    return 0;
}

int fat_create(const char* path, int truncateIfExists)
{
    FatDirRef parent;
    uint32_t slot = 0;
    char shortName[12];
    FatLookup existing;
    int r = fat_prepare_create(path, &parent, &slot, shortName, &existing);
    if (r < 0)
        return -1;

    if (r == 1)
    {
        if (existing.entry.Attributes & FAT_ATTR_DIRECTORY)
            return -1;
        if (!truncateIfExists)
            return 0;
        uint32_t fc = fat_entry_first_cluster(&existing.entry);
        fat_free_chain(fc);
        existing.entry.Size = 0;
        fat_entry_set_first_cluster(&existing.entry, 0);
        return fat_write_dir_entry(parent, slot, &existing.entry);
    }

    FAT_DirectoryEntry e;
    fat_init_entry(&e, shortName, 0x20, 0, 0);
    return fat_write_dir_entry(parent, slot, &e);
}

int fat_mkdir(const char* path)
{
    FatDirRef parent;
    uint32_t slot = 0;
    char shortName[12];
    if (fat_prepare_create(path, &parent, &slot, shortName, 0) != 0)
        return -1;

    uint32_t cluster = fat_alloc_cluster();
    if (cluster == 0)
        return -1;

    // Write "." and ".." into the new directory's first cluster.
    uint8_t sector[FAT_SECTOR_SIZE];
    fat_memset(sector, 0, sizeof(sector));
    FAT_DirectoryEntry dot, dotdot;
    char dotName[12];
    fat_memset(dotName, ' ', 11);
    dotName[11] = '\0';
    dotName[0] = '.';
    fat_init_entry(&dot, dotName, FAT_ATTR_DIRECTORY, cluster, 0);
    fat_memcpy(sector + 0, &dot, sizeof(dot));

    char dotdotName[12];
    fat_memset(dotdotName, ' ', 11);
    dotdotName[11] = '\0';
    dotdotName[0] = '.';
    dotdotName[1] = '.';
    uint32_t parentCluster;
    if (parent.isFat16Root)
        parentCluster = 0;
    else if (fat_dir_ref_equal(parent, fat_root_ref()) && g_FatDriver->FatType == 32)
        parentCluster = g_FatDriver->RootDirCluster;
    else
        parentCluster = parent.firstCluster;
    fat_init_entry(&dotdot, dotdotName, FAT_ATTR_DIRECTORY, parentCluster, 0);
    fat_memcpy(sector + sizeof(FAT_DirectoryEntry), &dotdot, sizeof(dotdot));

    if (!fat_write_sectors(fat_cluster_to_lba(cluster), 1, sector))
    {
        fat_free_chain(cluster);
        return -1;
    }

    FAT_DirectoryEntry e;
    fat_init_entry(&e, shortName, FAT_ATTR_DIRECTORY, cluster, 0);
    if (fat_write_dir_entry(parent, slot, &e) != 0)
    {
        fat_free_chain(cluster);
        return -1;
    }
    return 0;
}

static void fat_delete_preceding_lfn(FatDirRef parent, uint32_t entryOffset);

int fat_rmdir(const char* path)
{
    FatLookup lk;
    if (fat_lookup(path, &lk) != 0 || !lk.found || lk.isRoot)
        return -1;
    if (!(lk.entry.Attributes & FAT_ATTR_DIRECTORY))
        return -1;

    FatDirRef sub;
    sub.firstCluster = fat_entry_first_cluster(&lk.entry);
    sub.isFat16Root = 0;

    uint8_t* buf = 0;
    uint32_t size = 0;
    // Fail closed: a directory we cannot inspect (invalid cluster or load
    // failure) must not be treated as empty and deleted.
    if (sub.firstCluster < 2 || fat_load_dir(sub, &buf, &size) != 0)
        return -1;
    if (1)
    {
        for (uint32_t off = 0; off + sizeof(FAT_DirectoryEntry) <= size; off += sizeof(FAT_DirectoryEntry))
        {
            const FAT_DirectoryEntry* e = (const FAT_DirectoryEntry*)(buf + off);
            if (e->Name[0] == FAT_NAME_END)
                break;
            if ((uint8_t)e->Name[0] == FAT_NAME_DELETED)
                continue;
            if (e->Attributes == FAT_ATTR_LFN || (e->Attributes & FAT_ATTR_VOLUME_ID))
                continue;
            if (e->Name[0] == '.' && (e->Name[1] == ' ' || (e->Name[1] == '.' && e->Name[2] == ' ')))
                continue;
            kfree(buf);
            return -1; // not empty
        }
        kfree(buf);
    }

    fat_delete_preceding_lfn(lk.parentDir, lk.entryOffset);
    FAT_DirectoryEntry dead = lk.entry;
    dead.Name[0] = (uint8_t)FAT_NAME_DELETED;
    if (fat_write_dir_entry(lk.parentDir, lk.entryOffset, &dead) != 0)
        return -1;
    fat_free_chain(sub.firstCluster);
    return 0;
}

// Delete LFN entries immediately preceding `entryOffset` in a directory
// (they belong to the file being removed/moved; leaving them live would
// re-associate them with the next short entry reusing the slot).
static void fat_delete_preceding_lfn(FatDirRef parent, uint32_t entryOffset)
{
    uint8_t* buf = 0;
    uint32_t size = 0;
    if (fat_load_dir(parent, &buf, &size) != 0)
        return;
    while (entryOffset >= sizeof(FAT_DirectoryEntry))
    {
        uint32_t prev = entryOffset - (uint32_t)sizeof(FAT_DirectoryEntry);
        const FAT_DirectoryEntry* e = (const FAT_DirectoryEntry*)(buf + prev);
        if (e->Attributes != FAT_ATTR_LFN)
            break;
        FAT_DirectoryEntry dead = *e;
        dead.Name[0] = (uint8_t)FAT_NAME_DELETED;
        if (fat_write_dir_entry(parent, prev, &dead) != 0)
            break;
        entryOffset = prev;
    }
    kfree(buf);
}

int fat_unlink(const char* path)
{
    FatLookup lk;
    if (fat_lookup(path, &lk) != 0 || !lk.found || lk.isRoot)
        return -1;
    if (lk.entry.Attributes & FAT_ATTR_DIRECTORY)
        return -1;

    fat_delete_preceding_lfn(lk.parentDir, lk.entryOffset);
    FAT_DirectoryEntry dead = lk.entry;
    dead.Name[0] = (uint8_t)FAT_NAME_DELETED;
    if (fat_write_dir_entry(lk.parentDir, lk.entryOffset, &dead) != 0)
        return -1;
    fat_free_chain(fat_entry_first_cluster(&lk.entry));
    return 0;
}

int fat_rename(const char* oldPath, const char* newPath)
{
    FatLookup oldLk;
    if (fat_lookup(oldPath, &oldLk) != 0 || !oldLk.found || oldLk.isRoot)
        return -1;

    // Reject moving a directory into itself/descendant (would cycle the tree).
    if (oldLk.entry.Attributes & FAT_ATTR_DIRECTORY)
    {
        size_t olen = fat_strlen(oldPath);
        while (olen > 1 && oldPath[olen - 1] == '/')
            olen--;
        int inside = 1;
        for (size_t i = 0; i < olen; i++)
        {
            if (oldPath[i] != newPath[i]) { inside = 0; break; }
        }
        if (inside && newPath[olen] == '/')
            return -1;
    }

    FatDirRef newParent;
    uint32_t slot = 0;
    char shortName[12];
    FatLookup existing;
    int r = fat_prepare_create(newPath, &newParent, &slot, shortName, &existing);
    if (r != 0)
        return -1; // error, or destination exists

    FAT_DirectoryEntry moved = oldLk.entry;
    fat_memcpy(moved.Name, shortName, 11);
    if (fat_write_dir_entry(newParent, slot, &moved) != 0)
        return -1;

    fat_delete_preceding_lfn(oldLk.parentDir, oldLk.entryOffset);
    FAT_DirectoryEntry dead = oldLk.entry;
    dead.Name[0] = (uint8_t)FAT_NAME_DELETED;
    if (fat_write_dir_entry(oldLk.parentDir, oldLk.entryOffset, &dead) != 0)
    {
        // Best effort: mark the new copy deleted again.
        FAT_DirectoryEntry gone = moved;
        gone.Name[0] = (uint8_t)FAT_NAME_DELETED;
        fat_write_dir_entry(newParent, slot, &gone);
        return -1;
    }

    // Moved directory: repoint its ".." entry at the new parent.
    if (moved.Attributes & FAT_ATTR_DIRECTORY)
    {
        FatDirRef dirRef;
        dirRef.firstCluster = fat_entry_first_cluster(&moved);
        dirRef.isFat16Root = 0;
        uint8_t* buf = 0;
        uint32_t size = 0;
        if (dirRef.firstCluster >= 2 && fat_load_dir(dirRef, &buf, &size) == 0)
        {
            for (uint32_t off = 0; off + sizeof(FAT_DirectoryEntry) <= size; off += sizeof(FAT_DirectoryEntry))
            {
                FAT_DirectoryEntry* e = (FAT_DirectoryEntry*)(buf + off);
                if (e->Name[0] == FAT_NAME_END)
                    break;
                if (e->Name[0] == '.' && e->Name[1] == '.' && e->Name[2] == ' ')
                {
                    FAT_DirectoryEntry up = *e;
                    fat_entry_set_first_cluster(&up, newParent.isFat16Root ? 0 : newParent.firstCluster);
                    fat_write_dir_entry(dirRef, off, &up);
                    break;
                }
            }
            kfree(buf);
        }
    }
    return 0;
}

int fat_truncate(const char* path, uint32_t newSize)
{
    FatLookup lk;
    if (fat_lookup(path, &lk) != 0 || !lk.found || lk.isRoot)
        return -1;
    if (lk.entry.Attributes & (FAT_ATTR_DIRECTORY | FAT_ATTR_READ_ONLY))
        return -1;

    uint32_t fc = fat_entry_first_cluster(&lk.entry);
    if (newSize > lk.entry.Size)
    {
        uint32_t oldSize = lk.entry.Size;
        uint32_t needed = (newSize + fat_cluster_bytes() - 1) / fat_cluster_bytes();
        if (fat_ensure_clusters(&fc, needed) != 0)
            return -1;
        // Zero any gap between the old size and the new size. If a sector
        // read/write fails, roll the chain back so it stays consistent with
        // the (still unchanged) directory entry instead of leaking orphans.
        uint32_t clusterBytes = fat_cluster_bytes();
        for (uint32_t pos = oldSize; pos < newSize;)
        {
            uint32_t cluster = fat_cluster_at(fc, pos / clusterBytes);
            if (cluster == 0)
            {
                fat_truncate_chain(&fc, oldSize);
                return -1;
            }
            uint32_t lba = fat_cluster_to_lba(cluster) + (pos % clusterBytes) / FAT_SECTOR_SIZE;
            uint32_t off = pos % FAT_SECTOR_SIZE;
            uint32_t chunk = FAT_SECTOR_SIZE - off;
            if (chunk > newSize - pos)
                chunk = newSize - pos;
            uint8_t sector[FAT_SECTOR_SIZE];
            if (!fat_read_sectors(lba, 1, sector))
            {
                fat_truncate_chain(&fc, oldSize);
                return -1;
            }
            fat_memset(sector + off, 0, chunk);
            if (!fat_write_sectors(lba, 1, sector))
            {
                fat_truncate_chain(&fc, oldSize);
                return -1;
            }
            pos += chunk;
        }
    }
    else
    {
        if (fat_truncate_chain(&fc, newSize) != 0)
            return -1;
    }

    lk.entry.Size = newSize;
    fat_entry_set_first_cluster(&lk.entry, fc);
    return fat_write_dir_entry(lk.parentDir, lk.entryOffset, &lk.entry);
}

// Persist an open writable file's size/first-cluster to its directory entry.
static void fat_flush_entry(FAT_FileData* fd)
{
    if (fd->Path[0] == '\0')
        return;
    FatLookup lk;
    if (fat_lookup(fd->Path, &lk) != 0 || !lk.found || lk.isRoot)
        return;
    if (lk.entry.Attributes & FAT_ATTR_DIRECTORY)
        return;
    lk.entry.Size = fd->Public.Size;
    fat_entry_set_first_cluster(&lk.entry, fd->FirstCluster);
    fat_write_dir_entry(lk.parentDir, lk.entryOffset, &lk.entry);
}

// ---------------------------------------------------------------------------
// Open / close
// ---------------------------------------------------------------------------

static int fat_alloc_handle(void)
{
    for (int i = 1; i < FAT_MAX_FILES; i++)
    {
        if (!g_FatDriver->OpenedFiles[i].Opened)
            return i;
    }
    return -1;
}

FAT_File* fat_open_ex(const char* path, int flags)
{
    if (g_FatDriver == NULL || path == NULL)
        return NULL;

    FatLookup lk;
    if (fat_lookup(path, &lk) != 0)
        return NULL;

    if (!lk.found)
    {
        if (!(flags & FAT_O_CREAT))
            return NULL;
        if (fat_create(path, 0) != 0)
            return NULL;
        if (fat_lookup(path, &lk) != 0 || !lk.found)
            return NULL;
    }

    int wantWrite = (flags & FAT_O_WRONLY) || (flags & FAT_O_RDWR);
    int isDir = (lk.entry.Attributes & FAT_ATTR_DIRECTORY) != 0;

    // Minimal file permission: a file carrying FAT's read-only attribute
    // cannot be opened for writing, truncating or appending.
    if (wantWrite && (lk.entry.Attributes & FAT_ATTR_READ_ONLY))
        return NULL;

    if (lk.isRoot)
    {
        if (wantWrite || (flags & (FAT_O_TRUNC | FAT_O_CREAT | FAT_O_APPEND)))
            return NULL;
        FAT_FileData* root = &g_FatDriver->OpenedFiles[0];
        if (root->RefCount == 0)
        {
            root->Public.Position = 0;
            root->CurrentCluster = root->FirstCluster;
            root->CurrentSectorInCluster = 0;
            uint32_t rootLba = (g_FatDriver->FatType == 32)
                                   ? fat_cluster_to_lba(root->CurrentCluster)
                                   : g_FatDriver->RootDirLba;
            if (!fat_read_sectors(rootLba, 1, root->Buffer))
                return NULL;
            root->BufferedLba = rootLba;
        }
        root->RefCount++;
        return &root->Public;
    }

    if (isDir && (wantWrite || (flags & (FAT_O_TRUNC | FAT_O_APPEND))))
        return NULL;

    int handle = fat_alloc_handle();
    if (handle < 0)
    {
        log_warn(MODULE, "FAT: out of file handles");
        return NULL;
    }

    FAT_FileData* fd = &g_FatDriver->OpenedFiles[handle];
    fat_memset(fd, 0, sizeof(*fd));
    fd->Public.Handle = handle;
    fd->Public.IsDirectory = isDir ? true : false;
    fd->Public.Position = 0;
    fd->Public.Size = isDir ? 0 : lk.entry.Size;
    fd->FirstCluster = fat_entry_first_cluster(&lk.entry);
    fd->CurrentCluster = fd->FirstCluster;
    fd->CurrentSectorInCluster = 0;
    fd->BufferedLba = 0xFFFFFFFF;
    fd->Writable = wantWrite ? true : false;
    fd->Append = (flags & FAT_O_APPEND) ? true : false;
    fd->Opened = true;
    fd->RefCount = 1;
    {
        size_t plen = fat_strlen(path);
        if (plen >= FAT_MAX_PATH)
            plen = FAT_MAX_PATH - 1;
        fat_memcpy(fd->Path, path, plen);
        fd->Path[plen] = '\0';
    }

    if ((flags & FAT_O_TRUNC) && wantWrite && !isDir)
    {
        uint32_t fc = fd->FirstCluster;
        fat_free_chain(fc);
        fd->FirstCluster = 0;
        fd->Public.Size = 0;
        fd->Public.Position = 0;
        fd->CurrentCluster = 0;
        fd->CurrentSectorInCluster = 0;
        fd->BufferedLba = 0xFFFFFFFF;
        fat_flush_entry(fd);
    }

    if (fd->Append)
        fd->Public.Position = fd->Public.Size;

    if (fd->FirstCluster >= 2)
    {
        uint32_t lba = fat_cluster_to_lba(fd->FirstCluster);
        if (!fat_read_sectors(lba, 1, fd->Buffer))
        {
            // Release the claimed slot fully so a failed open does not leak
            // a handle or leave stale state for the next fat_alloc_handle().
            fat_memset(fd, 0, sizeof(*fd));
            return NULL;
        }
        fd->BufferedLba = lba;
    }

    return &fd->Public;
}

FAT_File* fat_open(const char* path)
{
    return fat_open_ex(path, FAT_O_RDONLY);
}

void fat_close(FAT_File* file)
{
    if (g_FatDriver == NULL || file == NULL)
        return;

    if (file->Handle == 0)
    {
        FAT_FileData* root = &g_FatDriver->OpenedFiles[0];
        if (root->RefCount > 1)
        {
            root->RefCount--;
            return;
        }
        root->RefCount = 0;
        root->Public.Position = 0;
        root->CurrentCluster = root->FirstCluster;
        root->CurrentSectorInCluster = 0;
        {
            uint32_t rootLba = (g_FatDriver->FatType == 32)
                                   ? fat_cluster_to_lba(root->CurrentCluster)
                                   : g_FatDriver->RootDirLba;
            fat_read_sectors(rootLba, 1, root->Buffer);
            root->BufferedLba = rootLba;
        }
        return;
    }
    else if (file->Handle < FAT_MAX_FILES)
    {
        FAT_FileData* fd = &g_FatDriver->OpenedFiles[file->Handle];
        // Flush metadata on every close of a writable file, not only the
        // last dup: otherwise a path-based open after an intermediate
        // close observes a stale Size/FirstCluster.
        if (fd->Writable && !fd->Public.IsDirectory)
        {
            fat_flush_entry(fd);
            ata_flush();
        }
        if (fd->RefCount > 1)
        {
            fd->RefCount--;
            return;
        }
        fat_memset(fd, 0, sizeof(*fd));
        fd->BufferedLba = 0xFFFFFFFF;
        fd->Opened = false;
    }
}

void fat_retain(FAT_File* file)
{
    if (g_FatDriver == NULL || file == NULL || file->Handle < 0 ||
        file->Handle >= FAT_MAX_FILES)
    {
        return;
    }
    FAT_FileData* fd = &g_FatDriver->OpenedFiles[file->Handle];
    if (file->Handle == 0)
    {
        fd->RefCount++;
        return;
    }
    if (!fd->Opened)
        return;
    fd->RefCount++;
}

// ---------------------------------------------------------------------------
// Positional read/write/seek
// ---------------------------------------------------------------------------

// Resolve fd + byte position to (lba, offsetInSector). Handles the handle-0
// root directory specially. Returns 0 on success.
static int fat_fd_locate(FAT_FileData* fd, uint32_t bytePos,
                         uint32_t* lbaOut, uint32_t* offOut)
{
    if (fd->Public.Handle == 0)
    {
        if (g_FatDriver->FatType == 32)
        {
            uint32_t clusterBytes = fat_cluster_bytes();
            uint32_t cluster = fat_cluster_at(g_FatDriver->RootDirCluster,
                                              bytePos / clusterBytes);
            if (cluster == 0)
                return -1;
            *lbaOut = fat_cluster_to_lba(cluster) + (bytePos % clusterBytes) / FAT_SECTOR_SIZE;
        }
        else
        {
            *lbaOut = g_FatDriver->RootDirLba + bytePos / FAT_SECTOR_SIZE;
        }
        *offOut = bytePos % FAT_SECTOR_SIZE;
        return 0;
    }

    uint32_t clusterBytes = fat_cluster_bytes();
    uint32_t cluster = fat_cluster_at(fd->FirstCluster, bytePos / clusterBytes);
    if (cluster == 0)
        return -1;
    *lbaOut = fat_cluster_to_lba(cluster) + (bytePos % clusterBytes) / FAT_SECTOR_SIZE;
    *offOut = bytePos % FAT_SECTOR_SIZE;
    return 0;
}

static int fat_fd_load_sector(FAT_FileData* fd, uint32_t lba)
{
    if (fd->BufferedLba == lba)
        return 0;
    if (!fat_read_sectors(lba, 1, fd->Buffer))
        return -1;
    fd->BufferedLba = lba;
    return 0;
}

uint32_t fat_read(FAT_File* file, uint32_t byteCount, void* dataOut)
{
    if (g_FatDriver == NULL || file == NULL || dataOut == NULL)
        return 0;
    if (file->Handle < 0 || file->Handle >= FAT_MAX_FILES)
        return 0;

    FAT_FileData* fd = &g_FatDriver->OpenedFiles[file->Handle];
    if (file->Handle != 0 && !fd->Opened)
        return 0;
    uint8_t* out = (uint8_t*)dataOut;
    uint32_t done = 0;

    if (!fd->Public.IsDirectory)
    {
        if (fd->Public.Position >= fd->Public.Size)
            return 0;
        uint32_t remaining = fd->Public.Size - fd->Public.Position;
        if (byteCount > remaining)
            byteCount = remaining;
    }

    while (done < byteCount)
    {
        uint32_t lba, off;
        if (fat_fd_locate(fd, fd->Public.Position, &lba, &off) != 0)
            break;
        if (fat_fd_load_sector(fd, lba) != 0)
            break;
        uint32_t take = FAT_SECTOR_SIZE - off;
        if (take > byteCount - done)
            take = byteCount - done;
        fat_memcpy(out + done, fd->Buffer + off, take);
        done += take;
        fd->Public.Position += take;
    }

    return done;
}

uint32_t fat_write(FAT_File* file, uint32_t byteCount, const void* dataIn)
{
    if (g_FatDriver == NULL || file == NULL || dataIn == NULL)
        return 0;
    if (file->Handle <= 0 || file->Handle >= FAT_MAX_FILES)
        return 0;

    FAT_FileData* fd = &g_FatDriver->OpenedFiles[file->Handle];
    if (!fd->Opened || !fd->Writable || fd->Public.IsDirectory)
        return 0;

    if (fd->Append)
        fd->Public.Position = fd->Public.Size;

    // Zero-fill any gap between EOF and the write position.
    if (fd->Public.Position > fd->Public.Size)
    {
        uint8_t zeros[64];
        fat_memset(zeros, 0, sizeof(zeros));
        uint32_t gap = fd->Public.Position - fd->Public.Size;
        uint32_t savedPos = fd->Public.Position;
        fd->Public.Position = fd->Public.Size;
        while (gap > 0)
        {
            uint32_t chunk = gap > sizeof(zeros) ? sizeof(zeros) : gap;
            uint32_t w = fat_write(file, chunk, zeros);
            if (w == 0)
            {
                fd->Public.Position = savedPos;
                return 0;
            }
            gap -= w;
        }
        fd->Public.Position = savedPos;
    }

    if (byteCount > 0xFFFFFFFFu - fd->Public.Position)
        return 0; // end position would wrap 32 bits
    uint32_t oldSize = fd->Public.Size;
    uint32_t endByte = fd->Public.Position + byteCount;
    uint32_t neededClusters = (endByte + fat_cluster_bytes() - 1) / fat_cluster_bytes();
    if (fat_ensure_clusters(&fd->FirstCluster, neededClusters) != 0)
        return 0;

    const uint8_t* in = (const uint8_t*)dataIn;
    uint32_t done = 0;

    while (done < byteCount)
    {
        uint32_t lba, off;
        if (fat_fd_locate(fd, fd->Public.Position, &lba, &off) != 0)
            break;
        if (fat_fd_load_sector(fd, lba) != 0)
            break;
        uint32_t take = FAT_SECTOR_SIZE - off;
        if (take > byteCount - done)
            take = byteCount - done;
        fat_memcpy(fd->Buffer + off, in + done, take);
        if (!fat_write_sectors(lba, 1, fd->Buffer))
            break;
        fd->BufferedLba = lba;
        done += take;
        fd->Public.Position += take;
    }

    if (done < byteCount)
    {
        // Partial write: release clusters pre-allocated by fat_ensure_clusters
        // beyond what was actually persisted, keeping the chain consistent
        // with the file's pre-existing size.
        uint32_t keep = fd->Public.Position;
        if (keep < oldSize)
            keep = oldSize;
        fat_truncate_chain(&fd->FirstCluster, keep);
    }

    if (fd->Public.Position > fd->Public.Size)
        fd->Public.Size = fd->Public.Position;

    return done;
}

int fat_seek(FAT_File* file, int32_t offset, int whence)
{
    if (g_FatDriver == NULL || file == NULL)
        return -1;
    if (file->Handle < 0 || file->Handle >= FAT_MAX_FILES)
        return -1;

    FAT_FileData* fd = &g_FatDriver->OpenedFiles[file->Handle];
    if (file->Handle != 0 && !fd->Opened)
        return -1;
    int64_t base;
    if (whence == 0)
        base = 0;
    else if (whence == 1)
        base = (int64_t)fd->Public.Position;
    else if (whence == 2)
        base = (int64_t)fd->Public.Size;
    else
        return -1;

    int64_t np = base + (int64_t)offset;
    if (np < 0 || np > 0xFFFFFFFFLL)
        return -1;
    fd->Public.Position = (uint32_t)np;
    return (int)fd->Public.Position;
}

int fat_truncate_file(FAT_File* file, uint32_t newSize)
{
    if (g_FatDriver == NULL || file == NULL)
        return -1;
    if (file->Handle <= 0 || file->Handle >= FAT_MAX_FILES)
        return -1;

    FAT_FileData* fd = &g_FatDriver->OpenedFiles[file->Handle];
    if (!fd->Opened || !fd->Writable || fd->Public.IsDirectory)
        return -1;

    if (newSize > fd->Public.Size)
    {
        uint32_t savedPos = fd->Public.Position;
        fd->Public.Position = fd->Public.Size;
        uint32_t remaining = newSize - fd->Public.Size;
        uint8_t zeros[64];
        fat_memset(zeros, 0, sizeof(zeros));
        while (remaining > 0)
        {
            uint32_t chunk = remaining > sizeof(zeros) ? sizeof(zeros) : remaining;
            if (fat_write(file, chunk, zeros) != chunk)
            {
                fd->Public.Position = savedPos;
                return -1;
            }
            remaining -= chunk;
        }
        fd->Public.Position = savedPos;
        fd->Public.Size = newSize;
        fat_flush_entry(fd);
        return 0;
    }

    if (fat_truncate_chain(&fd->FirstCluster, newSize) != 0)
        return -1;
    fd->Public.Size = newSize;
    if (fd->Public.Position > newSize)
        fd->Public.Position = newSize;
    fat_flush_entry(fd);
    return 0;
}

// ---------------------------------------------------------------------------
// Directory enumeration
// ---------------------------------------------------------------------------

static int fat_scan_dir_buffer(const uint8_t* buf, uint32_t size, uint32_t index,
                               char* nameOut, size_t nameOutSize,
                               uint32_t* sizeOut, int* isDirOut)
{
    uint32_t seen = 0;
    for (uint32_t off = 0; off + sizeof(FAT_DirectoryEntry) <= size; off += sizeof(FAT_DirectoryEntry))
    {
        const FAT_DirectoryEntry* e = (const FAT_DirectoryEntry*)(buf + off);
        if (e->Name[0] == FAT_NAME_END)
            break;
        if ((uint8_t)e->Name[0] == FAT_NAME_DELETED)
            continue;
        if (e->Attributes == FAT_ATTR_LFN)
            continue;
        if (e->Attributes & FAT_ATTR_VOLUME_ID)
            continue;
        if (e->Name[0] == '.' && (e->Name[1] == ' ' || (e->Name[1] == '.' && e->Name[2] == ' ')))
            continue;

        if (seen == index)
        {
            if (nameOut && nameOutSize > 0)
                fat_format_short_name(e->Name, nameOut, nameOutSize);
            if (sizeOut)
                *sizeOut = e->Size;
            if (isDirOut)
                *isDirOut = (e->Attributes & FAT_ATTR_DIRECTORY) ? 1 : 0;
            return 1;
        }
        seen++;
    }
    return 0;
}

int fat_readdir(const char* path, uint32_t index, char* nameOut, size_t nameOutSize,
                uint32_t* sizeOut, int* isDirOut)
{
    if (g_FatDriver == NULL || path == NULL)
        return -1;

    FatLookup lk;
    if (fat_lookup(path, &lk) != 0 || !lk.found)
        return -1;
    if (!(lk.entry.Attributes & FAT_ATTR_DIRECTORY))
        return -1;

    FatDirRef dir;
    if (lk.isRoot)
    {
        dir = fat_root_ref();
    }
    else
    {
        dir.firstCluster = fat_entry_first_cluster(&lk.entry);
        dir.isFat16Root = 0;
        if (dir.firstCluster < 2)
            dir = fat_root_ref();
    }

    uint8_t* buf = 0;
    uint32_t size = 0;
    if (fat_load_dir(dir, &buf, &size) != 0)
        return -1;
    int r = fat_scan_dir_buffer(buf, size, index, nameOut, nameOutSize, sizeOut, isDirOut);
    kfree(buf);
    return r;
}

int fat_readdir_fd(FAT_File* dirFile, char* nameOut, size_t nameOutSize,
                   uint32_t* sizeOut, int* isDirOut)
{
    if (g_FatDriver == NULL || dirFile == NULL || !dirFile->IsDirectory)
        return -1;

    FAT_FileData* fd = &g_FatDriver->OpenedFiles[dirFile->Handle];

    FatDirRef dir;
    if (dirFile->Handle == 0)
    {
        dir = fat_root_ref();
    }
    else
    {
        dir.firstCluster = fd->FirstCluster;
        dir.isFat16Root = 0;
    }

    uint8_t* buf = 0;
    uint32_t size = 0;
    if (fat_load_dir(dir, &buf, &size) != 0)
        return -1;

    // Position is a byte offset into the directory stream; recover the entry
    // index by counting visible entries before it, then scan from there.
    uint32_t index = 0;
    uint32_t pos = fd->Public.Position;
    for (uint32_t off = 0; off + sizeof(FAT_DirectoryEntry) <= size && off < pos; off += sizeof(FAT_DirectoryEntry))
    {
        const FAT_DirectoryEntry* e = (const FAT_DirectoryEntry*)(buf + off);
        if (e->Name[0] == FAT_NAME_END)
            break;
        if ((uint8_t)e->Name[0] == FAT_NAME_DELETED)
            continue;
        if (e->Attributes == FAT_ATTR_LFN || (e->Attributes & FAT_ATTR_VOLUME_ID))
            continue;
        if (e->Name[0] == '.' && (e->Name[1] == ' ' || (e->Name[1] == '.' && e->Name[2] == ' ')))
            continue;
        index++;
    }

    int r = fat_scan_dir_buffer(buf, size, index, nameOut, nameOutSize, sizeOut, isDirOut);
    if (r == 1)
    {
        // Advance past the entry just returned.
        uint32_t seen = 0;
        for (uint32_t off = 0; off + sizeof(FAT_DirectoryEntry) <= size; off += sizeof(FAT_DirectoryEntry))
        {
            const FAT_DirectoryEntry* e = (const FAT_DirectoryEntry*)(buf + off);
            if (e->Name[0] == FAT_NAME_END)
                break;
            if ((uint8_t)e->Name[0] == FAT_NAME_DELETED)
                continue;
            if (e->Attributes == FAT_ATTR_LFN || (e->Attributes & FAT_ATTR_VOLUME_ID))
                continue;
            if (e->Name[0] == '.' && (e->Name[1] == ' ' || (e->Name[1] == '.' && e->Name[2] == ' ')))
                continue;
            if (seen == index)
            {
                fd->Public.Position = off + sizeof(FAT_DirectoryEntry);
                break;
            }
            seen++;
        }
    }
    kfree(buf);
    return r;
}
