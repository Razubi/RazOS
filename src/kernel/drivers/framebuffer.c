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
static uint32_t g_MappedCr3 = 0; // CR3 whose PD already has the LFB mapped

void fb_set_owner(int taskIdx) { g_FbOwnerIdx = taskIdx; }
int fb_owner(void) { return g_FbOwnerIdx; }
static uint32_t g_LfbPhys = 0;
static volatile uint32_t* g_Fb = NULL; // identity-mapped view of g_LfbPhys

// 8x16 VGA font copied out of plane 2 while the text mode is still active.
// Layout matches VGA text memory: glyph c row r at g_Font[c * 32 + r].
static uint8_t g_Font[256 * 32];
static int g_FontLoaded = 0;

// Standard VGA 16-color palette as 0x00RRGGBB.
static const uint32_t kPalette[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA,
    0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
    0x555555, 0x5555FF, 0x55FF55, 0x55FFFF,
    0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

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
    // PAGE_MMIO is a software flag: it prevents address-space teardown from
    // treating the device's frames as PMM-owned RAM and freeing them.
    uint32_t flags = PAGE_PRESENT | PAGE_WRITABLE | PAGE_MMIO;

    if (useCurrentDir)
        return paging_map_range(virtStart, virtStart, size, flags);
    return paging_map_range_to(pageDirectoryPhys, virtStart, virtStart, size, flags);
}

// New tasks' page directories clone only the first 8 master PDEs, so a
// task spawned after fb_enable (e.g. fbtest spawned by the shell) has no
// LFB mapping and faults on blit. Ensure the current directory (CR3) is
// mapped, once per directory (cached by CR3 value; mapping is idempotent).
static void fb_ensure_current_mapped(void)
{
    uint32_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    if (cr3 == g_MappedCr3 && g_MappedCr3 != 0)
        return;
    if (fb_map_lfb_range_to(0, 1) == 0)
        g_MappedCr3 = cr3;
}

// Invalidate the text-presentation shadow (defined with the renderer below):
// after a mode change the framebuffer content is stale, so the next present
// must repaint every cell.
static void fb_text_shadow_invalidate(void);

// Copy the 8x16 character generator out of VGA plane 2. Must run while the
// adapter is still in text mode (the font lives in the text-mode plane); the
// registers touched here are restored afterwards so text output is unaffected.
static void fb_load_vga_font(void)
{
    if (g_FontLoaded)
        return;

    // Sequencer: memory mode (chain4 off, odd/even off), then map plane 2.
    i686_outb(0x3C4, 0x04);
    i686_outb(0x3C5, 0x06);
    i686_outb(0x3C4, 0x02);
    i686_outb(0x3C5, 0x04);
    // Graphics controller: read map select = plane 2, read mode 0, A0000 mapping.
    i686_outb(0x3CE, 0x04);
    i686_outb(0x3CF, 0x02);
    i686_outb(0x3CE, 0x05);
    i686_outb(0x3CF, 0x00);
    i686_outb(0x3CE, 0x06);
    i686_outb(0x3CF, 0x00);

    for (int i = 0; i < (int)sizeof(g_Font); i++)
        g_Font[i] = ((volatile uint8_t*)0xA0000)[i];

    // Restore text-mode defaults (odd/even, all planes, map at B8000).
    i686_outb(0x3C4, 0x04);
    i686_outb(0x3C5, 0x03);
    i686_outb(0x3C4, 0x02);
    i686_outb(0x3C5, 0x0F);
    i686_outb(0x3CE, 0x04);
    i686_outb(0x3CF, 0x00);
    i686_outb(0x3CE, 0x06);
    i686_outb(0x3CF, 0x0E);

    g_FontLoaded = 1;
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
            g_MappedCr3 = 0;
            fb_text_shadow_invalidate();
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

    // Grab the text-mode font before the DISPI mode switch hides it.
    fb_load_vga_font();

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
    fb_text_shadow_invalidate();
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

int fb_map_user(SyscallFbMap* out)
{
    if (out == NULL || !g_ModeSet || g_LfbPhys == 0)
        return -1;

    uint32_t virtStart = g_LfbPhys & PAGE_MASK;
    uint32_t end = g_LfbPhys + (uint32_t)g_FbW * g_FbH * (FB_BPP / 8);
    if (end < g_LfbPhys)
        return -1;
    uint32_t size = (end - virtStart + PAGE_SIZE - 1) & PAGE_MASK;
    uint32_t flags = PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER | PAGE_MMIO;

    // Map into the calling task's current page directory as user-accessible.
    // Identity-mapped (virt == phys) to match the kernel's own view.
    if (paging_map_range(virtStart, virtStart, size, flags) != 0)
        return -1;

    out->addr = g_LfbPhys;
    out->size = size;
    out->width = (uint32_t)g_FbW;
    out->height = (uint32_t)g_FbH;
    out->pitch = (uint32_t)g_FbW * (FB_BPP / 8);
    out->bpp = FB_BPP;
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

    int64_t x0 = x;
    int64_t y0 = y;
    int64_t x1 = (int64_t)x + w;
    int64_t y1 = (int64_t)y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g_FbW) x1 = g_FbW;
    if (y1 > g_FbH) y1 = g_FbH;
    if (x1 <= x0 || y1 <= y0)
        return;

    for (int row = (int)y0; row < (int)y1; row++)
    {
        volatile uint32_t* line = &g_Fb[row * g_FbW + (int)x0];
        for (int col = (int)x0; col < (int)x1; col++)
            line[col - (int)x0] = color;
    }
}

