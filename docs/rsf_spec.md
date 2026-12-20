# Razberry Sized Filesystem (RSF) - Architecture & Specification

Status: **design only** (not implemented). Current RazOS images use FAT.
This document is the normative design; when code disagrees with it, fix one or
the other deliberately.

---

## 1. Overview & Core Philosophy

**Razberry Sized Filesystem (RSF)** is a lightweight, high-efficiency disk
filesystem designed for RazOS.

### Key objectives
1. **Ultra-low overhead & footprint** - every cycle and sector counts.
2. **Deterministic, lightning-fast boot** - no directory search on the boot path.
3. **Contiguous performance** - prefer contiguous allocation to make reads
   sequential and DMA-friendly.
4. **100% in-house** - no legacy FAT/NTFS/EXT baggage; we choose the format.
5. **Security by construction** - a malformed or hostile image may be rejected,
   but it must never corrupt the kernel or panic it.

### Design principles
- **Metadata is trusted only after validation.** Every on-disk field is
  checked against the volume geometry before use.
- **Performance comes from layout, not clever code.** Contiguous extents,
  locality and caching beat micro-optimizations.
- **Simple enough to finish.** No journaling in RSF-1; careful write ordering
  plus a repair tool instead.
- **Measured.** Every optimization claim must have a benchmark (section 8.5).

### Non-goals (RSF-1)
- Multi-user permissions enforcement (fields exist, enforcement is a VFS job).
- Snapshots, copy-on-write, compression, encryption, quotas, journaling.
- Network filesystems.

---

## 2. Design Rationale

### 2.1 The FAT problem
FAT is a scattered linked list: reading a file follows a chain through the FAT
table, causing cache misses and seek jumps. Files fragment easily, directory
lookup is linear, and the boot path has to walk directories to find the kernel.

### 2.2 The ext4 problem
ext4-style filesystems are excellent but huge: journaling, delayed allocation,
extent trees, htree directories, checksums, xattrs and ACLs are a lot of kernel
code and attack surface for a hobby OS. A bootloader that understands ext4 is a
project of its own.

### 2.3 RSF: the middle ground
RSF borrows the proven ideas - **bitmap allocation**, **extents**, **inodes**,
**inline data**, **checksummed metadata** - and pairs them with a
**boot fast-path** that RazOS needs and general-purpose filesystems do not.

### 2.4 Comparison

| Property | FAT32 | ext2 | ext4 | RSF (planned) |
|---|---|---|---|---|
| Allocation | linked list | bitmap + groups | bitmap + extents | bitmap + extents |
| File mapping | cluster chain | direct/indirect blocks | extent tree | 4 extents + indirect |
| Small files | 1 cluster each | block each | inline data (tail) | inline data (64 B) |
| Directory lookup | linear | linear | htree (hash) | linear + optional hash index |
| Metadata checksums | no | no | yes | yes (CRC32C) |
| Journaling | no | no | yes | no (ordered writes + fsck) |
| Boot path | walk FAT + dirs | walk inode tree | extent tree | **O(1) fast-path read** |
| Complexity | low | medium | high | low-medium |

---

## 3. Terminology

| Term | Meaning |
|---|---|
| Block | Allocation unit, `BlockSize` bytes (512..65536, power of two) |
| Sector | 512-byte hardware unit (ATA) |
| LBA | Logical Block Address (sector address on disk) |
| Inode | Metadata record for one file, directory or symlink |
| Extent | Contiguous run of blocks: `{StartBlock, BlockCount}` |
| Inline data | File content stored inside the inode itself |
| Sparse file | File with holes (`StartBlock == 0`) that read as zeros |
| Fast path | Boot-time O(1) lookup of the kernel and initial program |

---

## 4. On-Disk Format

### 4.1 Volume layout

```
+----------------+------------------+------------------+----------------+-------------------+
| Block 0        | Block 1          | Blocks 2..       | ...            | Last block        |
| Boot/MBR       | Primary SB       | Block bitmap     | Inode table    | Backup SB         |
+----------------+------------------+------------------+----------------+-------------------+
                                   \---------------- Data region ----------------/
```

- Block 0 is the MBR/boot sector (managed by the bootloader, not RSF).
- The primary superblock lives in block 1.
- The bitmap and inode table are metadata; they are never part of the data
  region.
- The backup superblock is the **last block of the volume**, deliberately far
  from the primary so a single bad region cannot destroy both.

`DataRegionStart` (stored in the superblock) is the first block usable for file
data, directories and indirect blocks. Everything before it is metadata.

### 4.2 Superblock

