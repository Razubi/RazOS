#include "usb.h"
#include "pci.h"
#include <arch/i686/io.h>
#include <debug.h>
#include <stdint.h>

#define MODULE "USB"

// ---------------------------------------------------------------------------
// UHCI host-controller registers (I/O space, offsets from BAR4 base).
// NOTE: Intel UHCI spec layout -- USBCMD is at 0x00 (HCRESET = bit2 there,
// CONFIGURE_FLAG = bit6), FLBASEADD is a 32-bit register at 0x08. (The
// 0x04/0x20 offsets sometimes quoted are the PCI config command register /
// a different controller's register block, not UHCI I/O space.)
#define UHCI_USBCMD     0x00u // 16-bit R/W
#define UHCI_USBSTS     0x02u // 16-bit R/WC
#define UHCI_USBINTR    0x04u // 16-bit R/W
#define UHCI_FRNUM      0x06u // 16-bit R/W
#define UHCI_FLBASEADD  0x08u // 32-bit R/W
#define UHCI_SOFMOD     0x0Cu // 8-bit R/W
#define UHCI_PORTSC1    0x10u // 16-bit R/W
#define UHCI_PORTSC2    0x12u // 16-bit R/W

#define USBCMD_RS        0x0001u // run/stop
#define USBCMD_HCRESET   0x0002u // bit1 per Intel UHCI spec / QEMU uhci-regs.h (bit2 is GRESET)
#define USBCMD_CF        0x0040u // configure flag

#define PORTSC_CONNECT   0x0001u
#define PORTSC_ENABLED   0x0004u
#define PORTSC_POWER     0x0100u
#define PORTSC_RESET     0x0200u

// Link-pointer bits (frame list, QH links, TD links share this encoding).
#define LINK_TERMINATE   0x00000001u
#define LINK_QH          0x00000002u
#define LINK_DEPTH_FIRST 0x00000004u

// TD status (ctrl) word, per Intel UHCI spec / QEMU uhci-regs.h:
//   bits10:0 actual length, bits18:22 CRC-TO/NAK/babble/data-buffer/stall,
//   bit23 active, bit24 IOC, bit25 IOS, bits28:27 error count, bit29 SPD.
#define TD_ACTIVE        (1u << 23)
#define TD_ERROR_BITS    ((1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 22))
#define TD_ECOUNT_2      (2u << 27)

// TD token word builder.
#define TD_TOKEN(pid, addr, ep, toggle, maxlen)                             \
    ((uint32_t)(pid) | ((uint32_t)(addr) << 8) | ((uint32_t)(ep) << 15) |   \
     ((uint32_t)(toggle) << 19) | (((uint32_t)(maxlen) & 0x7FFu) << 21))

#define PID_OUT   0xE1u
#define PID_IN    0x69u
#define PID_SETUP 0x2Du

typedef struct
{
    uint32_t link;   // next TD (or terminate)
    uint32_t status; // byte count | errors | active
    uint32_t token;
    uint32_t buffer; // physical buffer address
} __attribute__((aligned(16))) uhci_td_t;

typedef struct
{
    uint32_t horiz; // next QH (or terminate)
    uint32_t vert;  // first TD / element pointer (or terminate)
    uint32_t token; // unused by hardware
    uint32_t buffer;
} __attribute__((aligned(16))) uhci_qh_t;

// Static descriptor pools in BSS. RazOS identity-maps the low 32 MiB, and
// the kernel image lives there, so virtual address == physical address and
// these pointers can be handed to the HC directly. No allocator assumed.
static uhci_td_t g_Tds[32] __attribute__((aligned(16)));
static uhci_qh_t g_Qhs[8] __attribute__((aligned(16)));
static uint32_t g_FrameList[1024] __attribute__((aligned(4096)));
static uhci_qh_t* g_DummyQh; // everything in the frame list while idle
static uint8_t g_SetupPacket[8] __attribute__((aligned(16)));
static uint8_t g_DataBuf[64] __attribute__((aligned(16)));

static uint16_t g_IoBase = 0;
static int g_Initialized = 0;

static uint32_t phys(const void* p)
{
    return (uint32_t)(uintptr_t)p;
}

static void mem_clear(void* p, uint32_t n)
{
    uint8_t* b = (uint8_t*)p;
    for (uint32_t i = 0; i < n; i++)
        b[i] = 0;
}

// Bounded busy delay. i686_iowait() is ~1us-ish port 0x80 write; counts here
// are deliberately generous-but-finite so a dead controller cannot hang boot.
static void delay_loops(uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        i686_iowait();
}

static uint16_t rd16(uint32_t off) { return i686_inw((uint16_t)(g_IoBase + off)); }
static void wr16(uint32_t off, uint16_t v) { i686_outw((uint16_t)(g_IoBase + off), v); }
static void wr32(uint32_t off, uint32_t v) { pci_outl((uint16_t)(g_IoBase + off), v); }

