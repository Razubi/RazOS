#include "framebuffer.h"
#include <arch/i686/io.h>
#include <arch/i686/vga_text.h>
#include <memory/paging.h>
#include <debug.h>

#define MODULE "FRAMEBUFFER"

// Bochs VBE DISPI interface (QEMU std VGA): index port 0x1CE, data port 0x1CF.
#define VBE_DISPI_IOPORT_INDEX    0x1CE
#define VBE_DISPI_IOPORT_DATA     0x1CF

#define VBE_DISPI_INDEX_ID        0x0
#define VBE_DISPI_INDEX_XRES      0x1
#define VBE_DISPI_INDEX_YRES      0x2
#define VBE_DISPI_INDEX_BPP       0x3
#define VBE_DISPI_INDEX_ENABLE    0x4
#define VBE_DISPI_INDEX_BANK      0x5
#define VBE_DISPI_INDEX_VIRT_WIDTH 0x6

#define VBE_DISPI_ID0             0xB0C0
#define VBE_DISPI_ID5             0xB0C5

#define VBE_DISPI_ENABLED         0x01
#define VBE_DISPI_LFB_ENABLED     0x40

// PCI config mechanism #1 (no shared PCI helper exists in the tree).
#define PCI_CONFIG_ADDRESS_PORT   0xCF8
#define PCI_CONFIG_DATA_PORT      0xCFC

#define PCI_VGA_VENDOR            0x1234 // Bochs/QEMU std VGA
#define PCI_VGA_DEVICE            0x1111
#define PCI_CLASS_DISPLAY         0x03

static int g_Probed = 0;
static int g_Active = 0;      // DISPI + LFB base found
static int g_ModeSet = 0;     // graphics mode programmed
static int g_FbW = 1024;      // active mode width (FB_MODE_* selects)
static int g_FbH = 768;       // active mode height
static int g_FbOwnerIdx = -1; // scheduler task index owning pointer events

void fb_set_owner(int taskIdx) { g_FbOwnerIdx = taskIdx; }
int fb_owner(void) { return g_FbOwnerIdx; }
static uint32_t g_LfbPhys = 0;
static volatile uint32_t* g_Fb = NULL; // identity-mapped view of g_LfbPhys