One block, little-endian. Both copies carry a generation number; mount uses the
valid copy with the highest generation.

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 4 | `Magic` | `0x52534631` ("RSF1") |
| 4 | 2 | `VersionMajor` | 1 |
| 6 | 2 | `VersionMinor` | 0 |
| 8 | 4 | `BlockSize` | Power of two, 512..65536 |
| 12 | 8 | `TotalBlocks` | Volume size in blocks |
| 20 | 8 | `DataRegionStart` | First data block |
| 28 | 8 | `BitmapStartBlock` | |
| 36 | 8 | `BitmapBlockCount` | |
| 44 | 8 | `InodeTableStart` | |
| 52 | 8 | `InodeCount` | Inodes 0..N-1; 1 is root |
| 60 | 8 | `FreeBlockCount` | Cached; fsck recomputes |
| 68 | 8 | `FreeInodeCount` | Cached |
| 76 | 8 | `Generation` | Incremented on every superblock commit |
| 84 | 8 | `MountCount` | |
| 92 | 4 | `LastMountTime` | Unix seconds from RTC |
| 96 | 4 | `LastWriteTime` | |
| 100 | 4 | `VolumeFlags` | 0 clean, 1 dirty, 2 error (read-only) |
| 104 | 16 | `VolumeUUID` | Random at format time |
| 120 | 4 | `FeatureCompat` | Unknown bits may be ignored on read |
| 124 | 4 | `FeatureIncompat` | Unknown bits **refuse mount** |
| 128 | 4 | `FeatureRoCompat` | Unknown bits mount read-only |
| 132 | 4 | `Checksum` | CRC32C of the block with this field zeroed |
| 136 | 8 | `RootInode` | 1 |
| 144 | 4 | `FastPathVersion` | Bumped whenever the fast-path payload is rewritten |
| 148 | 4 | `Reserved3` | |
| 152 | 8 | `KernelLBA` | **In 512-byte sectors**, not blocks |
| 160 | 4 | `KernelSectors` | |
| 164 | 4 | `KernelChecksum` | CRC32C of the kernel image bytes |
| 168 | 4 | `KernelEntry` | Entry EIP |
| 172 | 4 | `KernelLoadAddr` | Load address |
| 176 | 8 | `InitUserLBA` | Sectors |
| 184 | 4 | `InitUserSectors` | |
| 188 | 4 | `InitUserChecksum` | |
| 192 | 4 | `InitUserEntry` | |
| 196 | 4 | `InitUserLoadAddr` | |
| 200 | 4 | `BitmapChecksum` | CRC32C of the bitmap bytes |
| 204 | ... | Reserved | Zero-filled; covered by the checksum |

The fast-path fields use **sectors** so the stage-2 bootloader does not need to
understand the filesystem block size.

### 4.3 Block bitmap

- One bit per block: `0` free, `1` used.
- Bitmap is loaded entirely into memory at mount (1 bit/block: 8 KiB for a
  250 MiB volume at 4 KiB blocks; 8 MiB for 250 GiB).
- Blocks `0..DataRegionStart-1` and the backup-superblock block are always
  marked used.
- The bitmap's CRC32C is stored in the superblock (`BitmapChecksum`). fsck
  rebuilds the bitmap from the inode table if it is corrupt.

### 4.4 Inode

128 bytes fixed size. Inodes are numbered from 0 (`RSF_NIL_INODE`, invalid) with
inode 1 as root.

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | `InodeID` (must match its slot; detects stale pointers) |
| 4 | 2 | `Type` (1 file, 2 dir, 3 symlink, 4 device) |
| 6 | 2 | `Flags` (see below) |
| 8 | 8 | `SizeBytes` |
| 16 | 4 | `LinkCount` |
| 20 | 2 | `Mode` (POSIX permission bits, future enforcement) |
| 22 | 2 | `UID` |
| 24 | 2 | `GID` |
| 26 | 2 | `Reserved0` |
| 28 | 4 | `ModificationTime` |
| 32 | 4 | `CreationTime` |
| 36 | 4 | `AccessTime` |
| 40 | 4 | `Generation` |
| 44 | 2 | `DirectExtentCount` (0..4) |
| 46 | 2 | `Reserved1` |
| 48 | 4 | `IndirectBlock` (0 = none) |
| 52 | 4 | `Checksum` (CRC32C over the 128 bytes with this field zeroed) |
| 56 | 8 | `Reserved2` |
| 64 | 64 | `Payload` union |

`Payload` union:

```c
typedef struct __attribute__((packed)) {
    uint32_t StartBlock;   // 0 = sparse hole
    uint32_t BlockCount;
} RSF_Extent;

typedef union {
    RSF_Extent Extents[4];  // 32 bytes when using direct extents
    uint8_t    InlineData[64];
} RSF_InodePayload;
```

> Note: an earlier draft of this struct was 132 bytes, not 128. The layout above
> is exactly 128 and should be asserted with `_Static_assert(sizeof(RSF_Inode) == 128)`.

Inode flags:

| Bit | Name | Meaning |
|---:|---|---|
| 0 | `RSF_FLAG_INLINE` | Payload holds file data, no data blocks |
| 1 | `RSF_FLAG_CONTIG` | All extents are physically contiguous |
| 2 | `RSF_FLAG_SPARSE` | File contains holes |
| 3 | `RSF_FLAG_INDEXED_DIR` | Directory has an index block |
| 4 | `RSF_FLAG_IMMUTABLE` | Refuse writes/unlink (enforced by VFS) |
| 5 | `RSF_FLAG_DATA_CKSUM` | Reserved: per-data-block checksums (future) |

### 4.5 Extents and indirect blocks

- The first 4 extents live in the inode payload.
- If a file needs more, `IndirectBlock` points to a block:

```c
typedef struct __attribute__((packed)) {
    uint32_t Magic;       // "RSFI" = 0x49465352
    uint32_t Count;       // number of extents
    uint32_t Checksum;    // CRC32C with this field zeroed
    uint32_t Reserved;
    RSF_Extent Extents[]; // (BlockSize - 16) / 8 entries
} RSF_IndirectBlock;
```

- Depth is 1 in RSF-1. If a volume genuinely needs deeper indirection, add a
  feature bit rather than overloading the last extent.
