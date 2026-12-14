#include <arch/i686/isr.h>
#include "mouse.h"
#include <arch/i686/io.h>
#include <arch/i686/irq.h>
#include <arch/i686/i8259.h>
#include <arch/i686/vga_text.h>
#include <drivers/framebuffer.h>
#include <drivers/keyboard.h>
#include <drivers/input.h>
#include <debug.h>

#define MODULE "MOUSE"

#define PS2_DATA_PORT    0x60
#define PS2_STATUS_PORT  0x64
#define PS2_CMD_PORT     0x64

#define IRQ_MOUSE        12

#define MOUSE_ACK        0xFA

#define KEYCODE_WHEEL_UP   0x8A
#define KEYCODE_WHEEL_DOWN 0x8B

static int g_Initialized = 0;
static int g_WheelEnabled = 0;

static uint8_t g_Packet[4];
static int g_PacketPos = 0;

static int g_X = 40;
static int g_Y = 12;
static int g_ScaleX = 0;
static int g_ScaleY = 0;
static int g_PendDx = 0;
static int g_PendDy = 0;    // screen coords (positive = down)
static int g_PendWheel = 0;
static int g_PendPressed = 0;   // edge mask since last poll (bits 0..2)
static int g_PendReleased = 0;  // edge mask since last poll (bits 0..2)
static int g_Buttons = 0;
static int g_Dirty = 0;
static unsigned int g_LastWheelByte = 0; // raw byte3 of last wheel packet (debug)
static int g_WheelDrops = 0;             // packets dropped by resync (debug)
static int g_WheelDropsLogged = 0;

// IntelliMouse wheel byte decoders. Devices/emulators encode the delta
// inconsistently: full signed byte (-1 = 0xFF), or a signed 4-bit nibble
// (up = 0x01, down = 0x0F), or a signed 3-bit field. Accept any encoding
// whose value is a plausible per-packet tick (-3..3); anything else means
// a desynced stream. Returns 1 and stores the delta on success.
static int mouse_wheel_decode(uint8_t wb, int* out_delta)
{
    // Signed 4-bit nibble with sign-extended upper nibble (covers 0x0F=-1).
    if ((wb & 0xF0) == 0 || (wb & 0xF0) == 0xF0)
    {
        int v = wb & 0x0F;
        if (v & 0x08)
            v -= 16;
        if (v >= -3 && v <= 3)
        {
            *out_delta = v;
            return 1;
        }
        return 0;
    }
    // Full signed byte small tick (covers 0xFF=-1, 0xFE=-2, 0x01=+1, ...).
    {
        int v = (int)(int8_t)wb;
        if (v >= -3 && v <= 3)
        {
            *out_delta = v;
            return 1;
        }
    }
    return 0;
}

static int mouse_wheel_byte_is_like(uint8_t wb)
{
    int delta;
    return mouse_wheel_decode(wb, &delta);
}

static int ps2_wait_input_empty(void)
{
    for (int i = 0; i < 100000; i++)
    {
        if ((i686_inb(PS2_STATUS_PORT) & 0x02) == 0)
            return 1;
        i686_iowait();
    }
    return 0;
}

static int ps2_wait_output_ready(void)
{
    for (int i = 0; i < 100000; i++)
    {
        if (i686_inb(PS2_STATUS_PORT) & 0x01)
            return 1;
        i686_iowait();
    }
    return 0;
}

static void ps2_write_cmd(uint8_t cmd)
{
    if (ps2_wait_input_empty())
        i686_outb(PS2_CMD_PORT, cmd);
}

static void ps2_write_data(uint8_t data)
{
    if (ps2_wait_input_empty())
        i686_outb(PS2_DATA_PORT, data);
}

static uint8_t ps2_read_data(void)
{
    if (ps2_wait_output_ready())
        return i686_inb(PS2_DATA_PORT);
    return 0xFF;
}

// Send one byte to the mouse and consume its ACK. Returns 1 on ACK.
static int mouse_send(uint8_t byte)
{
    ps2_write_cmd(0xD4);
    ps2_write_data(byte);
    return ps2_read_data() == MOUSE_ACK;
}

