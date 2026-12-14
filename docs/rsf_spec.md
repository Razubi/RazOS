# Razberry Sized Filesystem (RSF) - Architecture & Specification

## 1. Overview & Core Philosophy

**Razberry Sized Filesystem (RSF)** is a custom, lightweight, high-efficiency disk filesystem designed specifically for RazOS. 

### Key Objectives
1. **Ultra-Low Overhead & Footprint:** Designed for constrained hardware where every cycle and every sector counts.
2. **Deterministic, Lightning-Fast Boot:** Zero-search-depth boot paths.
3. **Contiguous Performance:** Native preference for contiguous block allocation to maximize DMA performance.
4. **100% In-House:** Zero legacy compatibility requirements (no FAT/NTFS/EXT baggage).

---

## 2. Deep Dive: Comparative Analysis & Design Rationale

### 2.1 The "FAT" Problem
Traditional FAT systems are a disaster for performance and reliability:
- **Linked-List Latency:** The FAT table is a giant, scattered linked list. To read a file, you must jump through the FAT table repeatedly, causing massive cache misses and slow disk seek times.
- **Fragmentation:** FAT loves to fragment files, forcing the drive head to jump all over the disk.
- **Directory Search:** Linear directory scanning is $O(n)$, where $n$ is the number of files.

### 2.2 The "EXT" Complexity
EXT4/Modern filesystems are too complex for a hobby OS:
- **Complexity:** Journaling, delayed allocation, multi-level directory hashing, and extensive ACL/extended attribute logic require thousands of lines of kernel code, increasing the attack surface and bug probability.
- **Bootloader Nightmare:** Booting from modern ext4 requires a massive, complex bootloader capable of understanding complex extent trees.

### 2.3 RSF: The "Middle Ground" Design
RSF uses **Extent-based addressing** (like modern filesystems) but pairs it with **Inline-data** (like specialized embedded filesystems) and a **Boot-Header** (unique to our needs).

---

## 3. Subsystem Detail

### 3.1 Allocation Strategy (The Block Bitmap)
Instead of a linked list, RSF uses a **Bit-Vector Bitmap**.
- One bit per block.
- 0 = Free, 1 = Used.
- **Performance Benefit:** Allocating a file becomes a simple bit-scan operation. Contiguous allocation (the holy grail of performance) can be performed by scanning for runs of `0`s in the bitmap.

### 3.2 Inode Management & The Inode Pool
RSF treats Inodes as a pool of fixed-size records.
- To reduce disk I/O, the **Inode Pool** is kept geographically separate from Data Blocks but close to the superblock to improve cache locality when searching for files.
- **Small-File Efficiency:** 
    - Inode Size: 128 bytes.
    - If `RSF_FLAG_INLINE` is set, the `Payload` union holds the data. No blocks are wasted. This is perfect for `/etc/`, `/dev/`, or small config scripts.

### 3.3 Cache-Friendly Directory Trees
While we support linear directory entries, the design allows for an optional "Index-Block" on larger directories:
- **Linear:** Fast for < 32 files.
- **Index-Block:** A B-Tree like structure (depth of 1 or 2) for thousands of files, allowing near $O(1)$ lookups.

---

## 4. On-Disk Layout & Structures

An RSF volume is partitioned into 4 primary regions:

```
+------------------+------------------+------------------+-----------------------------------+
| Sector 0         | Sector 1..N      | Sector N+1..M    | Sector M+1..End                   |
| MBR / Boot Sector| RSF Superblock   | Allocation Maps  | Unified Block Pool                |
| (512 bytes)      | & Fast-Path Index| (Bitmaps/Trees)  | (Inodes, Directories, Data, Elfs) |
+------------------+------------------+------------------+-----------------------------------+
```

### 4.1 Superblock (Revised & Hardened)

