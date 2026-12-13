#pragma once
#include <stdint.h>

// Minimal PCI configuration-space access via the legacy CF8/CFC mechanism.
// Addresses are packed as (bus << 16) | (dev << 8) | (fn).
// *_NOT_FOUND / PCI_NOT_FOUND is returned when no device matches.

#define PCI_NOT_FOUND 0xFFFFFFFFu
#define PCI_ADDR(bus, dev, fn) \
    ((((uint32_t)(bus) & 0xFFu) << 16) | (((uint32_t)(dev) & 0x1Fu) << 8) | \
     ((uint32_t)(fn) & 0x7u))
#define PCI_ADDR_BUS(a) (((a) >> 16) & 0xFFu)
#define PCI_ADDR_DEV(a) (((a) >> 8) & 0x1Fu)
#define PCI_ADDR_FN(a)  ((a) & 0x7u)

// 32-bit port I/O. RazOS's arch io helpers only cover 8/16-bit (io_asm.asm
// has no inl/outl), so PCI config and UHCI both need these inline versions.
static inline uint32_t pci_inl(uint16_t port)
{
    uint32_t v;
    __asm__ volatile("inl %w1, %%eax" : "=a"(v) : "d"(port));
    return v;
}

static inline void pci_outl(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %%eax, %w1" :: "a"(value), "d"(port));
}

uint32_t pci_config_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg);
uint16_t pci_config_read16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg);
uint8_t  pci_config_read8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg);
void pci_config_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint32_t v);
void pci_config_write16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint16_t v);
void pci_config_write8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint8_t v);

// Scan buses 0..7, devices 0..31 (functions 0..7, stopping after fn0 for
// single-function devices). Returns PCI_ADDR(...) or PCI_NOT_FOUND.
uint32_t pci_find_device(uint16_t vendor, uint16_t device);

// classcode is the 24-bit value (base_class << 16 | subclass << 8 | prog_if)
// as read from config offset 0x0B..0x09. If the low byte is 0xFF only the
// top 16 bits (base+subclass) are matched.
uint32_t pci_find_class(uint32_t classcode);

// Set the I/O-space (bit0) and bus-master (bit2) enables in the PCI
// command register (0x04) for the device at packed addr.
void pci_enable_io_busmaster(uint32_t addr);
