#include "usb.h"
#include "pci.h"
#include "mouse.h"
#include "keyboard.h"
#include <arch/i686/io.h>
#include <arch/i686/irq.h>
#include <arch/i686/i8259.h>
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

// USBSTS bits (16-bit, write-1-to-clear).
#define USBSTS_HPE        0x0001u // host-controller process error... (HPEXISTS)
#define USBSTS_ERR        0x0002u
#define USBSTS_USBINT     0x0004u // interrupt on completion / short packet
#define USBSTS_RESUME     0x0008u
// USBINTR bits.
#define USBINTR_TIMEOUT   0x0001u
#define USBINTR_SHORT     0x0002u
#define USBINTR_IOC       0x0004u
#define USBINTR_RESUME    0x0008u

#define IRQ_USB           11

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
#define TD_IOC           (1u << 24)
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
static uhci_td_t g_Tds[40] __attribute__((aligned(16)));
static uhci_qh_t g_Qhs[8] __attribute__((aligned(16)));
static uint32_t g_FrameList[1024] __attribute__((aligned(4096)));
static uhci_qh_t* g_DummyQh; // everything in the frame list while idle
static uint8_t g_SetupPacket[8] __attribute__((aligned(16)));
static uint8_t g_DataBuf[64] __attribute__((aligned(16)));

// --- HID interrupt polling state (statically allocated, one QH/TD each) ---
#define HID_MAX_INTERFACES 4
typedef struct
{
    uhci_qh_t qh;
    uhci_td_t td;
    uint8_t buf[16] __attribute__((aligned(16)));
    uint8_t prevKeys[6];
    uint8_t prevButtons;
    int active;
    int outstanding;
    uint32_t errCount;
    uint8_t devAddr;
    uint8_t ep;        // interrupt IN endpoint number (1..15)
    uint8_t iface;
    uint8_t subclass;
    uint8_t protocol;  // 1 = mouse, 2 = keyboard (boot protocol)
    uint8_t toggle;
    uint16_t maxPacket;
} hid_state_t;
static hid_state_t g_Hid[HID_MAX_INTERFACES];
static int g_HidCount = 0;
static int g_Polling = 0; // re-entrancy guard (IRQ11 vs usb_poll_hid)

// Bulk (mass-storage) transfer pool, kept separate from control/HID.
static uhci_qh_t g_BulkQh __attribute__((aligned(16)));
static uhci_td_t g_BulkTds[10] __attribute__((aligned(16)));
static uint8_t g_CfgBuf[255] __attribute__((aligned(16)));
static uint8_t g_HubBuf[64] __attribute__((aligned(16)));
static uint8_t g_Cbw[31] __attribute__((aligned(16)));
static uint8_t g_InqData[36] __attribute__((aligned(16)));
static uint8_t g_Csw[13] __attribute__((aligned(16)));
static uint8_t g_NextAddr = 2; // 1 is the first root-hub device
static int g_IrqRegistered = 0;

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

static void restore_schedule(void); // defined below (HID-aware frame list)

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
    uhci_td_t* tdStatus = &g_Tds[39]; // dedicated slot after data TDs 1..38

    mem_clear(qh, sizeof(*qh));
    mem_clear(g_Tds, sizeof(g_Tds));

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
        while (done < wLength && tdIdx < 39)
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

    // Park the schedule (dummy QH, or the HID chain if any HID TD is live)
    // before touching the chain again, so the HC can never re-walk a
    // half-torn-down transfer.
    restore_schedule();
    qh->vert = LINK_TERMINATE;

    if (!ok)
        log_warn(MODULE, "control transfer req=0x%x dev=%u timed out/error (raw status 0x%x)",
                 req, devAddr, status);
    return ok;
}

// ---------------------------------------------------------------------------
// Schedule helpers: frame list -> HID QH chain (if any live) -> dummy QH.
static void set_frame_list(uhci_qh_t* head)
{
    uint32_t v = phys(head) | LINK_QH;
    for (uint32_t i = 0; i < 1024; i++)
        g_FrameList[i] = v;
}

static void restore_schedule(void)
{
    uhci_qh_t* head = g_DummyQh;
    uhci_qh_t* prev = NULL;
    for (int i = 0; i < g_HidCount; i++)
    {
        if (!g_Hid[i].active)
            continue;
        if (!head || head == g_DummyQh)
        {
            head = &g_Hid[i].qh;
        }
        if (prev)
            prev->horiz = phys(&g_Hid[i].qh) | LINK_QH;
        prev = &g_Hid[i].qh;
    }
    if (prev)
        prev->horiz = phys(g_DummyQh) | LINK_QH;
    if (g_DummyQh)
        g_DummyQh->horiz = LINK_TERMINATE;
    set_frame_list(head ? head : g_DummyQh);
}

