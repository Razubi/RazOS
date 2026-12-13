#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include <drivers/ata.h>

// FAT filesystem driver for the kernel. Ported from the bootloader's fat.c but
// adapted to use the kernel's ATA driver and kmalloc for memory. Supports
// FAT12, FAT16 and FAT32.

#define FAT_SECTOR_SIZE     512
#define FAT_CACHE_SIZE      5    // sectors cached at once (legacy; see fat.c)
#define FAT_MAX_FILES       8    // max simultaneously open files
#define FAT_MAX_PATH        128

// Open flags (shared with VFS/syscall layer; values mirror the syscall ABI).
#define FAT_O_RDONLY        0x0000
#define FAT_O_WRONLY        0x0001
#define FAT_O_RDWR          0x0002
#define FAT_O_CREAT         0x0040
#define FAT_O_TRUNC         0x0200
#define FAT_O_APPEND        0x0400

typedef struct
{
    int  Handle;
    bool IsDirectory;
    uint32_t Position;
    uint32_t Size;
} FAT_File;

typedef struct
{
    uint8_t Buffer[FAT_SECTOR_SIZE];
    FAT_File Public;
    bool Opened;
    int RefCount;            // VFS dup/inherit keeps the handle alive
    uint32_t FirstCluster;
    uint32_t CurrentCluster;   // legacy sequential cursor (kept for root dir)
    uint32_t CurrentSectorInCluster;
    uint32_t BufferedLba;      // absolute LBA currently in Buffer, or 0xFFFFFFFF
    bool Writable;
    bool Append;
    char Path[FAT_MAX_PATH];   // absolute path, for entry updates on close
} FAT_FileData;

typedef struct
{
    uint32_t SectorCount;       // total sectors in the volume
    uint32_t FatType;           // 12, 16 or 32
    uint32_t ReservedSectors;
    uint32_t SectorPerFat;
    uint32_t DataSectionLba;
    uint32_t RootDirCluster;    // FAT32: cluster number of root dir
    uint32_t SectorsPerCluster;
    uint32_t FatStartLba;       // absolute LBA of FAT #1
    uint32_t FatCount;
    uint32_t RootDirLba;        // FAT12/16: absolute LBA of root directory
    uint32_t RootDirSize;       // FAT12/16: root directory size in bytes
    uint32_t ClusterCount;      // number of data clusters
    uint8_t* FatCache;          // FAT_CACHE_SIZE * FAT_SECTOR_SIZE bytes
    uint32_t FatCachePosition;
    FAT_FileData OpenedFiles[FAT_MAX_FILES];
} FAT_Driver;

// Initialize the FAT filesystem on the boot drive. Reads the boot sector,
// detects the FAT type, and opens the root directory. Returns true on success.
bool fat_initialize(void);

// Open a file at `path` (e.g. "/bin/hello.elf"). Returns a FAT_File* or NULL.
FAT_File* fat_open(const char* path);

// Open with flags (FAT_O_*). Existing-file semantics: O_CREAT creates/truncates
// per flags, O_TRUNC empties an existing file, O_APPEND seeks to EOF on each
// write. Returns NULL on failure.
FAT_File* fat_open_ex(const char* path, int flags);

// Read up to `byteCount` bytes from `file` into `dataOut`. Returns bytes read.
uint32_t fat_read(FAT_File* file, uint32_t byteCount, void* dataOut);

// Write up to `byteCount` bytes to `file` (must be opened writable). Extends
// and zero-fills as needed. Returns bytes written.
uint32_t fat_write(FAT_File* file, uint32_t byteCount, const void* dataIn);

// Seek: whence 0=SET, 1=CUR, 2=END. Returns new position or -1 on error.
int fat_seek(FAT_File* file, int32_t offset, int whence);

// Truncate/extend an open writable file to `newSize` bytes. 0 on success.
int fat_truncate_file(FAT_File* file, uint32_t newSize);

// Close a file opened with fat_open(). Writable files flush size/first-cluster
// back to their directory entry here.
void fat_close(FAT_File* file);

// Increment the handle refcount (VFS dup/inherit). Handle 0 (root) is a no-op.
void fat_retain(FAT_File* file);

// --- Path-based metadata/mutation (absolute paths; VFS resolves CWD) ---

typedef struct
{
    uint32_t size;
    int isDir;
    uint32_t firstCluster;
    uint32_t mode;      // file type + permissions (e.g. 0100644, 0040755)
    uint32_t mtime;     // seconds since 1970-01-01 (from FAT date/time)
} FAT_Stat;

int fat_stat(const char* path, FAT_Stat* out);          // 0 ok, -1 err
int fat_create(const char* path, int truncateIfExists); // 0 ok, -1 err
int fat_mkdir(const char* path);                        // 0 ok, -1 err
int fat_rmdir(const char* path);                        // 0 ok, -1 err (must be empty)
int fat_unlink(const char* path);                       // 0 ok, -1 err
int fat_rename(const char* oldPath, const char* newPath); // 0 ok, -1 err
int fat_truncate(const char* path, uint32_t newSize);   // 0 ok, -1 err

// Read directory entry at `index` (0-based, skipping . and .. and volume labels).
// Returns 1 if an entry was written, 0 if end of directory, -1 on error.
int fat_readdir(const char* path, uint32_t index, char* nameOut, size_t nameOutSize,
                uint32_t* sizeOut, int* isDirOut);

// Same, for an already-open directory handle (opendir/readdir style). The
// handle's Position is used as the scan cursor and advanced; seek to 0 to
// restart. Returns 1 entry, 0 end, -1 error.
int fat_readdir_fd(FAT_File* dir, char* nameOut, size_t nameOutSize,
                   uint32_t* sizeOut, int* isDirOut);

// Return the filesystem's bytes-per-sector (always 512 for our images).
static inline uint32_t fat_sector_size(void) { return FAT_SECTOR_SIZE; }

// Access the driver for debugging / other modules. The definition lives in
// fat.c; use the accessor rather than declaring the variable here (the old
// `extern FAT_Driver* g_Fat;` declaration referred to a symbol that never
// existed).
FAT_Driver* fat_driver(void);