// ---------------------------------------------------------------------------
// One control transfer against device `devAddr` (endpoint 0). Returns 1 on
// success, 0 on timeout/error (already logged with stage context by caller).
static int uhci_control_transfer(uint8_t devAddr, uint8_t reqType, uint8_t req,
                                 uint16_t wValue, uint16_t wIndex, uint16_t wLength,
                                 uint8_t* dataIn, uint16_t maxPacket)
{
    uhci_qh_t* qh = &g_Qhs[0];
    uhci_td_t* tdSetup = &g_Tds[0];
    uhci_td_t* tdData = &g_Tds[1];
    uhci_td_t* tdStatus = &g_Tds[16]; // dedicated slot after data TDs 1..15

    mem_clear(qh, sizeof(*qh));
    mem_clear(g_Tds, sizeof(g_Tds[0]) * 17);

    qh->horiz = LINK_TERMINATE;
    qh->vert = phys(tdSetup); // Q=0: points at a TD
    qh->token = 0;
    qh->buffer = 0;

    // SETUP packet (8 bytes, little-endian USB wire order).
    g_SetupPacket[0] = reqType;
    g_SetupPacket[1] = req;
    g_SetupPacket[2] = (uint8_t)(wValue & 0xFF);
    g_SetupPacket[3] = (uint8_t)(wValue >> 8);
    g_SetupPacket[4] = (uint8_t)(wIndex & 0xFF);
    g_SetupPacket[5] = (uint8_t)(wIndex >> 8);
    g_SetupPacket[6] = (uint8_t)(wLength & 0xFF);
    g_SetupPacket[7] = (uint8_t)(wLength >> 8);

    tdSetup->link = LINK_TERMINATE;
    tdSetup->status = TD_ACTIVE | TD_ECOUNT_2;
    tdSetup->token = TD_TOKEN(PID_SETUP, devAddr, 0, 0, 7); // 8 bytes
    tdSetup->buffer = phys(g_SetupPacket);

    uhci_td_t* last = tdSetup;
    int hasDataIn = (wLength > 0) && (reqType & 0x80u) && dataIn != NULL;

    if (hasDataIn)
    {
        // One IN TD per endpoint max-packet chunk (first data toggle is 1,
        // then alternating). A single TD longer than maxPacketSize0 makes
        // devices short-packet/error the transfer.
        if (maxPacket == 0 || maxPacket > 64)
            maxPacket = 8;
        int toggle = 1;
        uint16_t done = 0;
        int tdIdx = 1;
        while (done < wLength && tdIdx < 16)
        {
            uhci_td_t* td = &g_Tds[tdIdx];
            uint16_t chunk = wLength - done;
            if (chunk > maxPacket)
                chunk = maxPacket;
            td->link = LINK_TERMINATE; // patched below as chain grows
            td->status = TD_ACTIVE | TD_ECOUNT_2;
            td->token = TD_TOKEN(PID_IN, devAddr, 0, toggle, (uint32_t)chunk - 1u);
            td->buffer = phys(dataIn + done);
            last->link = phys(td) | LINK_DEPTH_FIRST;
            last = td;
            done = (uint16_t)(done + chunk);
            toggle ^= 1;
            tdIdx++;
        }
        (void)tdData;
    }

    // STATUS stage: OUT (zero length) for control reads, IN for writes/no-data.
    uint8_t statusPid = hasDataIn ? PID_OUT : PID_IN;
    tdStatus->link = LINK_TERMINATE;
    tdStatus->status = TD_ACTIVE | TD_ECOUNT_2;
    tdStatus->token = TD_TOKEN(statusPid, devAddr, 0, 1, 0x7FFu); // zero-length
    tdStatus->buffer = phys(g_DataBuf);
    last->link = phys(tdStatus) | LINK_DEPTH_FIRST;
    last = tdStatus;

    // Point every frame at this QH, wait for the last TD to retire.
    for (uint32_t i = 0; i < 1024; i++)
        g_FrameList[i] = phys(qh) | LINK_QH;

    int ok = 0;
    uint32_t status = 0;
    for (uint32_t spins = 0; spins < 2000000u; spins++)
    {
        status = last->status;
        if (!(status & TD_ACTIVE))
        {
            ok = ((status & TD_ERROR_BITS) == 0);
            break;
        }
        if ((spins & 0x3FFu) == 0)
            i686_iowait();
    }

    // Park the schedule on the dummy QH before touching the chain again, so
    // the HC can never re-walk a half-torn-down transfer.
    for (uint32_t i = 0; i < 1024; i++)
        g_FrameList[i] = phys(g_DummyQh) | LINK_QH;
    qh->vert = LINK_TERMINATE;

    if (!ok)
        log_warn(MODULE, "control transfer req=0x%x dev=%u timed out/error (raw status 0x%x)",
                 req, devAddr, status);
    return ok;
}