// ---------------------------------------------------------------------------
// HID report decode.
static int g_HidFromIrq = 0; // 1 while servicing from IRQ11 (defer logging)

static void hid_decode_keyboard(hid_state_t* h, uint16_t len)
{
    uint8_t cur[6] = {0, 0, 0, 0, 0, 0};
    for (uint32_t i = 0; i < 6 && 2u + i < len; i++)
        cur[i] = h->buf[2 + i];
    int shift = (h->buf[0] & 0x22u) != 0; // left shift bit1 | right shift bit5
    int ctrl = (h->buf[0] & 0x11u) != 0;  // left ctrl bit0 | right ctrl bit4
    for (int i = 0; i < 6; i++)
    {
        uint8_t code = cur[i];
        if (code == 0)
            continue;
        int wasPressed = 0;
        for (int j = 0; j < 6; j++)
            if (h->prevKeys[j] == code)
                wasPressed = 1;
        if (wasPressed)
            continue;
        uint8_t out = 0;
        if (ctrl && code >= 4 && code <= 29) // Ctrl+letter -> control code 1..26
            out = (uint8_t)(code - 3);
        else if (code >= 4 && code <= 29) // a..z
            out = (uint8_t)((shift ? 'A' : 'a') + (code - 4));
        else if (code >= 30 && code <= 39) // 1..9,0
        {
            static const char plain[] = "1234567890";
            static const char shifted[] = "!@#$%^&*()";
            out = (uint8_t)(shift ? shifted[code - 30] : plain[code - 30]);
        }
        else if (code == 40) out = '\n';
        else if (code == 41) out = 0x1B;
        else if (code == 42) out = '\b'; // 0x08, matches PS/2 driver
        else if (code == 43) out = '\t';
        else if (code == 44) out = ' ';
        else if (code == 45) out = shift ? '_' : '-';
        else if (code == 46) out = shift ? '+' : '=';
        else if (code == 47) out = shift ? '{' : '[';
        else if (code == 48) out = shift ? '}' : ']';
        else if (code == 49) out = shift ? '|' : '\\';
        else if (code == 51) out = shift ? ':' : ';';
        else if (code == 52) out = shift ? '"' : '\'';
        else if (code == 53) out = shift ? '~' : '`';
        else if (code == 54) out = shift ? '<' : ',';
        else if (code == 55) out = shift ? '>' : '.';
        else if (code == 56) out = shift ? '?' : '/';
        else if (code == 79) out = 0x83; // Right (KEYCODE_RIGHT in keyboard.c)
        else if (code == 80) out = 0x84; // Left
        else if (code == 81) out = 0x82; // Down
        else if (code == 82) out = 0x81; // Up
        if (out)
            keyboard_enqueue_byte(out);
    }
    for (int i = 0; i < 6; i++)
        h->prevKeys[i] = cur[i];
}

static void hid_decode(hid_state_t* h)
{
    uint32_t raw = h->td.status & 0x3FFu; // bits10:0: actual-1, or 0x7FF=zero
    uint16_t len = (raw == 0x7FFu) ? 0 : (uint16_t)(raw + 1u);
    if (len == 0 || len > 16)
        return;
    {
        static int s_reportLogs = 0;
        if (!g_HidFromIrq && s_reportLogs < 10)
        {
            s_reportLogs++;
            log_info(MODULE, "hid report proto=%u len=%u bytes=%x %x %x %x",
                     h->protocol, len, h->buf[0], len > 1 ? h->buf[1] : 0,
                     len > 2 ? h->buf[2] : 0, len > 3 ? h->buf[3] : 0);
        }
    }
    if (h->protocol == 1) // boot keyboard (HID bInterfaceProtocol: 1=keyboard, 2=mouse)
    {
        if (len >= 3)
            hid_decode_keyboard(h, len);
        return;
    }
    // Boot mouse (protocol 2, and the fallback for unknown protocols).
    int buttons = h->buf[0] & 0x07; // bit0 L, bit1 R, bit2 M
    int dx = (int8_t)h->buf[1];
    int dy = (len >= 3) ? (int8_t)h->buf[2] : 0; // HID dy+ = down, matches feed
    int wheel = (len >= 4) ? (int8_t)h->buf[3] : 0; // + = up/away
    if (dx != 0 || dy != 0 || wheel != 0 || buttons != h->prevButtons)
        mouse_feed_relative(dx, dy, wheel, buttons);
    h->prevButtons = (uint8_t)buttons;
}

