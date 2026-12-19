#include "ac97.h"
#include "pci.h"
#include <arch/i686/io.h>
#include <memory/pmm.h>
#include <memory/paging.h>
#include <debug.h>
#include <stdint.h>
#include <stddef.h>

#define MODULE "AC97"

// PCI class: multimedia (0x04) / audio (0x01) / prog-if 0x00 (AC'97)
#define AC97_CLASS 0x040100u

// NAM (mixer) registers (BAR0, I/O space)
#define NAM_RESET          0x00
#define NAM_MASTER_VOL     0x02
#define NAM_PCM_OUT_VOL    0x18
#define NAM_EXT_AUDIO_ID   0x28
#define NAM_EXT_AUDIO_CTRL 0x2A
#define NAM_FRONT_DAC_RATE 0x2C

// NABM (bus master) registers (BAR1, I/O space) - PCM out channel
#define NABM_PO_BDBAR      0x10  // u32 phys addr of BDL
#define NABM_PO_CIV        0x14  // u8 current index value
#define NABM_PO_LVI        0x15  // u8 last valid index
#define NABM_PO_SR         0x16  // u16 status
#define NABM_PO_PICB       0x18  // u16 position in current buffer (samples left)
#define NABM_PO_CR         0x1B  // u8 control
#define NABM_GLOB_CNT      0x2C  // u32 global control
#define NABM_GLOB_STA      0x30  // u32 global status

// PO_SR bits
#define PO_SR_DCH   (1u << 0)  // DMA controller halted
#define PO_SR_CELV  (1u << 1)  // current equals last valid
#define PO_SR_LVBCI (1u << 2)  // last valid buffer completion interrupt
#define PO_SR_BCIS  (1u << 3)  // buffer completion interrupt status
#define PO_SR_FIFOE (1u << 4)  // FIFO error
// w1c mask
#define PO_SR_W1C   (PO_SR_LVBCI | PO_SR_BCIS | PO_SR_FIFOE)

// PO_CR bits
#define PO_CR_RPBM  (1u << 0)  // run/pause bus master
#define PO_CR_RR    (1u << 1)  // reset registers (self-clearing)
#define PO_CR_LVBIE (1u << 2)  // LV buf interrupt enable
#define PO_CR_FEIE  (1u << 3)  // FIFO error interrupt enable
#define PO_CR_IOCE  (1u << 4)  // interrupt on completion enable

#define BDL_ENTRIES 32

typedef struct {
    uint32_t addr;   // physical address of buffer
    uint16_t samples; // number of 16-bit samples (not bytes)
    uint16_t control; // bit 15 IOC, bit 14 BUP
} __attribute__((packed)) Ac97BDLEntry;

static uint16_t g_nam = 0;   // BAR0 (mixer)
static uint16_t g_nabm = 0;  // BAR1 (bus master)
static int g_ac97_ready = 0;

// One physical page for the BDL (32 entries * 8 bytes = 256 bytes) and
// one page for the audio data buffer.
static Ac97BDLEntry* g_bdl = NULL;
static uint8_t* g_buf = NULL;
static uint32_t g_buf_phys = 0;
static uint32_t g_bdl_phys = 0;
#define AC97_BUF_SIZE 4096u

static inline void nam_write(uint16_t reg, uint16_t val) { i686_outw(g_nam + reg, val); }
static inline uint16_t nam_read(uint16_t reg) { return i686_inw(g_nam + reg); }
static inline void nabm_write8(uint16_t reg, uint8_t val) { i686_outb(g_nabm + reg, val); }
static inline uint8_t nabm_read8(uint16_t reg) { return i686_inb(g_nabm + reg); }
static inline void nabm_write16(uint16_t reg, uint16_t val) { i686_outw(g_nabm + reg, val); }
static inline uint16_t nabm_read16(uint16_t reg) { return i686_inw(g_nabm + reg); }
static inline void nabm_write32(uint16_t reg, uint32_t val) { pci_outl(g_nabm + reg, val); }
static inline uint32_t nabm_read32(uint16_t reg) { return pci_inl(g_nabm + reg); }

static void io_delay(void) { i686_outb(0x80, 0); }

int ac97_is_available(void) { return g_ac97_ready; }