- Extents must be sorted by logical offset and must not overlap.
- `StartBlock == 0` is a hole: `BlockCount` blocks read as zeros.
- A file's logical size is `SizeBytes`; the sum of extent block counts must cover
  it (`sum * BlockSize >= SizeBytes`).

### 4.6 Directory format

A directory is a file whose data is a sequence of records:

```c
typedef struct __attribute__((packed)) {
    uint32_t InodeID;   // 0 = empty slot
    uint16_t RecLen;    // total record length, multiple of 8
    uint8_t  NameLen;   // 0..255, excludes the NUL
    uint8_t  FileType;  // mirror of the inode type (hint, re-check on open)
    char     Name[];    // NameLen bytes, not NUL-terminated on disk
} RSF_DirEntry;
```

Rules:

- `RecLen >= 8 + NameLen`, 8-byte aligned, and never crosses a block boundary
  (records are padded to the end of the block if needed).
- Deleted entries set `InodeID = 0` and may merge with the following record.
- `.` and `..` are real entries; `..` of the root points to the root.
- `NameLen <= RSF_NAME_MAX` (255), no embedded NUL or `/`.
- Names are compared case-sensitively (byte-wise).

#### Optional directory index

For directories with `RSF_FLAG_INDEXED_DIR`, a dedicated index block is stored
as the last extent:

```c
typedef struct __attribute__((packed)) {
    uint32_t Magic;      // "RSFIX" = 0x58494652
    uint32_t Buckets;    // 256
    uint32_t Checksum;
    uint32_t Reserved;
    uint32_t BlockOffset[256]; // hint: byte offset in dir data for hash bucket
} RSF_DirIndex;
```

`hash = fnv1a32(name) % Buckets`. The index is a **hint, not a source of
truth**: lookup checks the hinted block first and falls back to a full linear
scan if it is not there. Collisions cost time, never correctness. The index is
rebuilt when the directory changes or when the hint misses too often.

### 4.7 Limits and constants

| Constant | Value | Reason |
|---|---|---|
| `RSF_BLOCK_MIN` / `MAX` | 512 / 65536 | Power of two only |
| `RSF_INODE_SIZE` | 128 | Fits many inodes per block |
| `RSF_NAME_MAX` | 255 | Matches common VFS limits |
| `RSF_PATH_MAX` | 256 (VFS limit) | Kernel stack-friendly |
| `RSF_MAX_SYMLINK_DEPTH` | 8 | Loop protection |
| `RSF_MAX_PATH_DEPTH` | 64 | DoS protection |
| `RSF_MAX_EXTENT_DEPTH` | 1 | RSF-1 |
| Max file size | 4 extents x 2^32 blocks x BlockSize | Already > 64 TiB at 4 KiB |

---

## 5. Allocation & File Algorithms

### 5.1 Block allocation

1. Keep a **roving pointer** (`last_allocated`) to avoid rescanning from zero.
2. Scan bitmap words with `__builtin_ctz`/`__builtin_clz` for free runs.
3. Prefer the **longest contiguous run** near the roving pointer; for appends,
   try to extend the file's last extent first.
4. Update `FreeBlockCount` in memory; the superblock copy is only a hint.

Contiguity matters more than first-fit: sequential extents give the read path a
single `ata_read(lba, count, buf)` per extent.

### 5.2 Extent operations

| Operation | Algorithm |
|---|---|
| Read | Walk extents covering `[offset, offset+size)`; clamp at extent ends; zero-fill holes; issue multi-block reads |
| Write (append) | If the last extent ends at the new offset and the next blocks are free, extend it in place |
| Write (overwrite) | Split an extent if the range is in the middle; allocate when growing |
| Truncate | Shrink/free extents past the new size; keep `SizeBytes` consistent |
| Free | Clear bitmap bits for every extent; decrement counters |

### 5.3 Inode allocation

Linear scan of the inode bitmap from a roving pointer. Inline small files
(`SizeBytes <= 64`) by default.

### 5.4 Directory operations