```c
#include <stdint.h>

#define RSF_MAGIC 0x52534631 // "RSF1" in ASCII

typedef struct __attribute__((packed)) {
    uint32_t Magic;              // 0x52534631 ("RSF1")
    uint16_t Version;
    uint32_t BlockSize;          // Typically 512, 1024, or 4096
    uint64_t TotalBlocks;
    
    // Metadata Locations
    uint64_t InodeTableStart;    // Starting block of Inode pool
    uint64_t InodeCount;         // Total Inodes available
    uint64_t BitmapStartBlock;
    
    // Fast-Path Boot Index (The "Rocket" feature)
    struct {
        uint64_t KernelLBA;
        uint32_t KernelBlocks;
        uint64_t InitUserLBA;
        uint32_t InitUserBlocks;
    } FastPath;

    uint32_t Checksum;           // CRC32 of superblock for corruption detection
} RSF_Superblock;
```

### 4.2 RSF Inode Structure (128 Bytes per Inode)

```c
#define RSF_INODE_TYPE_FILE 1
#define RSF_INODE_TYPE_DIR  2
#define RSF_INODE_TYPE_SYMLINK 3

#define RSF_FLAG_INLINE   (1 << 0) // File data stored directly in Extents/Data field
#define RSF_FLAG_CONTIG   (1 << 1) // File is 100% contiguous on disk (fast sequential DMA)

typedef struct __attribute__((packed)) {
    uint32_t ExtentStartBlock; 
    uint32_t BlockCount;       
} RSF_Extent;

typedef struct __attribute__((packed)) {
    uint32_t InodeID;          
    uint16_t Type;             
    uint16_t Flags;            
    uint64_t SizeBytes;        
    uint32_t CreationTime;     
    uint32_t ModificationTime;
    uint32_t DirectExtentCount;
    
    union {
        RSF_Extent Extents[4]; 
        uint8_t InlineData[104];
        struct {
            RSF_Extent Direct[3];
            uint32_t IndirectBlockID;
        } IndirectMap;
    } Payload;
} RSF_Inode;
```

---

## 5. Subsystem Detail: The "Rocket" Path (Fast-Path)
The Fast-Path mechanism goes beyond just the Superblock. It is a fundamental shift in how RazOS interacts with storage:

- **Contiguous Kernel Loading:** The `FastPath` fields in the superblock are strictly enforced for the `kernel.bin` binary. The `mkfs` utility *must* allocate the kernel contiguously. This allows the bootloader to perform a single, uninterrupted read, which is crucial for RazOS's goal of minimizing boot time.
- **Pre-computed VFS Tables:** In the future, the `FastPath` section can be extended to include an offset for a "Pre-computed VFS Cache" that holds the Inode entries for the most commonly accessed system binaries, allowing the shell to spin up without even looking at the directory tree.

---

## 6. Subsystem Detail: The Block Pool & Extent Trees
RSF moves away from fixed-size clusters:

- **Dynamic Extent Sizing:** While we define `RSF_Extent` with a 32-bit `BlockCount`, the logic allows for extents that represent *multiple* disk blocks. This is particularly efficient for large files where 4 extents can cover several megabytes of data, reducing the footprint of the Inode structure.
- **Sparse Allocation:** RSF supports sparse files, where an `ExtentStartBlock` of 0 indicates that no storage is allocated for that range, allowing RazOS to handle virtualized or partially written files efficiently.

---

## 7. Failure & Recovery
- **Double-Buffered Superblock:** To prevent corruption during a power failure, RSF implements two Superblocks (Primary and Backup). The bootloader checks both; if the primary checksum fails, it silently falls back to the backup.
- **Write-Barrier Consistency:** We mandate a specific write sequence for kernel drivers:
    1. Allocate Data Blocks (Bitmap set).
    2. Write Data.
    3. Update Inode (Extent pointer).
    4. Commit Inode.
    This ensures that even if the system crashes mid-write, the data is either fully committed or the block simply remains marked as "Used" (leaked, but not corrupt).

---

## 8. Implementation Roadmap

### Phase 1: The "mkfs" Tool (Host)
- Create a CLI tool: `mkfs_rsf <image> <size>`.
- Logic: Create binary file of `size`, write `RSF1` magic, initialize bitmap with zeroes, and carve out space for the root directory Inode.

### Phase 2: Kernel Mount Logic
- Add `rsf_mount()`: Reads Superblock, verifies Magic, validates BlockSize, and maps the Bitmap into kernel memory (for speed).

### Phase 3: VFS Shim
- Map VFS ops to RSF internal logic.