static void hid_submit(hid_state_t* h)
{
    mem_clear(&h->td, sizeof(h->td));
    mem_clear(h->buf, sizeof(h->buf));
    h->qh.vert = phys(&h->td);
    h->td.link = LINK_TERMINATE;
    h->td.status = TD_ACTIVE | TD_ECOUNT_2 | TD_IOC;
    h->td.token = TD_TOKEN(PID_IN, h->devAddr, h->ep, h->toggle,
                           ((uint32_t)h->maxPacket) - 1u);
    h->td.buffer = phys(h->buf);
    h->outstanding = 1;
}

// Service completed HID IN TDs (bounded: at most HID_MAX_INTERFACES).
// Called from the IRQ11 handler and from usb_poll_hid() (cooperative poll).
static void hid_service_completed(int fromIrq)
{
    // Claim the guard atomically w.r.t. IRQ11 vs SYS_YIELD poll callers:
    // a plain test/set races (both contexts could service the same TDs).
    i686_DisableInterrupts();
    if (g_Polling)
    {
        i686_EnableInterrupts();
        return;
    }
    g_Polling = 1;
    g_HidFromIrq = fromIrq;
    i686_EnableInterrupts();
    for (int i = 0; i < g_HidCount; i++)
    {
        hid_state_t* h = &g_Hid[i];
        if (!h->active || !h->outstanding)
            continue;
        if (h->td.status & TD_ACTIVE)
            continue; // still in flight
        h->outstanding = 0;
        if (h->td.status & TD_ERROR_BITS)
        {
            if (!fromIrq && h->errCount < 3)
                log_warn(MODULE, "hid dev=%u ep=0x%x TD error status=0x%x (count %u)",
                         h->devAddr, h->ep, h->td.status, h->errCount);
            h->errCount++;
            hid_submit(h); // toggle unchanged: data was not accepted
            continue;
        }
        hid_decode(h);
        h->toggle ^= 1;
        hid_submit(h);
    }
    g_Polling = 0;
}

void usb_poll_hid(void)
{
    if (!g_Initialized || g_IoBase == 0)
        return;
    hid_service_completed(0);
}

static void usb_irq_handler(Registers* regs)
{
    (void)regs;
    if (g_IoBase == 0)
        return;
    uint16_t sts = rd16(UHCI_USBSTS);
    if (sts == 0)
        return;
    wr16(UHCI_USBSTS, sts); // write-1-to-clear all reported bits
    if (sts & (USBSTS_USBINT | USBSTS_HPE | USBSTS_ERR))
        hid_service_completed(1);
}

// ---------------------------------------------------------------------------
// One bulk transfer (mass-storage BOT). Chunked by maxPacket, toggle seeded
// at 0 and alternated per chunk. Caller seeds a fresh CBW stage, so toggles
// restart per stage here -- matching the usual BOT sequence on QEMU devices
// is best-effort only; failures are logged and boot continues.
static int uhci_bulk_transfer(uint8_t devAddr, uint8_t ep, int isIn,
                              uint8_t* buf, uint16_t len, uint16_t maxPacket)
{
    if (maxPacket == 0 || maxPacket > 64)
        maxPacket = 64;
    mem_clear(&g_BulkQh, sizeof(g_BulkQh));
    mem_clear(g_BulkTds, sizeof(g_BulkTds));
    g_BulkQh.horiz = LINK_TERMINATE;
    uint8_t pid = isIn ? PID_IN : PID_OUT;
    int toggle = 0;
    int ntd = 0;
    uint16_t done = 0;
    uhci_td_t* last = NULL;
    g_BulkQh.vert = phys(&g_BulkTds[0]);
    while (done < len && ntd < 10)
    {
        uint16_t chunk = (uint16_t)(len - done);
        if (chunk > maxPacket)
            chunk = maxPacket;
        uhci_td_t* td = &g_BulkTds[ntd];
        td->link = LINK_TERMINATE;
        td->status = TD_ACTIVE | TD_ECOUNT_2;
        td->token = TD_TOKEN(pid, devAddr, ep, toggle, (uint32_t)chunk - 1u);
        td->buffer = phys(buf + done);
        if (last)
            last->link = phys(td) | LINK_DEPTH_FIRST;
        last = td;
        done = (uint16_t)(done + chunk);
        toggle ^= 1;
        ntd++;
    }
    if (done < len)
    {
        // TD pool exhausted before covering the buffer: report failure
        // instead of silently truncating (callers must not trust short data).
        log_warn(MODULE, "bulk transfer dev=%u ep=0x%x truncated %u/%u bytes",
                 devAddr, ep, done, len);
        return 0;
    }
    if (len == 0)
    {
        g_BulkTds[0].link = LINK_TERMINATE;
        g_BulkTds[0].status = TD_ACTIVE | TD_ECOUNT_2;
        g_BulkTds[0].token = TD_TOKEN(pid, devAddr, ep, 0, 0x7FFu);
        g_BulkTds[0].buffer = phys(buf);
        last = &g_BulkTds[0];
        g_BulkQh.vert = phys(&g_BulkTds[0]);
    }
    set_frame_list(&g_BulkQh);
    uint32_t status = 0;
    int ok = 0;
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
    restore_schedule();
    g_BulkQh.vert = LINK_TERMINATE;
    if (!ok)
        log_warn(MODULE, "bulk transfer dev=%u ep=0x%x %s failed (status 0x%x)",
                 devAddr, ep, isIn ? "IN" : "OUT", status);
    return ok;
}

