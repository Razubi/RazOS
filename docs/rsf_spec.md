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

- **Contiguous Kernel Loading:** The `FastPath` fields in the superblock are strictly enforced for the `kernel.bin` binary. The `mkfs` utility *must* allocate the kernel contiguously. This allows the bootloader to perform a single, uninterrupted read, which is crucial for RazOS’s goal of minimizing boot time.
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