### Phase 4: Benchmarking & Optimization
- Use the kernel serial driver to print `rsf_read` latency in CPU cycles.
- Optimize the bitmap scan (using `__builtin_ctz` for trailing zeros in the bitmap words).

---

## 9. Detailed Implementation Design

### 9.1 Host Tool: `tools/mkfs_rsf.c`
The host formatter needs to perform the following steps:

1. **Argument Parsing:** Accept input image path, size (in blocks), and optional volume label.
2. **Image Creation:** 
   - If image doesn't exist, create a binary file of `TotalBlocks * BlockSize` bytes, zero-filled.
   - If image exists, verify it's not larger than expected.
3. **Superblock Construction:**
   - Set `Magic = 0x52534631`.
   - Set `Version = 1`.
   - Set `BlockSize` (default 512).
   - Calculate `TotalBlocks` from user input.
   - Initialize `InodeTableStart = 2` (after boot sector + superblock).
   - Calculate `InodeCount` based on available space after metadata.
   - Set `BitmapStartBlock = InodeTableStart + InodeBlocks`.
   - Set `FastPath.KernelLBA = 64` (reserved contiguous area for kernel).
   - Set `FastPath.KernelBlocks = 256` (example: 128KB kernel at 512B blocks).
   - Compute and set `Checksum` (CRC32 of superblock bytes excluding checksum itself).
4. **Bitmap Initialization:**
   - Write bitmap to disk starting at `BitmapStartBlock`.
   - Mark blocks 0-3 as used (boot sector, superblock, reserved, root inode).
   - All other bits = 0 (free).
5. **Root Directory Inode:**
   - Allocate first Inode (InodeID 1).
   - Set Type = `RSF_INODE_TYPE_DIR`.
   - Set Flags = 0.
   - Set SizeBytes = 0 (directory starts empty).
   - Allocate 1 extent starting at block 4, with BlockCount enough for initial directory entries.
   - Write Inode to `InodeTableStart` block.
6. **Directory Entry Creation:**
   - Write `.` and `..` entries in the directory block starting at block 4.
   - These entries point back to Inode 1 (itself).
7. **Finalization:**
   - Write all modified sectors to image.
   - Verify checksum.

### 9.2 Kernel: `src/kernel/rsf.c` & `rsf.h`
The kernel RSF driver must implement:

1. **`rsf_mount(struct RSF_Superblock* sb)`**:
   - Validate `Magic` field.
   - Read and verify `Checksum` (CRC32).
   - Map `Bitmap` virtual address (kmalloc the bitmap blocks into kernel virtual memory, identity-mapped since RazOS uses identity-mapped 32MiB).
   - Calculate `InodeTableStart` physical address.
   - Set global state: `g_rsf_superblock`, `g_rsf_bitmap`, `g_rsf_inode_table`.

2. **`rsf_lookup_path(const char* path, struct RSF_Inode** out_inode, uint32_t* out_offset)`**:
   - Resolve path components (split by `/`).
   - Start at Root Inode (InodeID 1).
   - For each component:
     - Read directory entries from the inode's extents.
     - Match name.
     - Follow to next InodeID.
   - Return final Inode and byte offset within that inode's data.

3. **`rsf_read(struct RSF_Inode* inode, uint32_t offset, uint32_t size, void* buffer)`**:
   - Calculate which extents cover the requested byte range.
   - For each extent:
     - Read `BlockCount * BlockSize` sectors from disk at `ExtentStartBlock`.
     - Copy to user buffer at correct offset.
   - Handle `RSF_FLAG_INLINE` case: copy from InlineData within the Inode.
   - Handle Sparse files (ExtentStartBlock == 0 => fill with zeros).

4. **`rsf_write(struct RSF_Inode* inode, uint32_t offset, uint32_t size, const void* data)`**:
   - Scan bitmap for free block(s).
   - Allocate contiguous blocks if `RSF_FLAG_CONTIG` is set, otherwise allocate extents.
   - Write data to allocated blocks.
   - Update inode's Extent records.
   - Update inode `SizeBytes`.
   - Flip bitmap bits to "Used".
   - Write updated inode back to Inode Table.
   - **Critical:** Follow Write-Barrier order: Data -> Inode -> Bitmap.