// ---------------------------------------------------------------------------
static int find_uhci(uint32_t* addrOut, uint16_t* vendorOut, uint16_t* deviceOut)
{
    // QEMU pc/PIIX3 UHCI first, any UHCI-class controller second.
    uint32_t a = pci_find_device(0x8086u, 0x7020u);
    if (a == PCI_NOT_FOUND)
        a = pci_find_class(0x0C0300u); // base 0x0C, subclass 0x03, prog-if 0x00 (UHCI)
    if (a == PCI_NOT_FOUND)
        return 0;

    uint8_t bus = (uint8_t)PCI_ADDR_BUS(a);
    uint8_t dev = (uint8_t)PCI_ADDR_DEV(a);
    uint8_t fn  = (uint8_t)PCI_ADDR_FN(a);
    *vendorOut = pci_config_read16(bus, dev, fn, 0x00);
    *deviceOut = pci_config_read16(bus, dev, fn, 0x02);
    *addrOut = a;
    return 1;
}

static int reset_and_power_port(uint32_t portOff, uint32_t portNum)
{
    uint16_t v = rd16(portOff);
    log_info(MODULE, "port %u initial PORTSC=0x%x connect=%u enabled=%u",
             portNum, v, (v & PORTSC_CONNECT) ? 1 : 0, (v & PORTSC_ENABLED) ? 1 : 0);
    if (!(v & PORTSC_CONNECT))
        return 0;

    // Power on, then assert reset for a bounded delay, then de-assert.
    wr16(portOff, (uint16_t)(v | PORTSC_POWER));
    delay_loops(5000);
    v = rd16(portOff);
    wr16(portOff, (uint16_t)((v | PORTSC_POWER | PORTSC_RESET) & ~(uint16_t)0x001Eu));
    delay_loops(60000); // >=50ms reset signalling (bounded)
    v = rd16(portOff);
    // De-assert reset and explicitly enable the port: real HCs auto-enable
    // after reset, but QEMU's UHCI model only sets ENABLE from a guest
    // write (uhci_port_write), and its frame processor skips disabled ports.
    wr16(portOff, (uint16_t)((v | PORTSC_POWER | PORTSC_ENABLED) & ~(uint16_t)PORTSC_RESET));
    delay_loops(20000);

    for (uint32_t spins = 0; spins < 100000u; spins++)
    {
        v = rd16(portOff);
        if (!(v & PORTSC_RESET))
            break;
        i686_iowait();
    }
    if (v & PORTSC_RESET)
    {
        log_warn(MODULE, "port %u reset did not clear (PORTSC=0x%x)", portNum, v);
        return 0;
    }
    if (!(v & PORTSC_CONNECT) || !(v & PORTSC_ENABLED))
    {
        log_warn(MODULE, "port %u not enabled after reset (PORTSC=0x%x connect=%u)",
                 portNum, v, (v & PORTSC_CONNECT) ? 1 : 0);
        return 0;
    }
    log_info(MODULE, "port %u reset ok, device connected+enabled (PORTSC=0x%x)", portNum, v);
    return 1;
}