static uint8_t g_SectorBuf[512] __attribute__((aligned(16)));

// One BOT command with a DATA-IN stage (CBW -> data -> CSW). Returns 1 only
// on a well-formed CSW with status 0.
static int storage_bot_command(uint8_t devAddr, uint8_t epIn, uint8_t epOut,
                               uint16_t maxPacket, uint8_t tag,
                               const uint8_t* cdb, uint8_t cdbLen,
                               uint8_t* dataIn, uint16_t dataLen)
{
    mem_clear(g_Cbw, sizeof(g_Cbw));
    mem_clear(g_Csw, sizeof(g_Csw));
    g_Cbw[0] = 0x55; g_Cbw[1] = 0x53; g_Cbw[2] = 0x42; g_Cbw[3] = 0x43; // USBC
    g_Cbw[4] = tag;
    g_Cbw[8] = (uint8_t)(dataLen & 0xFF);
    g_Cbw[9] = (uint8_t)(dataLen >> 8);
    g_Cbw[12] = 0x80; // data IN
    g_Cbw[14] = cdbLen;
    for (int i = 0; i < cdbLen && 15 + i < 31; i++)
        g_Cbw[15 + i] = cdb[i];
    if (!uhci_bulk_transfer(devAddr, epOut, 0, g_Cbw, 31, maxPacket))
        return 0;
    if (dataLen > 0 && !uhci_bulk_transfer(devAddr, epIn, 1, dataIn, dataLen, maxPacket))
        return 0;
    if (!uhci_bulk_transfer(devAddr, epIn, 1, g_Csw, 13, maxPacket))
        return 0;
    if (g_Csw[0] != 0x55 || g_Csw[1] != 0x53 || g_Csw[2] != 0x42 || g_Csw[3] != 0x53)
        return 0;
    return g_Csw[12] == 0;
}

// READ CAPACITY + READ(10) of LBA 0: proves the bulk data path end to end.
// Sector 0 of the test image is an MBR (signature 55 aa at bytes 510-511).
static void storage_bot_read_probe(uint8_t devAddr, uint8_t epIn, uint8_t epOut,
                                   uint16_t maxPacket)
{
    uint8_t cdb[10];
    mem_clear(cdb, sizeof(cdb));
    cdb[0] = 0x25; // READ CAPACITY(10)
    cdb[9] = 8;    // allocation length
    if (!storage_bot_command(devAddr, epIn, epOut, maxPacket, 2, cdb, 10, g_InqData, 8))
    {
        log_warn(MODULE, "mass-storage dev=%u READ CAPACITY failed", devAddr);
        return;
    }
    uint32_t lastLba = ((uint32_t)g_InqData[0] << 24) | ((uint32_t)g_InqData[1] << 16) |
                       ((uint32_t)g_InqData[2] << 8) | g_InqData[3];
    uint32_t blockSize = ((uint32_t)g_InqData[4] << 24) | ((uint32_t)g_InqData[5] << 16) |
                         ((uint32_t)g_InqData[6] << 8) | g_InqData[7];
    log_info(MODULE, "mass-storage dev=%u capacity sectors=%u blockSize=%u",
             devAddr, lastLba + 1, blockSize);

    mem_clear(cdb, sizeof(cdb));
    mem_clear(g_SectorBuf, sizeof(g_SectorBuf));
    cdb[0] = 0x28; // READ(10), LBA 0 (bytes 2..5 already zero)
    cdb[8] = 1;    // transfer length: 1 block
    uint16_t want = (uint16_t)(blockSize == 512 ? 512 : 0);
    if (want == 0 || !storage_bot_command(devAddr, epIn, epOut, maxPacket, 3, cdb, 10, g_SectorBuf, want))
    {
        log_warn(MODULE, "mass-storage dev=%u READ(10) LBA0 failed", devAddr);
        return;
    }
    log_info(MODULE, "mass-storage dev=%u READ(10) LBA0 ok sig=%x%x first=%x %x %x",
             devAddr, g_SectorBuf[511], g_SectorBuf[510],
             g_SectorBuf[0], g_SectorBuf[1], g_SectorBuf[2]);
}