int ac97_initialize(void)
{
    uint32_t dev = pci_find_class(AC97_CLASS);
    if (dev == PCI_NOT_FOUND)
    {
        log_info(MODULE, "no AC'97 controller found");
        return -1;
    }

    uint8_t bus = (uint8_t)PCI_ADDR_BUS(dev);
    uint8_t slot = (uint8_t)PCI_ADDR_DEV(dev);
    uint8_t fn = (uint8_t)PCI_ADDR_FN(dev);

    // Enable I/O space + bus mastering.
    uint16_t cmd = pci_config_read16(bus, slot, fn, 0x04);
    cmd |= 0x0005; // IO space + bus master
    cmd &= ~(1u << 10); // clear interrupt disable
    pci_config_write16(bus, slot, fn, 0x04, cmd);

    uint32_t bar0 = pci_config_read32(bus, slot, fn, 0x10);
    uint32_t bar1 = pci_config_read32(bus, slot, fn, 0x14);
    g_nam = (uint16_t)(bar0 & ~0x3u);   // I/O BAR
    g_nabm = (uint16_t)(bar1 & ~0x3u);  // I/O BAR
    if (g_nam == 0 || g_nabm == 0)
    {
        log_warn(MODULE, "invalid BARs");
        return -1;
    }

    // Reset mixer
    nam_write(NAM_RESET, 0xFFFF);
    for (volatile int i = 0; i < 100000; i++) io_delay();

    // Unmute + set volume (0x0000 = max, 0x8000 = mute). 0x0808 is a sane level.
    nam_write(NAM_MASTER_VOL, 0x0808);
    nam_write(NAM_PCM_OUT_VOL, 0x0808);

    // Set sample rate to 48kHz (if variable rate supported, enable it)
    uint16_t ext = nam_read(NAM_EXT_AUDIO_ID);
    if (ext & 0x0001) // VRA
    {
        uint16_t ctrl = nam_read(NAM_EXT_AUDIO_CTRL);
        nam_write(NAM_EXT_AUDIO_CTRL, ctrl | 0x0001);
        nam_write(NAM_FRONT_DAC_RATE, 48000);
    }

    // Allocate one physical frame for BDL and one for the audio buffer.
    // Identity-mapped kernel can use phys as virt.
    g_bdl_phys = pmm_alloc_frame();
    g_buf_phys = pmm_alloc_frame();
    if (g_bdl_phys == 0 || g_buf_phys == 0)
    {
        log_warn(MODULE, "out of frames");
        return -1;
    }
    // Ensure the frames are mapped (identity map covers low mem; pmm may return >16M
    // but within identity-mapped 64M - map just in case).
    paging_map_range(g_bdl_phys & ~0xFFFu, g_bdl_phys & ~0xFFFu, PAGE_SIZE, PAGE_PRESENT | PAGE_WRITABLE);
    paging_map_range(g_buf_phys & ~0xFFFu, g_buf_phys & ~0xFFFu, PAGE_SIZE, PAGE_PRESENT | PAGE_WRITABLE);

    g_bdl = (Ac97BDLEntry*)(uintptr_t)g_bdl_phys;
    g_buf = (uint8_t*)(uintptr_t)g_buf_phys;
    for (uint32_t i = 0; i < PAGE_SIZE; i++) ((uint8_t*)g_bdl)[i] = 0;
    for (uint32_t i = 0; i < PAGE_SIZE; i++) g_buf[i] = 0;

    // Reset PCM out channel
    nabm_write8(NABM_PO_CR, PO_CR_RR);
    for (int i = 0; i < 100000; i++)
    {
        if ((nabm_read8(NABM_PO_CR) & PO_CR_RR) == 0) break;
        io_delay();
    }

    // Program BDL base
    nabm_write32(NABM_PO_BDBAR, g_bdl_phys);

    // Clear status bits
    nabm_write16(NABM_PO_SR, PO_SR_W1C);

    g_ac97_ready = 1;
    log_info(MODULE, "AC'97 ready (nam=0x%x nabm=0x%x)", g_nam, g_nabm);
    return 0;
}

static void ac97_reset_channel(void)
{
    nabm_write8(NABM_PO_CR, 0);
    nabm_write8(NABM_PO_CR, PO_CR_RR);
    for (int i = 0; i < 100000; i++)
    {
        if ((nabm_read8(NABM_PO_CR) & PO_CR_RR) == 0) break;
        io_delay();
    }
    nabm_write32(NABM_PO_BDBAR, g_bdl_phys);
    nabm_write16(NABM_PO_SR, PO_SR_W1C);
}

int ac97_play(const void* data, uint32_t bytes)
{
    if (!g_ac97_ready || data == NULL || bytes == 0)
        return -1;

    const uint8_t* p = (const uint8_t*)data;
    uint32_t remaining = bytes;
    uint32_t total = 0;

    while (remaining > 0)
    {
        uint32_t chunk = remaining > AC97_BUF_SIZE ? AC97_BUF_SIZE : remaining;
        // copy to DMA buffer
        for (uint32_t i = 0; i < chunk; i++) g_buf[i] = p[i];
        // zero-fill tail to keep stereo frame alignment
        for (uint32_t i = chunk; i < AC97_BUF_SIZE && i < chunk + 4; i++) g_buf[i] = 0;

        // One descriptor pointing to our buffer. samples = 16-bit words.
        g_bdl[0].addr = g_buf_phys;
        g_bdl[0].samples = (uint16_t)(chunk / 2);
        g_bdl[0].control = 0x8000; // IOC

        // Stop/reset channel for a clean start
        ac97_reset_channel();

        nabm_write32(NABM_PO_BDBAR, g_bdl_phys);
        nabm_write8(NABM_PO_CIV, 0);
        nabm_write8(NABM_PO_LVI, 0); // one descriptor (index 0)

        // Start
        nabm_write8(NABM_PO_CR, PO_CR_RPBM | PO_CR_IOCE | PO_CR_LVBIE | PO_CR_FEIE);

        // Poll for completion (CIV becomes 1 / CELV / DCH or IOC status)
        for (int spin = 0; spin < 2000000; spin++)
        {
            uint16_t sr = nabm_read16(NABM_PO_SR);
            if (sr & (PO_SR_LVBCI | PO_SR_CELV | PO_SR_DCH))
            {
                nabm_write16(NABM_PO_SR, PO_SR_W1C);
                break;
            }
            if (sr & PO_SR_FIFOE)
            {
                nabm_write16(NABM_PO_SR, PO_SR_W1C);
                break;
            }
            io_delay();
        }

        // Stop
        nabm_write8(NABM_PO_CR, 0);

        p += chunk;
        remaining -= chunk;
        total += chunk;
    }

    return (int)total;
}
