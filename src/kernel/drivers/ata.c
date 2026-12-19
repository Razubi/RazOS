#include "ata.h"
#include <arch/i686/io.h>
#include <arch/i686/irq.h>
#include <arch/i686/i8259.h>
#include <debug.h>
#include <memory.h>
#include <stdint.h>

#define MODULE "ATA"

// Primary ATA channel interrupt line (slave PIC).
#define ATA_IRQ_PRIMARY 14

// Wait budgets: with the IRQ live each step sleeps until an interrupt (ATA
// completion or a timer tick), so a sleep budget bounds the wait in timer
// ticks; otherwise the classic spin budget applies.
#define ATA_SPIN_BUDGET  100000
#define ATA_SLEEP_BUDGET 1000   // ~10 s at the 100 Hz timer

// Set once IRQ14 is registered and unmasked. Until then (early boot), waits
// fall back to pure port polling.
static volatile int g_AtaIrqReady = 0;
static volatile uint32_t g_AtaIrqCount = 0;

static void ata_irq_handler(Registers* regs)
{
    (void)regs;
    // Reading the status port acknowledges the drive's interrupt condition;
    // the generic IRQ dispatcher sends the PIC EOI afterwards.
    (void)i686_inb(ATA_STATUS);
    g_AtaIrqCount++;
}

// One wait step: when the ATA IRQ is live and interrupts are enabled, sleep
// (sti; hlt) until the next interrupt instead of spinning on the port; the
// timer IRQ also wakes us, so callers re-check the status port each
// iteration. Returns 1 if it slept, 0 if it spun (I/O delay).
static int ata_wait_step(void)
{
    uint32_t flags;
    __asm__ volatile("pushf; pop %0" : "=r"(flags));
    if (g_AtaIrqReady && (flags & 0x200))
    {
        __asm__ volatile("sti; hlt");
        return 1;
    }
    i686_iowait();
    return 0;
}

// Wait until the drive is not busy (BSY clear) and ready (DRDY set).
static bool ata_wait_ready(void)
{
    for (int i = 0; i < 100000; i++)
    {
        uint8_t status = i686_inb(ATA_STATUS);
        if (status & (ATA_SR_ERR | ATA_SR_DF))
            return false;
        if ((status & ATA_SR_BSY) == 0 && (status & ATA_SR_DRDY) != 0)
            return true;
        i686_iowait();
    }
    return false;
}

// Wait until the drive has data ready (DRQ set) and is not busy.
static bool ata_wait_data(void)
{
    int spins = 0, sleeps = 0;
    while (spins < ATA_SPIN_BUDGET && sleeps < ATA_SLEEP_BUDGET)
    {
        uint8_t status = i686_inb(ATA_STATUS);
        if (status & (ATA_SR_ERR | ATA_SR_DF))
            return false;
        if ((status & ATA_SR_BSY) == 0 && (status & ATA_SR_DRQ) != 0)
            return true;
        // Poll before sleeping: DRQ normally arrives within microseconds, and
        // hlt on the first busy check costs a full timer tick whenever the
        // ATA IRQ was serviced before the hlt (observed as a ~10 ms/sector
        // stall during large reads, e.g. loading a WAD).
        if (spins < ATA_SPIN_BUDGET / 2)
        {
            i686_iowait();
            spins++;
        }
        else if (ata_wait_step())
        {
            sleeps++;
        }
        else
        {
            i686_iowait();
            spins++;
        }
    }
    return false;
}

static uint8_t g_BootDrive = 0x80;
static uint32_t g_PartitionOffset = 0;

// BIOS drive numbers: 0x80 = first hard disk (master), 0x81 = second (slave).
// Bit 4 of the ATA drive/head register selects the slave drive.
static uint8_t ata_drive_head(uint32_t lba)
{
    return (uint8_t)(0xE0 |
                     ((g_BootDrive == 0x81) ? 0x10 : 0x00) |
                     ((lba >> 24) & 0x0F));
}