static void storage_bot_inquiry(uint8_t devAddr, uint8_t epIn, uint8_t epOut,
                                uint16_t maxPacket)
{
    log_info(MODULE, "mass-storage dev=%u bulkIn ep=0x%x bulkOut ep=0x%x maxPacket=%u; trying BOT INQUIRY",
             devAddr, epIn, epOut, maxPacket);
    mem_clear(g_Cbw, sizeof(g_Cbw));
    mem_clear(g_InqData, sizeof(g_InqData));
    mem_clear(g_Csw, sizeof(g_Csw));
    // CBW: 'USBC', tag 1, 36 bytes IN, LUN 0, INQUIRY(0x12) allocation 36.
    g_Cbw[0] = 0x55; g_Cbw[1] = 0x53; g_Cbw[2] = 0x42; g_Cbw[3] = 0x43;
    g_Cbw[4] = 1;
    g_Cbw[8] = 36;
    g_Cbw[12] = 0x80; // data IN
    g_Cbw[14] = 6;    // CB length
    g_Cbw[15] = 0x12; // INQUIRY
    g_Cbw[19] = 36;   // allocation length
    if (!uhci_bulk_transfer(devAddr, epOut, 0, g_Cbw, 31, maxPacket))
        return;
    if (!uhci_bulk_transfer(devAddr, epIn, 1, g_InqData, 36, maxPacket))
        return;
    if (!uhci_bulk_transfer(devAddr, epIn, 1, g_Csw, 13, maxPacket))
        return;
    if (g_Csw[0] != 0x55 || g_Csw[1] != 0x53 || g_Csw[2] != 0x42 || g_Csw[3] != 0x53)
    {
        log_warn(MODULE, "mass-storage dev=%u bad CSW signature (not logged as ok)", devAddr);
        return;
    }
    char vendor[9];
    char product[17];
    for (int i = 0; i < 8; i++) vendor[i] = (char)g_InqData[8 + i];
    vendor[8] = 0;
    for (int i = 0; i < 16; i++) product[i] = (char)g_InqData[16 + i];
    product[16] = 0;
    log_info(MODULE, "mass-storage dev=%u INQUIRY vendor=%s product=%s cswStatus=%u",
             devAddr, vendor, product, g_Csw[12]);
    storage_bot_read_probe(devAddr, epIn, epOut, maxPacket);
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

// ---------------------------------------------------------------------------
// Enumeration helpers (refactored so hub downstream devices reuse them).
typedef struct
{
    uint8_t addr;
    uint16_t maxPacket;
    uint16_t vid;
    uint16_t pid;
    uint8_t devClass;
    uint8_t numConfigs;
} usb_dev_info_t;

static int enumerate_at_default(uint8_t newAddr, usb_dev_info_t* info)
{
    uint16_t maxPacket = 8;
    mem_clear(g_DataBuf, sizeof(g_DataBuf));
    if (uhci_control_transfer(0, 0x80, 0x06, 0x0100, 0, 8, g_DataBuf, 8))
    {
        if (g_DataBuf[7] >= 8 && g_DataBuf[7] <= 64)
            maxPacket = g_DataBuf[7];
        log_info(MODULE, "dev@%u GET_DESCRIPTOR(8) ok maxPacketSize0=%u", newAddr, maxPacket);
    }
    else
        log_warn(MODULE, "dev@%u GET_DESCRIPTOR(8) failed; assuming maxPacket=8", newAddr);

    if (!uhci_control_transfer(0, 0x00, 0x05, newAddr, 0, 0, NULL, 8))
    {
        log_warn(MODULE, "dev@%u SET_ADDRESS failed", newAddr);
        return 0;
    }
    log_info(MODULE, "dev@%u SET_ADDRESS ok", newAddr);
    delay_loops(20000);

    mem_clear(g_DataBuf, sizeof(g_DataBuf));
    if (!uhci_control_transfer(newAddr, 0x80, 0x06, 0x0100, 0, 18, g_DataBuf, maxPacket))
    {
        log_warn(MODULE, "dev@%u GET_DESCRIPTOR failed", newAddr);
        return 0;
    }
    if (g_DataBuf[0] != 18 || g_DataBuf[1] != 1)
    {
        log_warn(MODULE, "dev@%u bad device descriptor len=%u type=%u", newAddr, g_DataBuf[0], g_DataBuf[1]);
        return 0;
    }
    info->addr = newAddr;
    info->maxPacket = maxPacket;
    info->devClass = g_DataBuf[4];
    info->vid = (uint16_t)(g_DataBuf[8] | (g_DataBuf[9] << 8));
    info->pid = (uint16_t)(g_DataBuf[10] | (g_DataBuf[11] << 8));
    info->numConfigs = g_DataBuf[17];
    log_info(MODULE, "enumerated dev=%u VID=0x%x PID=0x%x bDeviceClass=0x%x bcdDevice=0x%x maxPacketSize0=%u numConfigurations=%u",
             newAddr, info->vid, info->pid, info->devClass,
             (uint16_t)(g_DataBuf[12] | (g_DataBuf[13] << 8)), g_DataBuf[7], info->numConfigs);
    return 1;
}

// Parse g_CfgBuf (totLen bytes). Registers HID slots for HID IN endpoints,
// remembers the first storage bulk pair. Returns config value to activate.
static uint8_t parse_config_descriptor(usb_dev_info_t* info, uint16_t totLen,
                                       uint8_t* storEpIn, uint8_t* storEpOut,
                                       uint16_t* storMaxPkt)
{
    uint8_t cfgValue = 1;
    int curIface = -1;
    uint8_t curClass = 0, curSub = 0, curProto = 0, curAlt = 0;
    uint16_t off = 0;
    while (off + 2 <= totLen)
    {
        uint8_t blen = g_CfgBuf[off];
        uint8_t btype = g_CfgBuf[off + 1];
        if (blen < 2 || off + blen > totLen)
            break;
        if (btype == 2 && blen >= 9) // configuration
        {
            cfgValue = g_CfgBuf[off + 5] ? g_CfgBuf[off + 5] : 1;
            log_info(MODULE, "dev=%u config totLen=%u numIfaces=%u value=%u", info->addr,
                     totLen, g_CfgBuf[off + 4], cfgValue);
        }
        else if (btype == 4 && blen >= 9) // interface
        {
            curIface = g_CfgBuf[off + 2];
            curAlt = g_CfgBuf[off + 3];
            curSub = g_CfgBuf[off + 6];
            curProto = g_CfgBuf[off + 7];
            curClass = g_CfgBuf[off + 5];
            log_info(MODULE, "dev=%u iface=%u alt=%u class=0x%x subclass=0x%x protocol=%u numEps=%u",
                     info->addr, curIface, curAlt, curClass, curSub, curProto, g_CfgBuf[off + 4]);
        }
        else if (btype == 5 && blen >= 7 && curIface >= 0 && curAlt == 0) // endpoint
        {
            uint8_t epAddr = g_CfgBuf[off + 2];
            uint8_t attr = g_CfgBuf[off + 3];
            uint16_t mp = (uint16_t)(g_CfgBuf[off + 4] | (g_CfgBuf[off + 5] << 8));
            log_info(MODULE, "dev=%u iface=%u endpoint addr=0x%x attr=0x%x maxPacket=%u interval=%u",
                     info->addr, curIface, epAddr, attr, mp, g_CfgBuf[off + 6]);
            if (curClass == 0x03 && (epAddr & 0x80u) && attr == 0x03) // HID interrupt IN
            {
                if (g_HidCount < HID_MAX_INTERFACES)
                {
                    hid_state_t* h = &g_Hid[g_HidCount];
                    mem_clear(h, sizeof(*h));
                    h->qh.horiz = LINK_TERMINATE;
                    h->qh.vert = LINK_TERMINATE;
                    h->active = 1;
                    h->devAddr = info->addr;
                    h->ep = (uint8_t)(epAddr & 0x0Fu);
                    h->iface = (uint8_t)curIface;
                    h->subclass = curSub;
                    h->protocol = curProto;
                    h->maxPacket = (mp >= 8 && mp <= 64) ? mp : 8;
                    g_HidCount++;
                    log_info(MODULE, "dev=%u HID iface=%u proto=%u subclass=%u interrupt IN ep=0x%x maxPacket=%u interval=%u",
                             info->addr, curIface, curProto, curSub, epAddr, h->maxPacket, g_CfgBuf[off + 6]);
                }
                else
                    log_warn(MODULE, "dev=%u HID iface=%u: no free HID slot, skipping", info->addr, curIface);
            }
            else if (curClass == 0x08 && (attr & 0x03u) == 0x02) // mass-storage bulk
            {
                if ((epAddr & 0x80u) && *storEpIn == 0)
                {
                    *storEpIn = epAddr;
                    *storMaxPkt = (mp >= 8 && mp <= 64) ? mp : 64;
                }
                else if (!(epAddr & 0x80u) && *storEpOut == 0)
                    *storEpOut = epAddr;
            }
        }
        else if (btype == 0x21) // HID descriptor: informational only
            log_info(MODULE, "dev=%u HID descriptor len=%u (boot check best-effort)", info->addr, blen);
        off = (uint16_t)(off + blen);
    }
    return cfgValue;
}

static void setup_hub_ports(usb_dev_info_t* info, int depth);

static void configure_and_setup(usb_dev_info_t* info, int depth)
{
    // Fetch configuration: header (9) first to learn total length, then full.
    mem_clear(g_CfgBuf, sizeof(g_CfgBuf));
    if (!uhci_control_transfer(info->addr, 0x80, 0x06, 0x0200, 0, 9, g_CfgBuf, info->maxPacket))
    {
        log_warn(MODULE, "dev=%u GET_DESCRIPTOR(config,9) failed; skipping setup", info->addr);
        return;
    }
    if (g_CfgBuf[1] != 2)
    {
        log_warn(MODULE, "dev=%u bad config header type=%u", info->addr, g_CfgBuf[1]);
        return;
    }
    uint16_t totLen = (uint16_t)(g_CfgBuf[2] | (g_CfgBuf[3] << 8));
    if (totLen == 0 || totLen > 255)
    {
        log_warn(MODULE, "dev=%u config totLen=%u out of range (cap 255)", info->addr, totLen);
        totLen = totLen > 255 ? 255 : 9;
    }
    mem_clear(g_CfgBuf, sizeof(g_CfgBuf));
    if (!uhci_control_transfer(info->addr, 0x80, 0x06, 0x0200, 0, totLen, g_CfgBuf, info->maxPacket))
    {
        log_warn(MODULE, "dev=%u GET_DESCRIPTOR(config,%u) failed; skipping setup", info->addr, totLen);
        return;
    }

    int hidBefore = g_HidCount;
    uint8_t storEpIn = 0, storEpOut = 0;
    uint16_t storMaxPkt = 64;
    uint8_t cfgValue = parse_config_descriptor(info, totLen, &storEpIn, &storEpOut, &storMaxPkt);

    if (!uhci_control_transfer(info->addr, 0x00, 0x09, cfgValue, 0, 0, NULL, info->maxPacket))
        log_warn(MODULE, "dev=%u SET_CONFIGURATION(%u) failed; continuing best-effort", info->addr, cfgValue);
    else
        log_info(MODULE, "dev=%u SET_CONFIGURATION(%u) ok", info->addr, cfgValue);

    // HID boot setup + first interrupt TDs.
    for (int i = hidBefore; i < g_HidCount; i++)
    {
        hid_state_t* h = &g_Hid[i];
        if (!uhci_control_transfer(info->addr, 0x21, 0x0A, 0, h->iface, 0, NULL, info->maxPacket))
            log_warn(MODULE, "dev=%u HID SET_IDLE iface=%u failed (continuing)", info->addr, h->iface);
        if (!uhci_control_transfer(info->addr, 0x21, 0x0B, 0, h->iface, 0, NULL, info->maxPacket))
            log_warn(MODULE, "dev=%u HID SET_PROTOCOL(boot) iface=%u failed (continuing)", info->addr, h->iface);
        h->toggle = 0;
        hid_submit(h);
        log_info(MODULE, "dev=%u HID iface=%u polling started ep=0x%x maxPacket=%u", info->addr, h->iface, h->ep, h->maxPacket);
    }
    if (g_HidCount > hidBefore)
        restore_schedule();

    if (storEpIn && storEpOut)
        storage_bot_inquiry(info->addr, (uint8_t)(storEpIn & 0x0Fu), (uint8_t)(storEpOut & 0x0Fu), storMaxPkt);

    if (info->devClass == 0x09) // hub
        setup_hub_ports(info, depth);
}

static void setup_hub_ports(usb_dev_info_t* info, int depth)
{
    if (depth >= 1)
    {
        log_info(MODULE, "hub dev=%u: recursion depth cap reached, not enumerating further downstream", info->addr);
        return;
    }
    mem_clear(g_HubBuf, sizeof(g_HubBuf));
    if (!uhci_control_transfer(info->addr, 0xA0, 0x06, 0x2900, 0, 64, g_HubBuf, info->maxPacket))
    {
        log_warn(MODULE, "hub dev=%u GET_DESCRIPTOR(hub) failed", info->addr);
        return;
    }
    uint8_t nPorts = g_HubBuf[2];
    log_info(MODULE, "hub dev=%u descriptor len=%u ports=%u", info->addr, g_HubBuf[0], nPorts);
    if (nPorts == 0 || nPorts > 7)
        nPorts = nPorts > 7 ? 7 : 1;

    for (uint8_t port = 1; port <= nPorts; port++)
    {
        uint8_t stBuf[4] = {0, 0, 0, 0};
        if (!uhci_control_transfer(info->addr, 0xA3, 0x00, 0, port, 4, stBuf, info->maxPacket))
        {
            log_warn(MODULE, "hub dev=%u port %u GET_STATUS failed", info->addr, port);
            continue;
        }
        log_info(MODULE, "hub dev=%u port %u status=0x%x 0x%x connected=%u", info->addr, port,
                 stBuf[0], stBuf[1], (stBuf[0] & 0x01u) ? 1 : 0);
        if (!(stBuf[0] & 0x01u))
            continue;
        if (!uhci_control_transfer(info->addr, 0x23, 0x03, 8, port, 0, NULL, info->maxPacket)) // PORT_POWER=8
            log_warn(MODULE, "hub dev=%u port %u SET_FEATURE PORT_POWER failed", info->addr, port);
        if (!uhci_control_transfer(info->addr, 0x23, 0x03, 4, port, 0, NULL, info->maxPacket)) // PORT_RESET=4
            log_warn(MODULE, "hub dev=%u port %u SET_FEATURE PORT_RESET failed", info->addr, port);
        delay_loops(60000); // >=50ms downstream reset (bounded)
        mem_clear(stBuf, sizeof(stBuf));
        if (uhci_control_transfer(info->addr, 0xA3, 0x00, 0, port, 4, stBuf, info->maxPacket))
            log_info(MODULE, "hub dev=%u port %u post-reset status=0x%x 0x%x enabled-ish bit2=%u", info->addr, port,
                     stBuf[0], stBuf[1], (stBuf[0] & 0x04u) ? 1 : 0);
        delay_loops(20000);
        uint8_t newAddr = g_NextAddr++;
        usb_dev_info_t down;
        mem_clear(&down, sizeof(down));
        if (!enumerate_at_default(newAddr, &down))
        {
            log_warn(MODULE, "hub dev=%u port %u downstream enumeration failed", info->addr, port);
            break; // only first connected downstream device (address 0 ambiguity)
        }
        configure_and_setup(&down, depth + 1);
        break; // one downstream device per hub (bounded, one level)
    }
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
    // Route the UHCI INTx pin to IRQ11 (unused in this tree: ATA 14/15,
    // mouse 12, keyboard 1, timer 0, serial 4): clear INTx-disable (bit10)
    // in the PCI command register and record IRQ11 in the interrupt line.
    {
        uint16_t cmd = pci_config_read16(bus, dev, fn, 0x04);
        pci_config_write16(bus, dev, fn, 0x04, (uint16_t)(cmd & ~(uint16_t)0x0400u));
        pci_config_write8(bus, dev, fn, 0x3C, (uint8_t)IRQ_USB);
    }

    wr16(UHCI_USBINTR, 0); // off during bring-up; enabled once schedule runs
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

    // HID interrupt-TD completion via IRQ11 (IOC). Cooperative fallback:
    // usb_poll_hid() does the same bounded service without an IRQ.
    if (!g_IrqRegistered)
    {
        i686_IRQ_RegisterHandler(IRQ_USB, usb_irq_handler);
        i8259_GetDriver()->Unmask(IRQ_USB);
        g_IrqRegistered = 1;
    }
    wr16(UHCI_USBINTR, (uint16_t)(USBINTR_IOC | USBINTR_SHORT));
    log_info(MODULE, "IRQ %d handler registered, USBINTR=0x%x", IRQ_USB, rd16(UHCI_USBINTR));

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

    usb_dev_info_t info;
    mem_clear(&info, sizeof(info));
    if (!enumerate_at_default(1, &info))
    {
        log_warn(MODULE, "root device enumeration failed; USB HID setup skipped");
        return;
    }
    configure_and_setup(&info, 0);
    if (g_HidCount > 0)
        log_info(MODULE, "HID polling live on %u interface(s) via IRQ %d (usb_poll_hid fallback exported)", g_HidCount, IRQ_USB);
    else
        log_info(MODULE, "no HID interfaces configured on enumerated device(s)");
}