static void fb_outl(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

static uint32_t fb_inl(uint16_t port)
{
    uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static uint32_t pci_config_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg)
{
    uint32_t address = 0x80000000u
                     | ((uint32_t)bus << 16)
                     | ((uint32_t)dev << 11)
                     | ((uint32_t)fn << 8)
                     | (reg & 0xFCu);
    fb_outl(PCI_CONFIG_ADDRESS_PORT, address);
    return fb_inl(PCI_CONFIG_DATA_PORT);
}

static uint16_t dispi_read(uint16_t index)
{
    i686_outw(VBE_DISPI_IOPORT_INDEX, index);
    return i686_inw(VBE_DISPI_IOPORT_DATA);
}

static void dispi_write(uint16_t index, uint16_t value)
{
    i686_outw(VBE_DISPI_IOPORT_INDEX, index);
    i686_outw(VBE_DISPI_IOPORT_DATA, value);
}

// Locate the VGA function and read its BAR0 linear-framebuffer base.
// Caller has no other PCI helper, so scan bus 0 fn 0 for the Bochs/QEMU VGA
// (falling back to the first display-class device, then 00:02.0 per spec).
static uint32_t find_lfb_base(void)
{
    int fallbackDev = -1;

    for (int dev = 0; dev < 32; dev++)
    {
        uint32_t id = pci_config_read32(0, (uint8_t)dev, 0, 0x00);
        uint16_t vendor = (uint16_t)(id & 0xFFFF);
        uint16_t device = (uint16_t)(id >> 16);
        if (vendor == 0xFFFF)
            continue;

        uint32_t classReg = pci_config_read32(0, (uint8_t)dev, 0, 0x08);
        int isDisplay = ((classReg >> 24) & 0xFF) == PCI_CLASS_DISPLAY &&
                        ((classReg >> 16) & 0xFF) == 0x00;
        if (isDisplay && fallbackDev < 0)
            fallbackDev = dev;

        if (vendor == PCI_VGA_VENDOR && device == PCI_VGA_DEVICE)
        {
            uint32_t bar0 = pci_config_read32(0, (uint8_t)dev, 0, 0x10);
            uint32_t base = bar0 & 0xFFFFF000u;
            if ((bar0 & 0x1u) == 0 && base != 0) // memory BAR
                return base;
            log_warn(MODULE, "VGA at 00:%02x.0 BAR0=0x%x unusable", dev, bar0);
            return 0;
        }
    }

    if (fallbackDev >= 0)
    {
        uint32_t bar0 = pci_config_read32(0, (uint8_t)fallbackDev, 0, 0x10);
        uint32_t base = bar0 & 0xFFFFF000u;
        if ((bar0 & 0x1u) == 0 && base != 0)
            return base;
        log_warn(MODULE, "Display VGA at 00:%02x.0 BAR0=0x%x unusable", fallbackDev, bar0);
        return 0;
    }

    // Spec fallback: VGA is conventionally at bus 0 dev 2 fn 0.
    uint32_t bar0 = pci_config_read32(0, 2, 0, 0x10);
    uint32_t base = bar0 & 0xFFFFF000u;
    if ((bar0 & 0x1u) == 0 && base != 0)
        return base;
    return 0;
}

int fb_probe(void)
{
    if (g_Probed)
        return g_Active;

    g_Probed = 1;
    g_Active = 0;
    g_LfbPhys = 0;

    uint16_t id = dispi_read(VBE_DISPI_INDEX_ID);
    if (id < VBE_DISPI_ID0 || id > VBE_DISPI_ID5)
    {
        log_warn(MODULE, "No VBE DISPI (ID=0x%x); framebuffer inactive", id);
        return 0;
    }

    uint32_t base = find_lfb_base();
    if (base == 0)
    {
        log_warn(MODULE, "DISPI present (ID=0x%x) but no usable PCI BAR0 LFB", id);
        return 0;
    }

    g_LfbPhys = base;
    g_Active = 1;
    log_info(MODULE, "VBE DISPI ID=0x%x, LFB phys=0x%x", id, base);
    return 1;
}

int fb_is_active(void)
{
    return g_Active;
}

int fb_is_mode_set(void)
{
    return g_ModeSet;
}

// Identity-map the LFB pages into one page directory. The LFB sits outside
// the 32 MiB identity map, so map the page-aligned span containing
// [g_LfbPhys, g_LfbPhys + g_FbW*g_FbH*4) with virt == phys. Supervisor
// + present + writable only (never PAGE_USER): user tasks reach the
// framebuffer exclusively through fb_blit copies in the kernel.
static int fb_map_lfb_range_to(uint32_t pageDirectoryPhys, int useCurrentDir)
{
    uint32_t virtStart = g_LfbPhys & PAGE_MASK;
    uint32_t end = g_LfbPhys + (uint32_t)g_FbW * g_FbH * (FB_BPP / 8);
    if (end < g_LfbPhys)
        return -1;
    uint32_t size = (end - virtStart + PAGE_SIZE - 1) & PAGE_MASK;
    uint32_t flags = PAGE_PRESENT | PAGE_WRITABLE;

    if (useCurrentDir)
        return paging_map_range(virtStart, virtStart, size, flags);
    return paging_map_range_to(pageDirectoryPhys, virtStart, virtStart, size, flags);
}

int fb_enable(int mode)
{
    // mode -1: tear down graphics mode and restore the text console.
    if (mode == -1)
    {
        if (g_ModeSet)
        {
            dispi_write(VBE_DISPI_INDEX_ENABLE, 0);
            g_ModeSet = 0;
            g_FbOwnerIdx = -1;
            VGA_clrscr();
        }
        return 0;
    }
    if (!fb_probe())
        return -1;
    if (mode == FB_MODE_1280x720x32)
    {
        g_FbW = 1280;
        g_FbH = 720;
    }
    else if (mode == FB_MODE_1024x768x32)
    {
        g_FbW = 1024;
        g_FbH = 768;
    }
    else
    {
        log_warn(MODULE, "Unsupported framebuffer mode %d", mode);
        return -1;
    }

    // Map before programming the mode, into the master directory and the
    // current task's directory (paging_map_range targets the directory in
    // CR3; there is no public current-task-directory accessor). Mapping is
    // idempotent, so repeat calls also cover a new caller task.
    if (fb_map_lfb_range_to(paging_get_kernel_directory(), 0) != 0)
    {
        log_warn(MODULE, "Failed to map LFB in master page directory");
        return -1;
    }
    if (fb_map_lfb_range_to(0, 1) != 0)
    {
        log_warn(MODULE, "Failed to map LFB in current page directory");
        return -1;
    }
    g_Fb = (volatile uint32_t*)(uintptr_t)g_LfbPhys;

    dispi_write(VBE_DISPI_INDEX_XRES, g_FbW);
    dispi_write(VBE_DISPI_INDEX_YRES, g_FbH);
    dispi_write(VBE_DISPI_INDEX_BPP, FB_BPP);
    dispi_write(VBE_DISPI_INDEX_VIRT_WIDTH, g_FbW);
    dispi_write(VBE_DISPI_INDEX_BANK, 0);
    dispi_write(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED);

    if (dispi_read(VBE_DISPI_INDEX_XRES) != g_FbW ||
        dispi_read(VBE_DISPI_INDEX_YRES) != g_FbH ||
        dispi_read(VBE_DISPI_INDEX_BPP) != FB_BPP)
    {
        log_warn(MODULE, "DISPI mode readback mismatch; mode not set");
        g_ModeSet = 0;
        return -1;
    }

    g_ModeSet = 1;
    log_info(MODULE, "Framebuffer mode %dx%dx%d enabled at phys=0x%x",
             g_FbW, g_FbH, FB_BPP, g_LfbPhys);
    return 0;
}

int fb_info(SyscallFbInfo* out)
{
    if (out == NULL)
        return -1;

    fb_probe();

    out->width = g_Active ? g_FbW : 0;
    out->height = g_Active ? g_FbH : 0;
    out->pitch = g_Active ? g_FbW : 0;
    out->bpp = g_Active ? FB_BPP : 0;
    out->fb_active = g_Active;
    out->mode_set = g_ModeSet;
    return 0;
}

void fb_put_pixel(int x, int y, uint32_t color)
{
    if (!g_ModeSet || g_Fb == NULL)
        return;
    if (x < 0 || y < 0 || x >= g_FbW || y >= g_FbH)
        return;
    g_Fb[y * g_FbW + x] = color;
}

void fb_fill_rect(int x, int y, int w, int h, uint32_t color)
{
    if (!g_ModeSet || g_Fb == NULL || w <= 0 || h <= 0)
        return;

    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > g_FbW ? g_FbW : x + w;
    int y1 = y + h > g_FbH ? g_FbH : y + h;
    if (x1 <= x0 || y1 <= y0)
        return;

    for (int row = y0; row < y1; row++)
    {
        volatile uint32_t* line = &g_Fb[row * g_FbW + x0];
        for (int col = x0; col < x1; col++)
            line[col - x0] = color;
    }
}

int fb_blit(int x, int y, int w, int h, const uint32_t* pixels)
{
    if (!g_ModeSet || g_Fb == NULL || pixels == NULL || w <= 0 || h <= 0)
        return -1;

    // Clip against the screen, advancing into the source when x/y < 0.
    int srcX = 0;
    int srcY = 0;
    int dstX = x;
    int dstY = y;
    int copyW = w;
    int copyH = h;
    if (dstX < 0) { srcX = -dstX; copyW += dstX; dstX = 0; }
    if (dstY < 0) { srcY = -dstY; copyH += dstY; dstY = 0; }
    if (copyW <= 0 || copyH <= 0)
        return 0; // fully off-screen: nothing to do, not an error
    if (dstX + copyW > g_FbW) copyW = g_FbW - dstX;
    if (dstY + copyH > g_FbH) copyH = g_FbH - dstY;

    for (int row = 0; row < copyH; row++)
    {
        const uint32_t* src = pixels + (srcY + row) * w + srcX;
        volatile uint32_t* dst = &g_Fb[(dstY + row) * g_FbW + dstX];
        for (int col = 0; col < copyW; col++)
            dst[col] = src[col];
    }
    return 0;
}
