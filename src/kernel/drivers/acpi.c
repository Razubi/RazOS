#include "acpi.h"
#include <stdint.h>
#include <stddef.h>
#include <debug.h>
#include <arch/i686/io.h>

#define MODULE "ACPI"

// ---------------------------------------------------------------------------
// Table structures (only the fields needed; the rest is opaque bytes).
// ---------------------------------------------------------------------------

typedef struct {
    char signature[8]; // "RSD PTR "
    uint8_t checksum;
    char oemId[6];
    uint8_t revision;  // 0 = ACPI 1.0 (RSDT), 2 = ACPI 2.0+ (XSDT)
    uint32_t rsdtAddress;
    uint32_t length;
    uint64_t xsdtAddress;
    uint8_t extendedChecksum;
    uint8_t reserved[3];
} __attribute__((packed)) Rsdp;

typedef struct {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oemId[6];
    char oemTableId[8];
    uint32_t oemRevision;
    uint32_t creatorId;
    uint32_t creatorRevision;
} __attribute__((packed)) SdtHeader;

typedef struct {
    SdtHeader header;
    uint32_t firmwareCtrl;
    uint32_t dsdt;
    uint8_t reserved0;
    uint8_t preferredProfile;
    uint16_t sciInt;
    uint32_t smiCmd;
    uint8_t acpiEnable;
    uint8_t acpiDisable;
    uint8_t s4biosReq;
    uint8_t pstateCnt;
    uint32_t pm1aEvtBlk;
    uint32_t pm1bEvtBlk;
    uint32_t pm1aCntBlk;
    uint32_t pm1bCntBlk;
    uint32_t pm2CntBlk;
    uint32_t pmTmrBlk;
    uint32_t gpe0Blk;
    uint32_t gpe1Blk;
    uint8_t pm1EvtLen;
    uint8_t pm1CntLen;
    uint8_t pm2CntLen;
    uint8_t pmTmrLen;
    uint8_t gpe0Len;
    uint8_t gpe1Len;
    uint8_t gpe1Base;
    uint8_t cstCnt;
    uint16_t plvl2Lat;
    uint16_t plvl3Lat;
    uint16_t flushSize;
    uint16_t flushStride;
    uint8_t dutyOffset;
    uint8_t dutyWidth;
    uint8_t dayAlrm;
    uint8_t monAlrm;
    uint8_t century;
    uint16_t iaPcBootArch;
    uint8_t reserved1;
    uint32_t flags;
} __attribute__((packed)) Fadt;

// ---------------------------------------------------------------------------
// Discovered state
// ---------------------------------------------------------------------------

static Fadt* g_Fadt = NULL;
static const uint8_t* g_Dsdt = NULL;
static uint32_t g_DsdtLength = 0;

// SLP_TYP values for the S5 (soft off) state, parsed from the DSDT's \_S5
// package when possible (see acpi_parse_s5).
static uint8_t g_SlpTypA = 5; // common default (QEMU/Bochs)
static uint8_t g_SlpTypB = 5;

// ---------------------------------------------------------------------------
// RSDP discovery
// ---------------------------------------------------------------------------

static int rsdp_checksum_ok(const Rsdp* r)
{
    const uint8_t* p = (const uint8_t*)r;
    uint8_t sum = 0;
    for (int i = 0; i < 20; i++)
        sum = (uint8_t)(sum + p[i]);
    return sum == 0;
}

static Rsdp* scan_for_rsdp(uint32_t start, uint32_t length)
{
    for (uint32_t addr = start; addr < start + length; addr += 16)
    {
        const char* p = (const char*)addr;
        if (p[0] == 'R' && p[1] == 'S' && p[2] == 'D' && p[3] == ' ')
        {
            Rsdp* r = (Rsdp*)addr;
            if (rsdp_checksum_ok(r))
                return r;
        }
    }
    return NULL;
}

static Rsdp* find_rsdp(void)
{
    // 1) The first KiB of the Extended BIOS Data Area, whose segment the BIOS
    //    stores at 0x40:0x0E.
    uint32_t ebdaSeg = *(volatile uint16_t*)0x040E;
    uint32_t ebda = (ebdaSeg & 0xFFFF) << 4;
    if (ebda >= 0x400 && ebda < 0x100000)
    {
        Rsdp* r = scan_for_rsdp(ebda, 1024);
        if (r)
            return r;
    }
    // 2) The BIOS read-only area 0xE0000-0xFFFFF.
    return scan_for_rsdp(0xE0000, 0x20000);
}

// ---------------------------------------------------------------------------
// Table walk
// ---------------------------------------------------------------------------

static void parse_tables(Rsdp* rsdp)
{
    // Prefer the RSDT: it uses 32-bit entries, which is all this 32-bit
    // kernel can address anyway (an XSDT's high halves would be ignored).
    if (rsdp->revision == 0 || rsdp->rsdtAddress == 0)
        return;
    SdtHeader* rsdt = (SdtHeader*)(uintptr_t)rsdp->rsdtAddress;
    if (rsdt->length < sizeof(SdtHeader) || rsdt->length > 0x100000)
        return;

    int entries = (int)((rsdt->length - sizeof(SdtHeader)) / 4);
    const uint32_t* table = (const uint32_t*)(rsdt + 1);
    for (int i = 0; i < entries; i++)
    {
        SdtHeader* h = (SdtHeader*)(uintptr_t)table[i];
        if (h == NULL)
            continue;
        if (h->signature[0] == 'F' && h->signature[1] == 'A' &&
            h->signature[2] == 'C' && h->signature[3] == 'P')
        {
            g_Fadt = (Fadt*)h;
            break;
        }
    }

    if (g_Fadt == NULL)
        return;

    if (g_Fadt->dsdt != 0)
    {
        SdtHeader* dsdt = (SdtHeader*)(uintptr_t)g_Fadt->dsdt;
        g_Dsdt = (const uint8_t*)dsdt;
        g_DsdtLength = dsdt->length;
    }
}