int fb_blit(int x, int y, int w, int h, const uint32_t* pixels)
{
    if (!g_ModeSet || g_Fb == NULL || pixels == NULL || w <= 0 || h <= 0)
        return -1;
    fb_ensure_current_mapped();

    // Clip against the screen in 64-bit (signed 32-bit dst+size can
    // overflow for extreme caller-supplied coordinates), advancing into
    // the source when x/y < 0. Narrow only after clipping.
    int64_t srcX64 = 0, srcY64 = 0;
    int64_t dstX64 = x, dstY64 = y;
    int64_t copyW64 = w, copyH64 = h;
    if (dstX64 < 0) { srcX64 = -dstX64; copyW64 += dstX64; dstX64 = 0; }
    if (dstY64 < 0) { srcY64 = -dstY64; copyH64 += dstY64; dstY64 = 0; }
    if (copyW64 <= 0 || copyH64 <= 0 || dstX64 >= g_FbW || dstY64 >= g_FbH)
        return 0; // fully off-screen: nothing to do, not an error
    if (dstX64 + copyW64 > g_FbW) copyW64 = g_FbW - dstX64;
    if (dstY64 + copyH64 > g_FbH) copyH64 = g_FbH - dstY64;

    int srcX = (int)srcX64;
    int srcY = (int)srcY64;
    int dstX = (int)dstX64;
    int dstY = (int)dstY64;
    int copyW = (int)copyW64;
    int copyH = (int)copyH64;

    for (int row = 0; row < copyH; row++)
    {
        const uint32_t* src = pixels + (srcY + row) * w + srcX;
        volatile uint32_t* dst = &g_Fb[(dstY + row) * g_FbW + dstX];
        for (int col = 0; col < copyW; col++)
            dst[col] = src[col];
    }
    return 0;
}

// Render a cols x rows grid of VGA text cells into the framebuffer using the
// saved 8x16 font, each cell scaled by `scale` pixels per font pixel. The
// cursor cell (when visible) is drawn with foreground/background swapped.
//
// A shadow copy of the last presented grid makes repeat frames cheap: only
// cells whose effective content changed are redrawn (a full 1280x720 repaint
// is ~920k pixel writes, far too slow to do on every frame under emulation).
static unsigned short g_TextShadow[2048];
static int g_TextShadowValid = 0;
static int g_TextShadowCols = 0;
static int g_TextShadowRows = 0;
static int g_TextShadowScale = 0;

static void fb_text_shadow_invalidate(void)
{
    g_TextShadowValid = 0;
}

static void fb_draw_cell(int r, int c, unsigned short cell, int scale)
{
    unsigned char ch = (unsigned char)(cell & 0xFF);
    unsigned char attr = (unsigned char)(cell >> 8);
    uint32_t fg = kPalette[attr & 0x0F];
    uint32_t bg = kPalette[(attr >> 4) & 0x0F];
    int x0 = c * 8 * scale;

    for (int gy = 0; gy < 16; gy++)
    {
        uint8_t bits = g_Font[ch * 32 + gy];
        for (int sy = 0; sy < scale; sy++)
        {
            int py = (r * 16 + gy) * scale + sy;
            if (py >= g_FbH)
                continue;
            volatile uint32_t* line = &g_Fb[py * g_FbW];
            for (int gx = 0; gx < 8; gx++)
            {
                uint32_t color = (bits & (0x80 >> gx)) ? fg : bg;
                int px = x0 + gx * scale;
                for (int sx = 0; sx < scale; sx++)
                {
                    if (px + sx < g_FbW)
                        line[px + sx] = color;
                }
            }
        }
    }
}

int fb_present_text(const unsigned short* cells, int cols, int rows, int scale,
                    int cursor_x, int cursor_y, int cursor_visible)
{
    if (!g_ModeSet || g_Fb == NULL || cells == NULL)
        return -1;
    if (cols <= 0 || rows <= 0 || cols > 256 || rows > 256 || !g_FontLoaded)
        return -1;
    fb_ensure_current_mapped();
    if (scale < 1)
        scale = 1;
    if (scale > 8)
        scale = 8;

    if ((int64_t)cols * (int64_t)rows >
        (int64_t)(sizeof(g_TextShadow) / sizeof(g_TextShadow[0])))
        return -1;
    int total = cols * rows; // bounded above, cannot overflow

    int full = !g_TextShadowValid || g_TextShadowCols != cols ||
               g_TextShadowRows != rows || g_TextShadowScale != scale;

    for (int r = 0; r < rows; r++)
    {
        for (int c = 0; c < cols; c++)
        {
            unsigned short cell = cells[r * cols + c];
            if (cursor_visible && c == cursor_x && r == cursor_y)
            {
                unsigned char attr = (unsigned char)(cell >> 8);
                unsigned char swapped = (unsigned char)(((attr & 0x0F) << 4) | ((attr >> 4) & 0x0F));
                cell = (unsigned short)((cell & 0xFF) | ((unsigned short)swapped << 8));
            }
            int idx = r * cols + c;
            if (full || g_TextShadow[idx] != cell)
            {
                g_TextShadow[idx] = cell;
                fb_draw_cell(r, c, cell, scale);
            }
        }
    }

    g_TextShadowValid = 1;
    g_TextShadowCols = cols;
    g_TextShadowRows = rows;
    g_TextShadowScale = scale;
    return 0;
}

int fb_get_font(uint8_t* out)
{
    if (out == NULL || !g_FontLoaded)
        return -1;
    for (int i = 0; i < (int)sizeof(g_Font); i++)
        out[i] = g_Font[i];
    return 0;
}
