#include "pci.h"
#include <debug.h>

#define MODULE "PCI"

#define PCI_CONFIG_ADDRESS 0xCF8u
#define PCI_CONFIG_DATA    0xCFCu

#define PCI_REG_VENDOR    0x00
#define PCI_REG_DEVICE    0x02
#define PCI_REG_COMMAND   0x04
#define PCI_REG_CLASS     0x08 // base<<24 | subclass<<16 | progif<<8
#define PCI_REG_HEADER    0x0E

#define PCI_SCAN_BUSES    8u

static uint32_t pci_config_address(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg)
{
    return 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)(dev & 0x1F) << 11) |
           ((uint32_t)(fn & 0x7) << 8) | (uint32_t)(reg & 0xFC);
}

uint32_t pci_config_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg)
{
    pci_outl((uint16_t)PCI_CONFIG_ADDRESS, pci_config_address(bus, dev, fn, reg));
    return pci_inl((uint16_t)PCI_CONFIG_DATA);
}

uint16_t pci_config_read16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg)
{
    uint32_t v = pci_config_read32(bus, dev, fn, (uint8_t)(reg & 0xFC));
    return (uint16_t)(v >> ((reg & 2u) * 8u));
}

uint8_t pci_config_read8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg)
{
    uint32_t v = pci_config_read32(bus, dev, fn, (uint8_t)(reg & 0xFC));
    return (uint8_t)(v >> ((reg & 3u) * 8u));
}

void pci_config_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint32_t v)
{
    pci_outl((uint16_t)PCI_CONFIG_ADDRESS, pci_config_address(bus, dev, fn, reg));
    pci_outl((uint16_t)PCI_CONFIG_DATA, v);
}

void pci_config_write16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint16_t v)
{
    uint8_t aligned = (uint8_t)(reg & 0xFC);
    uint32_t old = pci_config_read32(bus, dev, fn, aligned);
    unsigned shift = (unsigned)(reg & 2u) * 8u;
    uint32_t merged = (old & ~((uint32_t)0xFFFFu << shift)) | ((uint32_t)v << shift);
    pci_config_write32(bus, dev, fn, aligned, merged);
}

void pci_config_write8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint8_t v)
{
    uint8_t aligned = (uint8_t)(reg & 0xFC);
    uint32_t old = pci_config_read32(bus, dev, fn, aligned);
    unsigned shift = (unsigned)(reg & 3u) * 8u;
    uint32_t merged = (old & ~((uint32_t)0xFFu << shift)) | ((uint32_t)v << shift);
    pci_config_write32(bus, dev, fn, aligned, merged);
}

// Core scan. matchByClass==0: vendor/device; else: 24-bit class code.
static uint32_t pci_scan(int byClass, uint16_t vendor, uint16_t device, uint32_t classcode)
{
    for (uint32_t bus = 0; bus < PCI_SCAN_BUSES; bus++)
    {
        for (uint32_t dev = 0; dev < 32; dev++)
        {
            uint16_t vend = pci_config_read16((uint8_t)bus, (uint8_t)dev, 0, PCI_REG_VENDOR);
            if (vend == 0xFFFFu)
                continue;

            uint32_t maxFn = 1;
            if (pci_config_read8((uint8_t)bus, (uint8_t)dev, 0, PCI_REG_HEADER) & 0x80u)
                maxFn = 8; // multifunction

            for (uint32_t fn = 0; fn < maxFn; fn++)
            {
                if (fn > 0 &&
                    pci_config_read16((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, PCI_REG_VENDOR) == 0xFFFFu)
                    continue;

                int match;
                if (byClass)
                {
                    uint32_t cls = pci_config_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, PCI_REG_CLASS) >> 8;
                    match = ((classcode & 0xFFu) == 0xFFu)
                                ? ((cls & 0xFFFF00u) == (classcode & 0xFFFF00u))
                                : (cls == (classcode & 0xFFFFFFu));
                }
                else
                {
                    match = pci_config_read16((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, PCI_REG_VENDOR) == vendor &&
                            pci_config_read16((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, PCI_REG_DEVICE) == device;
                }

                if (match)
                    return PCI_ADDR(bus, dev, fn);
            }
        }
    }
    return PCI_NOT_FOUND;
}

uint32_t pci_find_device(uint16_t vendor, uint16_t device)
{
    return pci_scan(0, vendor, device, 0);
}

uint32_t pci_find_class(uint32_t classcode)
{
    return pci_scan(1, 0, 0, classcode);
}

void pci_enable_io_busmaster(uint32_t addr)
{
    uint8_t bus = (uint8_t)PCI_ADDR_BUS(addr);
    uint8_t dev = (uint8_t)PCI_ADDR_DEV(addr);
    uint8_t fn  = (uint8_t)PCI_ADDR_FN(addr);
    uint16_t cmd = pci_config_read16(bus, dev, fn, PCI_REG_COMMAND);
    pci_config_write16(bus, dev, fn, PCI_REG_COMMAND, (uint16_t)(cmd | 0x0005u)); // IOSE | BME
}