static void mouse_process_packet(void)
{
    // Overflow bits (6=X, 7=Y): motion exceeded the encodable range and
    // the delta bytes are unreliable (wrap modulo 256). Drop the packet
    // rather than injecting a bogus wrapped delta.
    if (g_Packet[0] & 0xC0)
        return;
    int dx = (int)g_Packet[1] - ((g_Packet[0] & 0x10) ? 256 : 0);
    int dyMouse = (int)g_Packet[2] - ((g_Packet[0] & 0x20) ? 256 : 0);
    int dyScreen = -dyMouse; // PS/2 reports up as positive
    int buttons = g_Packet[0] & 0x07;

    int wheel = 0;
    if (g_WheelEnabled)
    {
        // A non-wheel-like 4th byte is rejected earlier in the IRQ handler
        // (drop/resync, packet never reaches here); keep this guard so a
        // stray byte can at most zero the wheel delta, never corrupt dx/dy.
        // Sign normalization: QEMU's PS/2 wheel nibble encodes a host
        // wheel-up gesture as -1 (observed byte 0x0F), i.e. the device
        // nibble is inverted vs. the "positive = toward older lines"
        // convention used by the GUI and the keyboard sentinels below.
        int raw = 0;
        if (mouse_wheel_decode(g_Packet[3], &raw))
            wheel = -raw;
        if (wheel != 0)
            g_LastWheelByte = g_Packet[3];
    }

    mouse_feed_relative(dx, dyScreen, wheel, buttons);
}

// Shared tail for every relative-motion source (PS/2 here, USB HID via
// usb_poll_hid): pending accumulators, this-packet button edges, scaled
// absolute cell position, wheel sentinel policy, and the unified input
// queue MOUSE event (post-update snapshot, raw per-packet dx/dy/wheel).
void mouse_feed_relative(int dx, int dy, int wheel, int buttons)
{
    buttons &= 0x07;
    // This-packet edges (also accumulated since last poll, bits 0..2 only).
    int pressed = (buttons & ~g_Buttons) & 0x07;
    int released = (~buttons & g_Buttons) & 0x07;

    g_PendDx += dx;
    g_PendDy += dy;
    g_PendWheel += wheel;
    g_PendPressed |= pressed;
    g_PendReleased |= released;
    g_Buttons = buttons;
    g_Dirty = 1;

    // Absolute position in text cells. Relative counts from QEMU/SDL are
    // host pixels; a native 720x400 text cell is 9x16 px, so divide by
    // cell size to make the pointer track the host cursor 1:1 at native
    // window size (a divisor of 3 made it race ahead of the hand).
    // In framebuffer mode the GUI presents 16x32 px cells on 1280x720,
    // so use those dimensions and the GUI's 22-row extent instead.
    int cellW = 9, cellH = 16, maxY = 24;
    if (fb_is_mode_set())
    {
        cellW = 16;
        cellH = 32;
        maxY = 21;
    }

    g_ScaleX += dx;
    while (g_ScaleX >= cellW) { g_X++; g_ScaleX -= cellW; }
    while (g_ScaleX <= -cellW) { g_X--; g_ScaleX += cellW; }
    if (g_X < 0) g_X = 0;
    if (g_X > 79) g_X = 79;

    g_ScaleY += dy;
    while (g_ScaleY >= cellH) { g_Y++; g_ScaleY -= cellH; }
    while (g_ScaleY <= -cellH) { g_Y--; g_ScaleY += cellH; }
    if (g_Y < 0) g_Y = 0;
    if (g_Y > maxY) g_Y = maxY;

    if (wheel != 0)
    {
        // One physical tick reaches exactly one consumer. When the frame
        // owner (GUI) is active the wheel is delivered only via
        // g_PendWheel/SYS_MOUSE; the keyboard-ring sentinel is for the
        // text-mode (shell stdin) consumer only.
        if (VGA_FrameOwnerActive() == 0)
            keyboard_enqueue_byte(wheel > 0 ? KEYCODE_WHEEL_UP : KEYCODE_WHEEL_DOWN);
        g_Dirty = 1;
    }

    input_enqueue_mouse(g_X, g_Y, dx, dy, wheel, g_Buttons, pressed, released);
}

void mouse_irq_handler(Registers* regs)
{
    (void)regs;
    while (1)
    {
        uint8_t status = i686_inb(PS2_STATUS_PORT);
        if (!(status & 0x01))
            break;
        if (!(status & 0x20))
            break; // keyboard byte on the shared port: leave for IRQ1 path

        uint8_t byte = i686_inb(PS2_DATA_PORT);

        if (g_PacketPos == 0 && !(byte & 0x08))
            continue; // resync: first packet byte always has bit3 set

        if (g_WheelEnabled && g_PacketPos == 3 && !mouse_wheel_byte_is_like(byte))
        {
            // Desync: the expected wheel byte is not wheel-like, so the
            // buffered 3 bytes are not a trustworthy packet. Drop them
            // (never consume them as motion) and resync: this byte is
            // kept as a potential new byte0 only if bit3 (packet-start)
            // is set. g_WheelEnabled is deliberately left unchanged.
            g_WheelDrops++;
            g_LastWheelByte = byte; // remember the offending byte for the log
            g_PacketPos = 0;
            if (byte & 0x08)
            {
                g_Packet[0] = byte;
                g_PacketPos = 1;
            }
            continue;
        }

        g_Packet[g_PacketPos++] = byte;
        int needed = g_WheelEnabled ? 4 : 3;
        if (g_PacketPos >= needed)
        {
            g_PacketPos = 0;
            mouse_process_packet();
        }
    }
}