- Create: find a free slot (or split a record), write the entry, bump the link
  count of the target inode (for directories, the parent's as well).
- Delete: zero the inode id, merge with the next record if possible, decrement
  link counts, free the inode when it hits zero.
- Lookup: linear scan or index hint (section 4.6).

### 5.5 Sparse files

Writing past the end without data creates a hole: `SizeBytes` grows but no
extent is allocated. Reading a hole returns zeros (the kernel zeroes the
destination buffer).

---

## 6. Fast-Path Boot ("Rocket")

The boot path is the most performance-critical code in the OS. RSF makes it a
single validated read.

### 6.1 Boot sequence

1. Stage 1 (MBR) loads stage 2 by raw sectors.
2. Stage 2 reads the primary superblock at LBA 1 (512-byte sectors, always).
3. It validates: magic, version, block size is sane, superblock CRC32C, and
   that each fast-path range lies inside the volume.
4. It reads `KernelSectors` from `KernelLBA` **in one ATA command** into
   `KernelLoadAddr`.
5. It computes CRC32C over the loaded image and compares with
   `KernelChecksum`. On mismatch: fall back to FAT or fail loudly.
6. It checks `KernelEntry` is inside `[LoadAddr, LoadAddr + image size)`.
7. It jumps to `KernelEntry`.

The initial user program (the embedded GUI) can be preloaded the same way or
read by the kernel through RSF.

### 6.2 Format-time guarantees (`mkfs_rsf`)

- The kernel is stored **contiguously** and as early as possible in the data
  region (after metadata), minimizing seek distance.
- The kernel and init program are aligned to the block size.
- The fast-path fields are written together with the superblock checksum, and
  both superblock copies are updated with a higher generation.
- If the kernel does not fit contiguously, `mkfs_rsf` must fail rather than
  silently break the guarantee.

### 6.3 Why this is fast

- No directory traversal, no FAT chain following: one seek + one sequential read.
- The kernel is small (a few hundred KiB), so the read is dominated by ATA PIO
  transfer speed, not by metadata.
- CRC32C over 256 KiB is sub-millisecond compared to the disk read.
- Adding a checksum costs almost nothing and turns a corrupt image into a clean
  error instead of executing garbage.

### 6.4 Future fast-path ideas

- Pre-computed inode/VFS table for hot binaries (`/bin/shell.elf`).
- LZ4-compressed kernel with decompression in stage 2 (measure before adopting:
  PIO read time may dominate anyway).
- Signed kernel image (Ed25519) once there is a trust anchor - CRC is not a
  security boundary against tampering.

---

## 7. Error Handling & Crash Consistency

### 7.1 Error codes

```c
#define RSF_SUCCESS          0
#define RSF_ERROR_NULL      -1
#define RSF_ERROR_MAGIC     -2
#define RSF_ERROR_CHECKSUM  -3
#define RSF_ERROR_NOTFOUND  -4
#define RSF_ERROR_NOSPACE   -5
#define RSF_ERROR_RANGE     -6
#define RSF_ERROR_CORRUPT   -7
#define RSF_ERROR_IO        -8
#define RSF_ERROR_ROFS      -9
```

Errors from a mounted filesystem set `VolumeFlags = RSF_VOL_ERROR` and force a
read-only remount. A failing operation must never panic the kernel.

### 7.2 Write ordering (no journal)

For metadata-changing operations, the required order is:

1. Allocate blocks in memory and mark bitmap dirty.
2. Write data blocks.
3. **Flush** (ATA `FLUSH CACHE`).
4. Write the inode (or directory block).
5. Flush.
6. Write the bitmap.
7. Flush (or defer to unmount, accepting a repair on crash).

A crash between steps can leave leaked blocks or a block referenced by an inode
but marked free. fsck resolves both:
- bitmap set, nobody references it -> free it (unless a stale inode points to it).
- inode references a free block -> mark it used (never free referenced data).

### 7.3 Dirty state

- Mount sets `VolumeFlags = DIRTY` and bumps `Generation` (write both superblocks).
- Normal unmount clears it.
- Mount on a dirty volume proceeds but schedules a background/forced fsck, or
  mounts read-only until `fsck_rsf -y` runs (configurable).

### 7.4 Orphan inodes

When a file is unlinked while still open, its inode goes on an orphan list (a
reserved inode chain or a superblock field). On the next mount/fsck, orphans are
freed. RSF-1 may instead defer unlinking until the last close, which is simpler;
the orphan list becomes necessary if a process is killed mid-operation.

### 7.5 fsck

`tools/fsck_rsf` performs:

1. **Inode pass**: type/flags valid, extent ranges inside the data region, no
   extent overlaps metadata, no duplicate blocks across inodes, size consistent
   with extents, checksum valid.
2. **Directory pass**: entries point to allocated inodes, `.`/`..` correct, no
   cycles, link counts match references.
3. **Bitmap pass**: recompute from inodes and compare; report leaks and
   double allocations.
4. **Reachability pass**: unreachable inodes -> reconnect to `lost+found` or free.
5. **Superblock pass**: counters, generation, flags.

Modes: `-n` (check only), `-y` (repair), `-p` (preen, safe repairs only).

---

## 8. Performance Design

### 8.1 Caches

| Cache | Content | Policy |
|---|---|---|
| Bitmap | Whole bitmap | Always resident at mount |
| Inode cache | Recently used inodes | LRU, 64+ entries |
| Directory cache | Parsed directory blocks | LRU per directory |
| Data buffer | Block-sized bounce buffer | One per operation |

RazOS has no page cache yet. RSF should be written so a future page cache can
sit under it (block I/O interface, not raw user pointers).

### 8.2 Readahead

Track sequential access per open file. When the next read starts at the end of
the previous one, read the whole remaining extent (bounded by a maximum, e.g.
64 KiB) instead of one block. Extent-based layout makes this trivial and is the
main reason contiguity matters.

### 8.3 Write path

- Extend the last extent in place for appends (the common case).
- Batch bitmap updates in memory; commit at unmount or when reuse pressure
  demands it (with the ordering in 7.2).
- Avoid read-modify-write of data blocks: full-block writes go straight through.

### 8.4 Directory performance

- Linear scan is fine up to ~32 entries.
- Beyond that, build the hash index (section 4.6); rebuild lazily.
- Cache the last looked-up entry (path components repeat during program startup).

### 8.5 Benchmarks (must exist before optimizing)

Harness: host and QEMU, comparing RSF against the FAT baseline.

| Benchmark | Metric | Target |
|---|---|---|
| Boot to kernel entry | ms (instrument stage 2) | >= 2x faster than FAT |
| Boot to shell prompt | ms | No regression |
| Sequential read | MiB/s | >= 90% of raw ATA PIO |
| Sequential write | MiB/s | >= 85% of raw ATA PIO |
| Random 4 KiB read | IOPS | Better than FAT |
| Metadata ops | create/stat/delete per s | >= 5x FAT |
| Directory lookup (1000 files) | us | < 20 us with index |
| fsck 10k files | s | < 2 s |
| Boot image size overhead | KiB | < 64 KiB metadata for a 250 MiB volume |

Numbers are targets to validate, not measured results.

---

## 9. Security Model & Validation

### 9.1 Threat model

| Adversary / failure | Example | Mitigation |
|---|---|---|
| Malicious disk image | User mounts a downloaded image | Full validation of all metadata; bounds checks; no panics |
| Buggy writer | Kernel bug creates overlapping extents | fsck, checksums, assertions in debug builds |
| Power loss | Crash mid-write | Ordered writes, dirty flag, fsck |
| Malicious user program | Passes hostile pointers to syscalls | VFS/syscall boundary (see `docs/api/syscalls.md`), kernel buffers |
| Bit rot | Corrupted metadata | CRC32C per metadata structure |
| Physical attacker | Reads the disk | Future encryption (9.6) |

The filesystem parser treats the disk as **untrusted input**.

### 9.2 Mount-time checks (mandatory)

Every item must be checked before any metadata is trusted:

| Check | Reject when |
|---|---|
| Magic/version | Not `RSF1`, major version unknown |
| Superblock checksum | CRC32C mismatch (try the backup) |
| Block size | Not a power of two in [512, 65536] |
| Geometry | `TotalBlocks * BlockSize > device size`; zero blocks |
| Metadata ranges | Bitmap/inode table outside the volume, overlapping each other or the backup SB |
| Inode count | `InodeCount * 128` overflows or exceeds the inode region |
| Feature flags | Unknown bit in `FeatureIncompat` (mount read-only or fail) |
| Root inode | Out of range, wrong type, invalid checksum |
| Bitmap checksum | Mismatch -> mount read-only and require fsck |
| Data region | `DataRegionStart` inconsistent with the metadata layout |
| Fast path (bootloader) | `LBA + Sectors` overflows or exceeds the volume; CRC mismatch -> fallback |

### 9.3 Inode and extent validation (every access)

- `InodeID` matches the slot and is `< InodeCount`.
- Type is known; flags valid for the type; `LinkCount` sane.
- `Checksum` valid (on read; re-computed on write).
- `SizeBytes <= max file size` implied by the extent count and volume size.
- Each extent: `BlockCount > 0` unless size is 0; `StartBlock >= DataRegionStart`;
  `StartBlock + BlockCount` does not overflow and is `<= TotalBlocks`;
  extents are sorted and non-overlapping; no extent covers metadata or the
  backup superblock.
- Sum of extent blocks covers `SizeBytes` (holes count toward the logical size).
- Inline flag: `SizeBytes <= 64`.
- Indirect block: magic, checksum, count bounded by the block size, each entry
  validated as above, no recursion beyond `RSF_MAX_EXTENT_DEPTH`.
- `offset + size` overflow checks on every read/write.

### 9.4 Directory and path validation

- `RecLen` is 8-aligned, `>= 8 + NameLen`, and does not cross a block boundary.
- `NameLen <= 255`; no `/`, no NUL; names are not trusted as C strings.
- Entry inode is in range and allocated; file type is re-read from the inode.
- Path walk is iterative (no recursion), depth-limited (64), symlink
  expansions limited (8).
- `.` and `..` skipped during resolution.

### 9.5 Checksums

- Algorithm: **CRC32C** (Castagnoli, polynomial `0x1EDC6F41`), table-based.
  Prefer it over CRC32 for its better error detection; the CPU has no SSE4.2 on
  i686.
- Covered: superblock (both copies), every inode, indirect blocks, directory
  index blocks.
- Optional/per-file: data blocks (`RSF_FLAG_DATA_CKSUM`, future). Trade-off:
  a full extra pass over data on write and read (~10-20% throughput), so it is
  opt-in rather than default.
- Checksums detect accidental corruption, **not** tampering by an attacker who
  can recompute them. Tamper-evidence needs a keyed MAC or a signature.

### 9.6 Permissions, flags and future encryption

- `Mode`, `UID`, `GID` are stored now so a future multi-user VFS can enforce
  them without a format change. Today RazOS is single-user.
- `IMMUTABLE`/`APPEND`-style flags are enforced by the VFS, not the disk.
- Executable permission is a VFS policy; note that i686 without PAE/NX cannot
  enforce W^X in hardware. RSF stores the mode bits; the loader can still refuse
  to map a file writable and executable at the same time by mapping policy.
- Encryption (future): volume-level AES-XTS with a key supplied at boot, never
  stored on disk. Use a vetted implementation and test vectors - do not invent
  crypto. Per-file keys add metadata and complexity and are out of scope.

### 9.7 Denial-of-service limits

- No recursion in path walk or extent chains.
- Bounded directory scans (block size per block; whole-file bound by volume).
- Bounded number of extents (direct + indirect capacity).
- Reject a file whose extent count would require more than one indirect block.
- Timeouts are not needed: every operation is bounded by file size, and file
  size is bounded by the volume.

### 9.8 Fuzzing and testing the parser

- Compile the RSF core for the host with an I/O vtable (section 11.1).
- Fuzz the read-only parser with random and mutated valid images under
  ASan/UBSan; assert no crash, no hang, no out-of-bounds access, no leak.
- Corpus: mkfs images of various block sizes, plus corruption cases.
- Run the same corpus through `fsck_rsf -n`.
- Regression tests for every fixed parser bug.

---

## 10. VFS Integration

1. Add `FS_RSF` to the filesystem type enum.
2. `VFS_Mount()` probes the superblock magic to choose RSF or FAT.
3. Map operations:

| VFS | RSF |
|---|---|
| `Open` | `rsf_open` (path lookup, permission hook) |
| `Read` | `rsf_read` |
| `Write` | `rsf_write` |
| `Lseek` | `rsf_seek` |
| `Stat`/`Fstat` | `rsf_stat` |
| `Mkdir` | `rsf_mkdir` |
| `Unlink` | `rsf_unlink` |
| `Readdir` | `rsf_readdir` |
| `Truncate` | `rsf_truncate` |

4. VFS inodes reference `{RSF_InodeID, generation}` so a recycled inode is
   detected.
5. All user data crosses the boundary through kernel buffers (`copy_to_user`/
   `copy_from_user`), never by handing user pointers to the FS layer.

---

## 11. Implementation Design

### 11.1 I/O abstraction (host-testable)

```c
typedef struct {
    int (*read_blocks)(void* ctx, uint64_t lba, uint32_t count, void* buf);
    int (*write_blocks)(void* ctx, uint64_t lba, uint32_t count, const void* buf);
    int (*flush)(void* ctx);
    uint32_t block_size;
} RSF_IO;

typedef struct {
    RSF_Superblock sb;
    RSF_IO* io;
    uint8_t* bitmap;
    uint32_t roving_block;
    uint32_t roving_inode;
    int read_only;
} RSF_Volume;
```

The kernel passes an ATA-backed vtable; host tests pass a file-backed one. This
is what makes fuzzing possible without QEMU.

### 11.2 Kernel files (proposed)

```
src/kernel/fs/rsf.h        # public API, structures
src/kernel/fs/rsf.c        # mount, inode, extent, dir, read/write
src/kernel/fs/rsf_validate.c # all bounds/checksum checks (fuzz target)
src/kernel/fs/rsf_boot.c   # fast-path helpers for the bootloader/kernel
tools/mkfs_rsf.c           # host formatter
tools/fsck_rsf.c           # host checker/repair
tools/rsf_dump.c           # inspect an image
```

### 11.3 Bootloader changes

1. Stage 2 reads LBA 1-8 (enough for the superblock) directly.
2. Validate magic/checksum; parse fast-path fields.
3. Single ATA multi-sector read of the kernel.
4. CRC32C verify; jump.
5. Fall back to FAT when RSF is absent or invalid (migration phase).

### 11.4 `mkfs_rsf` steps

1. Parse `mkfs_rsf <image> <size> [--block-size N] [--label L]`.
2. Create/validate the image size.
3. Decide block size (default 4096 for disk, 512 for floppy).
4. Compute metadata regions and `DataRegionStart`.
5. Write the kernel and init ELF contiguously at the start of the data region.
6. Build the root directory inode (`.` and `..`).
7. Write bitmap, inode table, primary superblock, backup superblock.
8. Verify by re-reading and checking checksums.

---

## 12. Testing Strategy

1. **Host unit tests**: allocation, extent math, directory parsing, validation
   rejects (one test per check in section 9).
2. **Fuzzing**: parser + fsck under ASan/UBSan (section 9.8).
3. **Image round-trip**: mkfs -> mount -> create/read/write/delete -> unmount ->
   fsck clean.
4. **QEMU integration**: boot from RSF via the fast path, run `ls`, `cat`,
   `mkdir`, `run /bin/date.elf`, then the full smoke test.
5. **Crash injection**: simulated write failures at every step of 7.2; fsck
   must always produce a consistent volume and no data referenced by an inode
   may be lost.
6. **Performance**: section 8.5 benchmarks vs FAT.

---

## 13. Implementation Roadmap

| Milestone | Deliverable | Acceptance criteria |
|---|---|---|
| M0 | Format + host tooling | `mkfs_rsf` creates an image; `rsf_dump` reads it; host parser tests pass |
| M1 | Read-only kernel mount | Boot from RSF (fast path), shell runs, `ls`/`cat` work |
| M2 | Writes + fsck | create/write/delete; fsck clean after crash injection |
| M3 | Performance | Indexed dirs, readahead, caches; benchmarks meet section 8.5 |
| M4 | Default | RSF is the default image FS; FAT fallback removed |

Each milestone is committed separately with its tests.

---

## 14. Migration Plan from FAT

1. **Parallel support**: keep the FAT driver; RSF mounts as a second filesystem.
2. **Conversion**: `mkfs_rsf --convert-from-fat` reads FAT directory entries and
   creates RSF inodes/extents.
3. **Bootloader dual path**: stage 2 tries RSF fast path, falls back to FAT.
4. **Userland**: `/bin/*.elf` layout is unchanged.
5. **FAT decommission** once RSF has passed the full test matrix.

---

## 15. Open Questions

1. Default block size for disk images: 4096 (page-friendly) or 512 (floppy
   compatible)? Proposal: 4096 for disk, 512 for floppy.
2. Data checksums default on or off? Proposal: off (opt-in) until measured.
3. Metadata journaling in RSF-2, or is ordered-write + fsck enough?
4. Allocation groups (per-group bitmap/inode range) for very large volumes?
5. Encryption scope: volume-level only, or per-file later?
6. Do we keep the FAT fallback forever, or remove it after M4?
7. Should `mkfs_rsf` accept a kernel + init ELF directly (fast-path placement)
   or scan the image afterwards?

---

## 16. Efficiency & Optimization Plan

This section turns the performance goals into an ordered plan: where time goes
today, which fixes and optimizations to apply, in what order, and how each one
is accepted or rejected with measurements.

### 16.1 Baseline: where time goes today (FAT-based RazOS)

| Path | Cost today | Root cause |
|---|---|---|
| Kernel load at boot | High and variable | Stage 2 walks FAT directories + cluster chain, many small PIO reads |
| Program load (`/bin/*.elf`) | High | Same chain walk, sector-at-a-time PIO; interrupts on but no batching |
| Sequential read | Moderate | One cluster per request, no readahead, no cache |
| Directory lookup | O(n) per component | Linear FAT directory scan, repeated per path component |
| Metadata ops (create/stat/rm) | High | FAT read-modify-write, mirrored copies, per-sector I/O |
| File write | High | Read-modify-write of sectors, mirror sync, no batching |
| Everything | Repeated disk I/O | No inode/dir/data cache at the FS layer |

The plan below attacks these in order of measured impact, not in order of
implementation convenience.

### 16.2 Design fixes (correctness that also buys efficiency)

Applied while expanding this spec:

- **Inode is exactly 128 bytes** (the first draft was 132) - address math and
  cache density depend on it.
- **Fast-path fields are in sectors**, not blocks - stage 2 stays independent of
  `BlockSize`.
- **Fast path is versioned (`FastPathVersion`), not tied to superblock
  `Generation`** - mount increments the generation, so a match requirement
  would have invalidated the fast path on every boot.
- **Backup superblock lives in the last block**, not next to the primary.
- **Bitmap checksum has an explicit home** (`BitmapChecksum` in the superblock).
- **Feature flags (compat/incompat/ro-compat)** so the format can evolve.
- **Directory index is a hint**, never a source of truth.

Still open - tracked in section 15 (Open Questions): default block size, data
checksums, orphan policy and allocation groups.

### 16.3 Optimization catalog

Expected effects are hypotheses to measure (section 16.7). Effort is S/M/L.

| ID | Optimization | Layer | Expected effect | Effort | Risk | Milestone |
|---|---|---|---|---|---|---|
| F1 | Contiguous kernel + fast-path read | boot | Boot 2-5x faster; one seek | M | Low | M1 |
| F2 | Extent allocation, append-in-place | FS | Sequential write near raw disk | M | Medium | M2 |
| F3 | Extent readahead | FS | 2-4x sequential read | S | Low | M3 |
| F4 | Inode cache (LRU) | FS | 5-10x metadata ops | S | Low | M3 |
| F5 | Directory hash index (hint) | FS | O(1)-ish lookup for large dirs | M | Low | M3 |
| F6 | Bitmap word scan (`ctz`) + roving pointer | FS | Allocation O(1) amortized | S | Low | M1 |
| F7 | Inline small files | FS | Fewer blocks/IO for configs | S | Low | M1 |
| F8 | Batched bitmap commit + ordered flush | FS | Fewer write barriers | M | Medium | M2 |
| F9 | Avoid double copies (validated direct copy) | FS | 10-30% CPU on I/O | M | Medium | M3 |
| F10 | Preload hot binaries via fast path | boot | Faster first shell start | S | Low | M3 |
| F11 | 4 KiB blocks on disk | FS | Half the metadata ops vs 512 | S | Low | M1 |
| F12 | Multi-block ATA reads | driver | Fewer commands, higher throughput | S | Low | M1 |
| F13 | IRQ-driven ATA completion | driver | No busy-wait CPU burn | M | Medium | M2 |
| F14 | ATA bus-master DMA | driver | Several x throughput, less CPU | L | High | M4 |
| F15 | Page cache under the VFS | kernel | Removes repeated disk reads | L | High | post-M4 |
| F16 | Write-back inode/dir cache | FS | Fewer synchronous writes | M | Medium | M3 |
| F17 | Sparse holes | FS | Space only | S | Low | M2 |
| F18 | Shared CRC32C table, single pass | FS/boot | Negligible (keeps boot path cheap) | S | Low | M1 |

Rule: never trade a correctness check for speed (section 9). F1, F6, F7, F11,
F12, F18 are the cheap wins; F2, F3, F4, F5 are the structural wins; F14, F15 are
separate storage-stack projects.

### 16.4 Boot-path plan and budget

Instrument first: read the TSC (`rdtsc`) at stage-2 entry, after the kernel read,
after CRC verification and at kernel entry; print the deltas through the debug
console. Keep a FAT baseline measurement from the same image.

| Step | Work | Target |
|---|---|---|
| Stage 1 -> stage 2 | Unchanged | No regression |
| Superblock read | 1 sector + CRC32C | < 1 ms |
| Kernel read | One multi-sector ATA command, contiguous | Dominated by PIO speed |
| CRC verify | Table CRC32C over the image | < 1 ms for 256 KiB |
| Entry validation | Bounds-check entry point | Negligible |
| Total stage 2 | | **>= 2x faster than FAT baseline** |

Actions: keep the kernel at the start of the data region; batch the ATA read;
fall back to FAT if any check fails during migration; move to DMA (F14) when
the driver supports it, which also shortens this path.

### 16.5 Runtime I/O plan

1. Batch block reads into extents (F2/F3/F12).
2. Add the inode/directory caches (F4, F5, F16) so path resolution and
   `stat` do not touch the disk repeatedly.
3. Reduce copies (F9): read into the destination when the range was validated,
   otherwise use the bounce buffer.
4. Move ATA to IRQ completion (F13), then DMA (F14).
5. Only then consider a page cache (F15) that also enables file-backed `mmap`.

### 16.6 Metadata plan

- Allocation: roving pointer + longest-run search (F6).
- Small files: inline (F7).
- Directories: linear until ~32 entries, then the index hint (F5).
- Commits: batch bitmap updates, flush in the order from section 7.2 (F8).
- Counters: keep free counts in memory; write them at unmount (fsck recomputes).

### 16.7 Measurement and regression gates

Perf counters to add to the RSF core (compiled out in release or behind a flag):

- Blocks read/written, extents walked, cache hits/misses, directory entries
  scanned, allocation scan length, fsck repair counts.
- Timing: `rdtsc` around mount, lookup, read, write; export totals via a
  debug command or `/proc/rsfstat`.

Benchmark harness: run the same workload on FAT and RSF images in QEMU, repeat
3-5 times, report median. Gate: a change is rejected if it regresses any
section 8.5 metric by more than 5% or fails fsck.

### 16.8 Phased execution

| Phase | Work | Exit criteria |
|---|---|---|
| 0 (now) | Baseline measurements, mkfs + host parser, fuzz harness | Baseline numbers recorded; parser fuzzes clean |
| 1 (M1) | Read-only mount, fast path (F1, F6, F7, F11, F12, F18) | Boots from RSF; >= 2x faster kernel load; smoke passes |
| 2 (M2) | Writes, fsck, ordering (F2, F8, F13, F17) | Crash injection clean; no data loss |
| 3 (M3) | Caches, index, readahead, copy reduction (F3, F4, F5, F9, F10, F16) | Section 8.5 targets met or explained |
| 4 (M4+) | DMA, page cache, default FS (F14, F15) | RSF is the default; FAT removed |

Each phase is committed separately with its benchmark results.

### 16.9 Beyond the filesystem

Storage is only part of system efficiency. Related items already in the RazOS
roadmap:

- Direct framebuffer mapping for games (`SYS_FB_MAP`) - done.
- FPU/SSE context save - done.
- User pointer validation before kernel access - done.
- Next: APIC/high-resolution timers, a priority scheduler, DMA I/O, a page
  cache, and networking. Those live outside this spec.

### 16.10 Risk register

| Risk | Mitigation |
|---|---|
| Spec grows faster than code | Milestones with acceptance criteria; no feature without a benchmark |
| Fast path silently stale after kernel rebuild | `mkfs_rsf` rewrites fast-path fields + checksums atomically; boot CRC catches stale images |
| Checksums cost more than expected | Measure; data checksums stay opt-in |
| fsck loses data on ambiguous cases | Never free blocks referenced by an inode; reconnect unreachable inodes instead of deleting |
| DMA adds complexity/bugs | Keep PIO as a fallback; verify with the same benchmark suite |
| Bitmap memory on huge volumes | Note allocation groups as a future extension |

### 16.11 Priority summary

1. **F1 fast-path boot** - the largest, most distinctive win.
2. **F2/F3 extent layout + readahead** - sequential throughput.
3. **F4/F5 metadata caches + directory index** - interactive responsiveness.
4. **F12/F13/F14 batched, IRQ, DMA disk I/O** - the storage-stack ceiling.
5. **F15 page cache** - unlocks file-backed `mmap` and larger programs.

---

## Appendix A: CRC32C (Castagnoli)

```c
#include <stdint.h>

static uint32_t crc32c_table[256];

void rsf_init_crc32c(void)
{
    for (uint32_t i = 0; i < 256; i++)
    {
        uint32_t crc = i;
        for (int j = 0; j < 8; j++)
            crc = (crc & 1) ? (crc >> 1) ^ 0x82F63B78u : crc >> 1;
        crc32c_table[i] = crc;
    }
}

uint32_t rsf_crc32c(const void* data, uint32_t length)
{
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < length; i++)
        crc = crc32c_table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}
```

The stage-2 bootloader can use the same table (1 KiB of its precious space) or
a bitwise variant to save space.

## Appendix B: Block Size Recommendations

| Block size | Use |
|---|---|
| 512 | Floppy images and legacy compatibility; smallest inline waste |
| 1024 | Compromise |
| 2048 | Large disk |
| 4096 | **Recommended default for disks**: matches the page size, fewer metadata operations, bitmap still tiny |

The block size is fixed at format time; the kernel must support every value it
mounts (512..65536 power of two) even if it only creates 512 and 4096.

## Appendix C: Metadata Overhead Example

For a 250 MiB volume with 4 KiB blocks (`TotalBlocks = 64000`):

- Bitmap: 64000 bits = 8 KiB = 2 blocks.
- Inode table: 4096 inodes x 128 B = 512 KiB = 128 blocks.
- Superblocks: 2 blocks.
- Metadata total: ~132 blocks (0.2% of the volume).

## Appendix D: Glossary

- **LBA**: Logical Block Address, the zero-based sector address on a disk.
- **Extent**: a contiguous range of blocks `[StartBlock, BlockCount]`.
- **Inline**: file data stored directly inside the inode.
- **Bitmap**: a bit vector tracking free (0) and used (1) blocks.
- **Sparse file**: a file whose allocated extents can be zero-length, implying
  zero-filled ranges.
- **Fast path**: the O(1) boot metadata that points directly at the kernel.
- **Generation**: a counter that detects stale structures after reuse.