5. **`rsf_allocate_blocks(uint32_t requested_blocks, uint32_t* out_start_lba, uint32_t* out_block_count)`**:
   - Scan bitmap for `requested_blocks` consecutive zeros.
   - If found, mark those bits as 1.
   - Return starting LBA and actual block count allocated.
   - If contiguous preferred (flag set), scan for longest run of zeros.
   - If fragmented allowed, find any `requested_blocks` zeros.

6. **`rsf_format(void)`** (called during early kernel init):
   - Read Superblock from Sector 1.
   - Validate Magic and Checksum.
   - If valid, enable RSF.
   - If invalid (fresh disk or corrupted), either panic or fallback to FAT (configurable).

### 9.3 Bootloader Integration: `src/bootloader/stage2/`
The Stage 2 bootloader needs specific changes:

1. **Superblock Reading:**
   - After Stage 1 loads Stage 2, Stage 2 reads LBA 1 (Sector 1) into memory.
   - Validate `Magic == 0x52534631`.
   - If valid, read `FastPath` fields.

2. **Kernel Loading via Fast-Path:**
   - Use `FastPath.KernelLBA` and `FastPath.KernelBlocks` to issue a single ATA read command.
   - Load exactly `KernelBlocks` sectors starting at `KernelLBA` into memory at `KERNEL_LOAD_ADDR` (typically 0x100000 or as defined in linker script).
   - Jump to kernel entry point.

3. **Fallback:**
   - If Magic is not `RSF1`, or if FastPath read fails, fallback to legacy FAT16 loading method (preserving backward compatibility).

### 9.4 VFS Integration: `src/kernel/hal/vfs.c`
Integrate RSF into the existing VFS:

1. **Filesystem Type Identification:**
   - Add `FS_RSF` enum value.
   - In `VFS_Mount()`, check superblock magic to determine if volume is RSF or FAT.

2. **Operation Mapping:**
   - `VFS_Op.Open` -> `rsf_open()`
   - `VFS_Op.Read` -> `rsf_read()`
   - `VFS_Op.Write` -> `rsf_write()`
   - `VFS_Op.Lseek` -> `rsf_seek()`
   - `VFS_Op.Mkdir` -> `rsf_mkdir()`
   - `VFS_Op.Unlink` -> `rsf_unlink()`
   - `VFS_Op.Readdir` -> `rsf_readdir()`

3. **Inode Translation:**
   - VFS inodes will map to RSF InodeIDs.
   - When VFS needs metadata (size, timestamps), read from RSF Inode.
   - When VFS needs to read data, call RSF read function with correct offsets.