// ---------------------------------------------------------------------------
// \_S5 SLP_TYP extraction
//
// The S5 sleep type lives in the DSDT's \_S5 package, encoded in AML. Rather
// than implementing an AML interpreter, scan for the "_S5_" name and take the
// first two byte-prefixed constants (0x0A prefix) of the following package:
//   Name (_S5, Package (0x02) { 0x05, 0x05 })
// Falls back to the QEMU/Bochs default of 5 when the pattern is not found.
// ---------------------------------------------------------------------------

static void acpi_parse_s5(void)
{
    if (g_Dsdt == NULL || g_DsdtLength < 8)
        return;

    for (uint32_t i = 0; i + 4 < g_DsdtLength; i++)
    {
        if (g_Dsdt[i] != '_' || g_Dsdt[i + 1] != 'S' ||
            g_Dsdt[i + 2] != '5' || g_Dsdt[i + 3] != '_')
            continue;

        // Scan the next bytes for the Package opcode and byte constants.
        int found = 0;
        uint32_t limit = i + 4 + 64;
        if (limit > g_DsdtLength)
            limit = g_DsdtLength;
        for (uint32_t j = i + 4; j < limit; j++)
        {
            if (g_Dsdt[j] == 0x0A && j + 1 < g_DsdtLength)
            {
                if (found == 0)
                    g_SlpTypA = g_Dsdt[j + 1];
                else if (found == 1)
                    g_SlpTypB = g_Dsdt[j + 1];
                found++;
                j++; // skip the constant itself
                if (found >= 2)
                    return;
            }
        }
        return; // only the first _S5_ definition matters
    }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

int acpi_initialize(void)
{
    Rsdp* rsdp = find_rsdp();
    log_info(MODULE, "DEBUG rsdp=%x", (uint32_t)(uintptr_t)rsdp);
    if (rsdp == NULL)
    {
        log_warn(MODULE, "No RSDP found; power management unavailable");
        return -1;
    }
    log_info(MODULE, "DEBUG rsdp rev=%d rsdt=%x xsdt=%x",
             rsdp->revision, rsdp->rsdtAddress, (uint32_t)rsdp->xsdtAddress);
    parse_tables(rsdp);
    if (g_Fadt == NULL)
    {
        log_warn(MODULE, "No FADT found; power management unavailable");
        return -1;
    }
    acpi_parse_s5();
    log_info(MODULE, "FADT at 0x%x, PM1a_CNT=0x%x, SLP_TYP_S5=%d",
             (uint32_t)(uintptr_t)g_Fadt, g_Fadt->pm1aCntBlk, g_SlpTypA);
    return 0;
}

int acpi_available(void)
{
    return g_Fadt != NULL && g_Fadt->pm1aCntBlk != 0;
}

static void halt_forever(void) __attribute__((noreturn));
static void halt_forever(void)
{
    for (;;)
    {
        __asm__ volatile("cli; hlt");
    }
}

void acpi_shutdown(void)
{
    if (acpi_available())
    {
        // PM1_CNT: SLP_TYP in bits 12:10, SLP_EN in bit 13.
        uint16_t value = (uint16_t)(((uint16_t)g_SlpTypA << 10) | (1u << 13));
        i686_outw((uint16_t)g_Fadt->pm1aCntBlk, value);
        if (g_Fadt->pm1bCntBlk != 0)
            i686_outw((uint16_t)g_Fadt->pm1bCntBlk,
                      (uint16_t)(((uint16_t)g_SlpTypB << 10) | (1u << 13)));
    }
    // QEMU/Bochs debug exit ports (Bochs: 0x8900 magic value).
    i686_outw(0x604, 0x2000);   // QEMU (ACPI PM base, isa-debug-exit style)
    i686_outw(0xB004, 0x2000);  // older QEMU / Bochs
    i686_outw(0x4004, 0x3400);  // newer QEMU virt machines
    log_warn(MODULE, "Shutdown request did not power off; halting");
    halt_forever();
}

void acpi_reboot(void)
{
    // 1) FADT reset register (ACPI 2.0+): GAS at offset 108, reset value at 116.
    if (g_Fadt != NULL && g_Fadt->header.length >= 129)
    {
        const uint8_t* base = (const uint8_t*)g_Fadt;
        uint8_t spaceId = base[108];
        uint64_t address = 0;
        for (int i = 0; i < 8; i++)
            address |= (uint64_t)base[112 + i] << (8 * i);
        uint8_t resetValue = base[116];

        if (address != 0 && (spaceId == 0 || spaceId == 1))
        {
            if (spaceId == 1) // I/O space
            {
                i686_outb((uint16_t)address, resetValue);
            }
            else // memory-mapped
            {
                *(volatile uint8_t*)(uintptr_t)address = resetValue;
            }
        }
    }

    // 2) The 8042 keyboard controller's reset line.
    for (int i = 0; i < 100000; i++)
        if ((i686_inb(0x64) & 0x02) == 0)
            break;
    i686_outb(0x64, 0xFE);

    // 3) Triple fault: load an empty IDT and raise an interrupt.
    struct __attribute__((packed)) { uint16_t limit; uint32_t base; } idt = { 0, 0 };
    __asm__ volatile("lidt %0; int $0x03" : : "m"(idt));
    halt_forever();
}