// Low-level sector read without partition offset translation (forward declared
// for use by ata_initialize).
bool ata_read_sectors_raw(uint32_t lba, uint8_t sectorCount, void* dataOut);

bool ata_initialize(uint8_t bootDrive)
{
    g_BootDrive = bootDrive;

    // Hook the primary-channel completion interrupt. The handler only
    // acknowledges the drive and counts completions; waits still poll the
    // status port, but sleep (hlt) between polls instead of spinning.
    i686_IRQ_RegisterHandler(ATA_IRQ_PRIMARY, ata_irq_handler);
    i8259_GetDriver()->Unmask(ATA_IRQ_PRIMARY);
    g_AtaIrqReady = 1;

    // Read the MBR (sector 0) to find the active FAT partition.
    uint8_t mbr[ATA_SECTOR_SIZE];
    if (!ata_read_sectors_raw(0, 1, mbr))
    {
        log_warn(MODULE, "Failed to read MBR; treating disk as unpartitioned");
        g_PartitionOffset = 0;
        return true;
    }

    // Require the MBR signature before trusting the partition table;
    // otherwise bytes in boot-code/BPB areas could be misread as entries.
    if (mbr[510] != 0x55 || mbr[511] != 0xAA)
    {
        log_warn(MODULE, "No MBR signature; treating disk as unpartitioned");
        g_PartitionOffset = 0;
        return true;
    }

    // MBR partition table starts at offset 0x1BE, four 16-byte entries.
    // Prefer an active FAT partition; fall back to any FAT partition.
    const uint8_t* table = mbr + 0x1BE;
    int fallback = -1;
    for (int i = 0; i < 4; i++)
    {
        const uint8_t* entry = table + i * 16;
        uint8_t attributes = entry[0];
        uint8_t partType = entry[4];
        uint32_t lbaStart = *(uint32_t*)(entry + 8);
        uint32_t partSize = *(uint32_t*)(entry + 12);

        bool isFat = (partType == 0x01 || partType == 0x04 || partType == 0x06 ||
                      partType == 0x0B || partType == 0x0C || partType == 0x0E);
        if (!isFat || partSize == 0)
            continue;

        if (attributes & 0x80)
        {
            g_PartitionOffset = lbaStart;
            log_info(MODULE, "Found active FAT partition (type 0x%x) at LBA %u (%u sectors)",
                     partType, lbaStart, partSize);
            return true;
        }
        if (fallback < 0)
            fallback = i;
    }

    if (fallback >= 0)
    {
        const uint8_t* entry = table + fallback * 16;
        uint8_t partType = entry[4];
        uint32_t lbaStart = *(uint32_t*)(entry + 8);
        uint32_t partSize = *(uint32_t*)(entry + 12);
        g_PartitionOffset = lbaStart;
        log_info(MODULE, "Found FAT partition (type 0x%x) at LBA %u (%u sectors)",
                 partType, lbaStart, partSize);
        return true;
    }

    log_warn(MODULE, "No FAT partition found; treating disk as unpartitioned");
    g_PartitionOffset = 0;
    return true;
}