int mouse_poll(SyscallMouseEvent* out)
{
    if (out == 0)
        return 0;

    i686_DisableInterrupts();
    if (!g_Dirty && g_PendDx == 0 && g_PendDy == 0 && g_PendWheel == 0 &&
        g_PendPressed == 0 && g_PendReleased == 0)
    {
        i686_EnableInterrupts();
        return 0;
    }

    out->x = g_X;
    out->y = g_Y;
    out->dx = g_PendDx;
    out->dy = g_PendDy;
    out->wheel = g_PendWheel;
    out->buttons = g_Buttons;
    out->pressed = g_PendPressed;
    out->released = g_PendReleased;

    {
        // Snapshot debug state and clear pending state atomically (still
        // with interrupts disabled), then log with interrupts enabled so
        // wheel ticks arriving during the (slow) log are not cleared away.
        int wheelDelta = g_PendWheel;
        unsigned int lastByte = g_LastWheelByte;
        int drops = g_WheelDrops;
        g_PendDx = 0;
        g_PendDy = 0;
        g_PendWheel = 0;
        g_PendPressed = 0;
        g_PendReleased = 0;
        g_Dirty = 0;
        i686_EnableInterrupts();
        if (wheelDelta != 0)
            log_info(MODULE, "wheel raw=%x delta=%d x=%d y=%d", lastByte, wheelDelta, out->x, out->y);
        if (drops != g_WheelDropsLogged)
        {
            log_info(MODULE, "wheel resync drops=%d lastbad=%x", drops, lastByte);
            g_WheelDropsLogged = drops;
        }
        return 1;
    }
}

void mouse_initialize(void)
{
    if (g_Initialized)
        return;
    g_Initialized = 1;

    // Drain any stale output bytes.
    while (i686_inb(PS2_STATUS_PORT) & 0x01)
        (void)i686_inb(PS2_DATA_PORT);

    // Enable the auxiliary device clock.
    ps2_write_cmd(0xA8);
    i686_iowait();

    // Discard any aux self-test (BAT) bytes so they are not mistaken for the
    // controller configuration byte below.
    for (int i = 0; i < 1000; i++)
    {
        if (!(i686_inb(PS2_STATUS_PORT) & 0x01))
            break;
        (void)i686_inb(PS2_DATA_PORT);
        i686_iowait();
    }

    // Read controller config and enable the AUX IRQ (bit 1) and keyboard
    // (bit 0), forcing both device clocks on (bits 4/5 clear).
    ps2_write_cmd(0x20);
    uint8_t config = ps2_read_data();
    if (config == 0xFF || config == 0xAA || config == 0x00)
        config = 0x47; // SeaBIOS-typical fallback if the read was junk/timeout
    config = (uint8_t)((config & ~0x30) | 0x03);
    ps2_write_cmd(0x60);
    ps2_write_data(config);

    // IntelliMouse wheel enable sequence: F3+200, F3+200, F3+80.
    int wheelOk = 1;
    wheelOk = mouse_send(0xF3) && wheelOk;
    wheelOk = mouse_send(200) && wheelOk;
    wheelOk = mouse_send(0xF3) && wheelOk;
    wheelOk = mouse_send(200) && wheelOk;
    wheelOk = mouse_send(0xF3) && wheelOk;
    wheelOk = mouse_send(80) && wheelOk;
    g_WheelEnabled = wheelOk;

    // Enable data reporting.
    (void)mouse_send(0xF4);

    g_PacketPos = 0;
    g_PendPressed = 0;
    g_PendReleased = 0;
    g_Buttons = 0;
    g_Dirty = 0;

    i686_IRQ_RegisterHandler(IRQ_MOUSE, mouse_irq_handler);
    i8259_GetDriver()->Unmask(IRQ_MOUSE);

    log_info(MODULE, "PS/2 mouse ready on IRQ %d (wheel %s)", IRQ_MOUSE,
             g_WheelEnabled ? "enabled" : "not detected");
}