### 9.5 Memory Considerations
- **Bitmap Caching:** The entire block bitmap should be mapped into kernel virtual memory immediately after mount. Do not read it from disk on every operation.
- **Inode Pool Caching:** Similarly, map the Inode Table into memory. Since Inodes are fixed 128 bytes, we can calculate any Inode's address as `InodeTableStartLBA * BlockSize + (InodeID * 128)`.
- **Extent Buffering:** When reading a file, read extents into a temporary kernel buffer, then copy to user space. Do not map disk blocks directly to user virtual memory (security risk, and RazOS userland doesn't have page tables).

### 9.6 Error Handling Strategy
- **RSF_ERROR_NONE:** Operation successful.
- **RSF_ERROR_BAD_MAGIC:** Superblock magic mismatch (not an RSF volume).
- **RSF_ERROR_CHECKSUM:** Superblock/block checksum failure (corruption).
- **RSF_ERROR_BLOCK_OUT_OF_RANGE:** Requested block LBA exceeds TotalBlocks.
- **RSF_ERROR_INODE_NOT_FOUND:** Path resolution failed.
- **RSF_ERROR_NO_SPACE:** Bitmap has no free blocks.
- **RSF_ERROR_NOT_CONTIGUOUS:** Requested contiguous allocation not possible (fallback to extents).

All RFS functions should return an `int` error code, consistent with other RazOS kernel subsystems.

### 9.7 Testing Strategy
1. **Host-Side:** Use `mkfs_rsf` to create images, then use QEMU to boot RazOS with that image.
2. **Basic Fidelity:** Verify `ls`, `cat`, `mkdir` commands work on RSF partition.
3. **Boot Timing:** Measure time from Stage 2 start to kernel control transfer with RSF vs FAT vs no filesystem.
4. **Stress Tests:** Write/read large files, create many small files, test sparse file handling.
5. **Corruption Tests:** Power-cycle during write, verify filesystem consistency checks pass.

### 9.8 Roadmap & Future Enhancements
- **RSF-2 (Future):** Add sub-second directory indexing using a simple hash table in the superblock.
- **Compression:** Optional `RSF_FLAG_COMPRESSED` extent flag (LZ4 compressed blocks).
- **Encryption:** Per-file encryption flag using Tiny-AES-c integrated into the extent payload.
- **Remote mount:** NFS-like protocol over serial/PCI for embedded targets.

---

## 10. Code Structure Reference

### 10.1 File Layout (Proposed)
```
src/kernel/fs/rsf.h          # Public API declarations
src/kernel/fs/rsf.c          # Main implementation
src/kernel/fs/rsf_format.c   # Formatting tool logic (host only, #ifdef HOST)
tools/mkfs_rsf.c             # Host CLI formatter
docs/rsf_spec.md             # This specification
```

### 10.2 Key Data Types (in rsf.h)
```c
// Return codes
#define RSF_SUCCESS       0
#define RSF_ERROR_NULL    -1
#define RSF_ERROR_MAGIC   -2
#define RSF_ERROR_CHECKSUM -3
#define RSF_ERROR_NOTFOUND -4
#define RSF_ERROR_NOSPACE  -5
#define RSF_ERROR_RANGE    -6

// Inode type flags
#define RSF_TYPE_FILE     0x0001
#define RSF_TYPE_DIR      0x0002
#define RSF_TYPE_LINK     0x0004

// Inode flag bits
#define RSF_FLG_INLINE    0x0001
#define RSF_FLG_CONTIG    0x0002
#define RSF_FLG_SPARSE    0x0004
```

---

## 11. Migration Plan from FAT

If transitioning an existing RazOS installation from FAT to RSF:

1. **Parallel Support Phase:** Keep FAT driver active. RSF mounts as secondary filesystem.
2. **Disk Conversion:** Use `mkfs_rsf` to convert disk image. `mkfs_rsf` should have a `--convert-from-fat` flag that reads FAT directory entries and creates equivalent RSF Inodes/Extents.
3. **Bootloader Dual-Boot:** Stage 2 attempts RSF Fast-Path first; if fails (wrong magic or corrupt), falls back to FAT loading.
4. **Userland Update:** Update `/bin/` contents during next build. RSF supports the same `/bin/*.elf` layout.
5. **FAT Decommission:** Once all users and kernels are verified on RSF, remove FAT driver and Stage 2 FAT loading code.

---

## Appendix A: CRC32 Algorithm Note
RSF uses a standard CRC32 (IEEE 802.3) for checksums. The implementation should use a lookup table approach for speed:

```c
static uint32_t crc32_table[256];

void init_crc32_table(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t crc = i;
        for (int j = 0; j < 8; j++) {
            if (crc & 1)
                crc = (crc >> 1) ^ 0xEDB88320;
            else
                crc >>= 1;
        }
        crc32_table[i] = crc;
    }
}

uint32_t compute_crc32(const uint8_t* data, uint32_t length) {
    uint32_t crc = 0xFFFFFFFF;
    for (uint32_t i = 0; i < length; i++) {
        crc = crc32_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFF;
}
```

---

## Appendix B: Block Size Recommendations
- **512 bytes:** Default, floppy/legacy support, maximum compatibility.
- **1024 bytes:** Balanced choice, reduces metadata overhead by half.
- **2048/4096 bytes:** Large disk optimization, reduces bitmap size but wastes space on small files.

Recommended default for RazOS: **512 bytes** to support floppies and keep kernel code simple (no 4KB alignment assumptions).

---

## 12. Glossary
- **LBA:** Logical Block Address. The zero-based sector address on a disk.
- **Extent:** A contiguous range of blocks `[Start LBA, Block Count]` storing file data.
- **Inline:** File data stored directly within the Inode structure (no extra blocks needed).
- **Bitmap:** A bit-vector tracking which blocks are free (0) or used (1).
- **Sparse File:** A file where allocated extents can be zero-length, implying zero-filled ranges.