// Low-level sector read without partition offset translation.
bool ata_read_sectors_raw(uint32_t lba, uint8_t sectorCount, void* dataOut)
{
    if (sectorCount == 0 || sectorCount > 128)
        return false;

    if (!ata_wait_ready())
    {
        log_err(MODULE, "Drive not ready");
        return false;
    }

    // Select the boot drive and LBA bits 24-27 in the drive/head register.
    uint8_t driveHead = ata_drive_head(lba);
    i686_outb(ATA_DRIVE_HEAD, driveHead);
    i686_iowait();

    i686_outb(ATA_SECTOR_COUNT, sectorCount);
    i686_outb(ATA_LBA_LOW, (uint8_t)(lba & 0xFF));
    i686_outb(ATA_LBA_MID, (uint8_t)((lba >> 8) & 0xFF));
    i686_outb(ATA_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
    i686_outb(ATA_COMMAND, ATA_CMD_READ_SECTORS);

    uint16_t* buf = (uint16_t*)dataOut;

    // Wait for DRQ once per sector, then stream the whole sector from the
    // data port. The drive buffers a sector at a time, so a per-word status
    // poll only adds overhead (this was the main cost of ELF loads).
    for (uint32_t s = 0; s < sectorCount; s++)
    {
        if (!ata_wait_data())
        {
            log_err(MODULE, "Timeout waiting for data (sector %u)", s);
            return false;
        }
        uint16_t* out = buf + s * (ATA_SECTOR_SIZE / 2);
        for (uint32_t w = 0; w < ATA_SECTOR_SIZE / 2; w++)
            out[w] = i686_inw(ATA_DATA_PORT);
    }

    return true;
}

bool ata_read_sectors(uint32_t lba, uint8_t sectorCount, void* dataOut)
{
    return ata_read_sectors_raw(lba + g_PartitionOffset, sectorCount, dataOut);
}

// Low-level sector write without partition offset translation.
bool ata_write_sectors_raw(uint32_t lba, uint8_t sectorCount, const void* dataIn)
{
    if (sectorCount == 0 || sectorCount > 128)
        return false;

    if (!ata_wait_ready())
    {
        log_err(MODULE, "Drive not ready for write");
        return false;
    }

    uint8_t driveHead = ata_drive_head(lba);
    i686_outb(ATA_DRIVE_HEAD, driveHead);
    i686_iowait();

    i686_outb(ATA_SECTOR_COUNT, sectorCount);
    i686_outb(ATA_LBA_LOW, (uint8_t)(lba & 0xFF));
    i686_outb(ATA_LBA_MID, (uint8_t)((lba >> 8) & 0xFF));
    i686_outb(ATA_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
    i686_outb(ATA_COMMAND, ATA_CMD_WRITE_SECTORS);

    const uint16_t* buf = (const uint16_t*)dataIn;

    // Same as reads: one DRQ wait per sector, then push all 256 words.
    for (uint32_t s = 0; s < sectorCount; s++)
    {
        if (!ata_wait_data())
        {
            log_err(MODULE, "Timeout writing sector %u", s);
            return false;
        }
        const uint16_t* in = buf + s * (ATA_SECTOR_SIZE / 2);
        for (uint32_t w = 0; w < ATA_SECTOR_SIZE / 2; w++)
            i686_outw(ATA_DATA_PORT, in[w]);
    }

    // Poll until not busy so callers can immediately read back.
    int spins = 0, sleeps = 0;
    while (spins < ATA_SPIN_BUDGET && sleeps < ATA_SLEEP_BUDGET)
    {
        uint8_t status = i686_inb(ATA_STATUS);
        if (status & (ATA_SR_ERR | ATA_SR_DF))
        {
            log_err(MODULE, "Write failed status=0x%x", status);
            return false;
        }
        if ((status & ATA_SR_BSY) == 0)
            return true;
        if (ata_wait_step())
            sleeps++;
        else
            spins++;
    }
    log_err(MODULE, "Timeout waiting for write completion");
    return false;
}

bool ata_write_sectors(uint32_t lba, uint8_t sectorCount, const void* dataIn)
{
    return ata_write_sectors_raw(lba + g_PartitionOffset, sectorCount, dataIn);
}

bool ata_flush(void)
{
    if (!ata_wait_ready())
        return false;
    i686_outb(ATA_COMMAND, ATA_CMD_FLUSH_CACHE);
    int spins = 0, sleeps = 0;
    while (spins < ATA_SPIN_BUDGET && sleeps < ATA_SLEEP_BUDGET)
    {
        uint8_t status = i686_inb(ATA_STATUS);
        if (status & (ATA_SR_ERR | ATA_SR_DF))
            return false;
        if ((status & ATA_SR_BSY) == 0)
            return true;
        if (ata_wait_step())
            sleeps++;
        else
            spins++;
    }
    return false;
}

uint32_t ata_partition_offset(void)
{
    return g_PartitionOffset;
}

uint8_t ata_boot_drive(void)
{
    return g_BootDrive;
}
