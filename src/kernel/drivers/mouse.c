#include <arch/i686/isr.h>
#include "mouse.h"
#include <arch/i686/io.h>
#include <arch/i686/irq.h>
#include <arch/i686/i8259.h>
#include <drivers/keyboard.h>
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
static int g_Buttons = 0;
static int g_Dirty = 0;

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
    int dx = (int)g_Packet[1] - ((g_Packet[0] & 0x10) ? 256 : 0);
    int dyMouse = (int)g_Packet[2] - ((g_Packet[0] & 0x20) ? 256 : 0);
    int dyScreen = -dyMouse; // PS/2 reports up as positive
    int buttons = g_Packet[0] & 0x07;

    int wheel = 0;
    if (g_WheelEnabled)
    {
        uint8_t wb = g_Packet[3];
        // IntelliMouse wheel byte: low 3 bits are signed delta, upper bits
        // are sign extension / zero. Anything else likely means a desynced
        // 3-byte packet; ignore wheel for this packet but keep wheel mode.
        if ((wb & 0xF8) == 0 || (wb & 0xF8) == 0xF8)
        {
            if (wb == 0xFF)
                wheel = -1;
            else
            {
                int v = wb & 0x07;
                if (v & 0x04)
                    v -= 8;
                wheel = v;
            }
        }
        else
        {
            wheel = 0;
        }
    }

    g_PendDx += dx;
    g_PendDy += dyScreen;
    g_PendWheel += wheel;
    if (buttons != g_Buttons)
        g_Buttons = buttons;
    g_Dirty = 1;

    // Absolute position in text cells with a simple sensitivity scale.
    g_ScaleX += dx;
    while (g_ScaleX >= 3) { g_X++; g_ScaleX -= 3; }
    while (g_ScaleX <= -3) { g_X--; g_ScaleX += 3; }
    if (g_X < 0) g_X = 0;
    if (g_X > 79) g_X = 79;

    g_ScaleY += dyScreen;
    while (g_ScaleY >= 3) { g_Y++; g_ScaleY -= 3; }
    while (g_ScaleY <= -3) { g_Y--; g_ScaleY += 3; }
    if (g_Y < 0) g_Y = 0;
    if (g_Y > 24) g_Y = 24;

    if (wheel != 0)
    {
        // One sentinel per packet keeps text-mode history navigation sane.
        keyboard_enqueue_byte(wheel > 0 ? KEYCODE_WHEEL_UP : KEYCODE_WHEEL_DOWN);
        g_Dirty = 1;
    }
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
    if (!g_Dirty && g_PendDx == 0 && g_PendDy == 0 && g_PendWheel == 0)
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

    g_PendDx = 0;
    g_PendDy = 0;
    g_PendWheel = 0;
    g_Dirty = 0;
    i686_EnableInterrupts();
    return 1;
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
    g_Dirty = 0;

    i686_IRQ_RegisterHandler(IRQ_MOUSE, mouse_irq_handler);
    i8259_GetDriver()->Unmask(IRQ_MOUSE);

    log_info(MODULE, "PS/2 mouse ready on IRQ %d (wheel %s)", IRQ_MOUSE,
             g_WheelEnabled ? "enabled" : "not detected");
}