void usb_initialize(void)
{
    if (g_Initialized)
        return;
    g_Initialized = 1;

    uint32_t addr;
    uint16_t vendor, device;
    if (!find_uhci(&addr, &vendor, &device))
    {
        log_info(MODULE, "no UHCI controller found (8086:7020 nor class 0x0C0300); skipping");
        return;
    }

    uint8_t bus = (uint8_t)PCI_ADDR_BUS(addr);
    uint8_t dev = (uint8_t)PCI_ADDR_DEV(addr);
    uint8_t fn  = (uint8_t)PCI_ADDR_FN(addr);
    uint32_t classrev = pci_config_read32(bus, dev, fn, 0x08);
    uint32_t bar4 = pci_config_read32(bus, dev, fn, 0x20); // BAR4
    log_info(MODULE, "found UHCI at %x:%x.%u vendor=0x%x device=0x%x class=0x%x BAR0=0x%x BAR4=0x%x",
             bus, dev, fn, vendor, device, classrev >> 8,
             pci_config_read32(bus, dev, fn, 0x10), bar4);

    if ((bar4 & 1u) == 0)
    {
        log_warn(MODULE, "BAR4 is memory-mapped (0x%x); UHCI I/O BAR expected, giving up", bar4);
        return;
    }
    g_IoBase = (uint16_t)(bar4 & ~0x3u); // I/O BAR: mask flag/reserved low bits
    if (g_IoBase == 0)
    {
        log_warn(MODULE, "BAR4 I/O base is zero; giving up");
        return;
    }

    pci_enable_io_busmaster(addr);

    wr16(UHCI_USBINTR, 0); // interrupts off: everything below is polled
    wr16(UHCI_USBCMD, (uint16_t)USBCMD_HCRESET);
    int resetCleared = 0;
    for (uint32_t spins = 0; spins < 100000u; spins++)
    {
        if (!(rd16(UHCI_USBCMD) & USBCMD_HCRESET))
        {
            resetCleared = 1;
            break;
        }
        i686_iowait();
    }
    if (!resetCleared)
    {
        log_warn(MODULE, "HCRESET did not clear; HC may be absent, giving up");
        return;
    }
    log_info(MODULE, "HCRESET done, io base 0x%x", g_IoBase);

    // Descriptors / frame list.
    mem_clear(g_Tds, sizeof(g_Tds));
    mem_clear(g_Qhs, sizeof(g_Qhs));
    mem_clear(g_FrameList, sizeof(g_FrameList));
    g_DummyQh = &g_Qhs[7];
    g_DummyQh->horiz = LINK_TERMINATE;
    g_DummyQh->vert = LINK_TERMINATE;
    for (uint32_t i = 0; i < 1024; i++)
        g_FrameList[i] = phys(g_DummyQh) | LINK_QH;

    wr16(UHCI_FRNUM, 0);
    wr16(UHCI_USBSTS, 0xFFFFu); // clear any stale status (W1C)
    wr32(UHCI_FLBASEADD, phys(g_FrameList));
    i686_outb((uint16_t)(g_IoBase + UHCI_SOFMOD), 64); // 1ms SOF (default)
    wr16(UHCI_USBCMD, (uint16_t)(USBCMD_CF | USBCMD_RS)); // configure + run
    delay_loops(10000);
    log_info(MODULE, "schedule running (USBCMD=0x%x USBSTS=0x%x FLBASEADD=0x%x)",
             rd16(UHCI_USBCMD), rd16(UHCI_USBSTS), phys(g_FrameList));

    int port = 0;
    if (reset_and_power_port(UHCI_PORTSC1, 1))
        port = 1;
    else if (reset_and_power_port(UHCI_PORTSC2, 2))
        port = 2;
    if (port == 0)
    {
        log_info(MODULE, "no device connected on root hub ports; enumeration skipped");
        return;
    }
    log_info(MODULE, "enumerating device on port %d", port);
    delay_loops(20000); // let the device settle after reset (bounded)

    // Pre-read the first 8 descriptor bytes at the default address to
    // learn bMaxPacketSize0 before assigning an address (USB 2.0 9.2.6.1).
    uint16_t maxPacket = 8;
    mem_clear(g_DataBuf, sizeof(g_DataBuf));
    if (uhci_control_transfer(0, 0x80, 0x06, 0x0100, 0, 8, g_DataBuf, 8))
    {
        if (g_DataBuf[7] >= 8 && g_DataBuf[7] <= 64)
            maxPacket = g_DataBuf[7];
        log_info(MODULE, "stage GET_DESCRIPTOR(8) ok maxPacketSize0=%u", maxPacket);
    }
    else
    {
        log_warn(MODULE, "stage GET_DESCRIPTOR(8) failed; assuming maxPacket=8");
    }

    // SET_ADDRESS to 1 (device still at default address 0 for this transfer).
    if (!uhci_control_transfer(0, 0x00, 0x05, 1, 0, 0, NULL, 8))
    {
        log_warn(MODULE, "stage SET_ADDRESS failed");
        return;
    }
    log_info(MODULE, "stage SET_ADDRESS ok (new address 1)");
    delay_loops(20000);

    // GET_DESCRIPTOR (device, 18 bytes, chunked by maxPacket) at address 1.
    mem_clear(g_DataBuf, sizeof(g_DataBuf));
    if (!uhci_control_transfer(1, 0x80, 0x06, 0x0100, 0, 18, g_DataBuf, maxPacket))
    {
        log_warn(MODULE, "stage GET_DESCRIPTOR failed");
        return;
    }
    if (g_DataBuf[0] != 18 || g_DataBuf[1] != 1)
    {
        log_warn(MODULE, "stage GET_DESCRIPTOR bad header len=%u type=%u", g_DataBuf[0], g_DataBuf[1]);
        return;
    }
    uint16_t vid = (uint16_t)(g_DataBuf[8] | (g_DataBuf[9] << 8));
    uint16_t pid = (uint16_t)(g_DataBuf[10] | (g_DataBuf[11] << 8));
    uint16_t bcd = (uint16_t)(g_DataBuf[12] | (g_DataBuf[13] << 8));
    log_info(MODULE, "enumerated: VID=0x%x PID=0x%x bDeviceClass=0x%x bcdDevice=0x%x maxPacketSize0=%u numConfigurations=%u",
             vid, pid, g_DataBuf[4], bcd, g_DataBuf[7], g_DataBuf[17]);
}
