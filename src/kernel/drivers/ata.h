#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// ATA/IDE PIO disk driver. Reads sectors from the boot drive using the primary
// channel (data port 0x1F0, command port 0x1F7) in LBA28 mode. Sufficient for
// disks up to 128 GiB, which is far more than this OS targets.

// Primary channel I/O ports.
#define ATA_DATA_PORT       0x1F0
#define ATA_SECTOR_COUNT    0x1F2
#define ATA_LBA_LOW         0x1F3
#define ATA_LBA_MID         0x1F4
#define ATA_LBA_HIGH        0x1F5
#define ATA_DRIVE_HEAD      0x1F6
#define ATA_COMMAND         0x1F7
#define ATA_STATUS          0x1F7

#define ATA_CMD_READ_SECTORS 0x20
#define ATA_CMD_WRITE_SECTORS 0x30
#define ATA_CMD_FLUSH_CACHE  0xE7

// Status register bits.
#define ATA_SR_BSY          0x80
#define ATA_SR_DRDY         0x40
#define ATA_SR_DF           0x20
#define ATA_SR_DRQ          0x08
#define ATA_SR_ERR          0x01

#define ATA_SECTOR_SIZE     512

// Initialize the ATA driver for the given boot drive (e.g. 0x80 for the first
// hard disk). Also reads the MBR to locate the active FAT partition and
// records its LBA start offset. Returns true on success.
bool ata_initialize(uint8_t bootDrive);

// Read `sectorCount` sectors starting at absolute disk LBA `lba` into
// `dataOut` (must be at least sectorCount * 512 bytes). Returns true on success.
bool ata_read_sectors_raw(uint32_t lba, uint8_t sectorCount, void* dataOut);

// Read `sectorCount` sectors starting at partition-relative LBA `lba`.
// Adds the detected FAT partition offset. Returns true on success.
bool ata_read_sectors(uint32_t lba, uint8_t sectorCount, void* dataOut);

// Write `sectorCount` sectors starting at absolute disk LBA `lba` from
// `dataIn` (must be at least sectorCount * 512 bytes). Returns true on success.
bool ata_write_sectors_raw(uint32_t lba, uint8_t sectorCount, const void* dataIn);

// Write `sectorCount` sectors starting at partition-relative LBA `lba`.
bool ata_write_sectors(uint32_t lba, uint8_t sectorCount, const void* dataIn);

// Flush the drive write cache (best effort).
bool ata_flush(void);

// LBA start of the active FAT partition on the boot drive. Zero if the disk
// itself is a FAT volume (no MBR partition table).
uint32_t ata_partition_offset(void);

// Boot drive number passed by the bootloader.
uint8_t ata_boot_drive(void);
