#include "keyboard.h"
#include <drivers/input.h>
#include <arch/i686/io.h>
#include <arch/i686/irq.h>
#include <arch/i686/i8259.h>
#include <arch/i686/vga_text.h>
#include <scheduler/scheduler.h>
#include <debug.h>

#define MODULE             "KEYBOARD"

#define PS2_DATA_PORT      0x60
#define PS2_STATUS_PORT    0x64
#define PS2_CMD_PORT       0x64
#define PS2_ACK            0xFA

#define IRQ_KEYBOARD       1

// "Break" (key released) codes set this bit on the standard set-1 scancodes.
#define SCANCODE_RELEASE   0x80

static uint8_t  g_Buffer[KEYBOARD_BUFFER_SIZE];
static size_t   g_Head = 0;
static size_t   g_Tail = 0;
static size_t   g_Count = 0;
static int      g_Initialized = 0;
static int      g_Escape = 0;   // pending E0 prefix (extended scancodes)
static int      g_PauseBytes = 0; // remaining Pause-sequence bytes to swallow
static int      g_PendingSigint = 0; // Ctrl+C seen in IRQ1, delivered in keyboard_read
static uint8_t  g_EchoBuf[128];
static size_t   g_EchoHead = 0;
static size_t   g_EchoTail = 0;
static int      g_LShift = 0;
static int      g_RShift = 0;
static int      g_Ctrl = 0;
static int      g_Alt = 0;

// Extended sentinels for GUI-level shortcuts (see keyboard.h):
// 0x90 Alt+Tab, 0x91 Alt+Shift+Tab, 0x92 Alt+F4, 0x93 F10,
// 0x94 Ctrl+Shift+C (copy), 0x95 Ctrl+Shift+V (paste).
#define KEYCODE_ALT_TAB   0x90 // Alt+Tab: next app
#define KEYCODE_ALT_STAB  0x91 // Alt+Shift+Tab: previous app
#define KEYCODE_ALT_F4    0x92 // Alt+F4: close focused window
#define KEYCODE_F10       0x93 // F10: focus/activate the app menubar
#define KEYCODE_COPY      0x94 // Ctrl+Shift+C: copy GUI selection
#define KEYCODE_PASTE     0x95 // Ctrl+Shift+V: paste GUI clipboard

// Console termios state (defaults: raw byte delivery, no echo, no ISIG).
#define KB_ICANON 0x01
#define KB_ECHO   0x02
#define KB_ISIG   0x04
static uint32_t g_TermiosFlags = 0;
static char     g_LineBuf[256];
static int      g_LineLen = 0;

uint32_t keyboard_termios_flags(void)
{
    return g_TermiosFlags;
}

void keyboard_set_termios_flags(uint32_t flags)
{
    int wasCanon = (g_TermiosFlags & KB_ICANON) != 0;
    g_TermiosFlags = flags & (KB_ICANON | KB_ECHO | KB_ISIG);
    if (wasCanon && !(flags & KB_ICANON))
        g_LineLen = 0; // discard partial canonical line on mode switch
}

// Sentinel bytes delivered to userland for extended keys (editor use).
#define KEYCODE_UP      0x81
#define KEYCODE_DOWN    0x82
#define KEYCODE_RIGHT   0x83
#define KEYCODE_LEFT    0x84
#define KEYCODE_HOME    0x85
#define KEYCODE_END     0x86
#define KEYCODE_PGUP    0x87
#define KEYCODE_PGDN    0x88
#define KEYCODE_DELETE  0x89

// Map an unshifted ASCII char to its shifted variant.
static uint8_t keyboard_shifted(uint8_t ascii)
{
    if (ascii >= 'a' && ascii <= 'z')
        return (uint8_t)(ascii - 'a' + 'A');
    switch (ascii)
    {
        case '1': return '!'; case '2': return '@'; case '3': return '#';
        case '4': return '$'; case '5': return '%'; case '6': return '^';
        case '7': return '&'; case '8': return '*'; case '9': return '(';
        case '0': return ')'; case '-': return '_'; case '=': return '+';
        case '[': return '{'; case ']': return '}'; case ';': return ':';
        case '\'': return '"'; case '`': return '~'; case '\\': return '|';
        case ',': return '<'; case '.': return '>'; case '/': return '?';
        default: return ascii;
    }
}

// Set 1 scancode -> ASCII for unshifted keys. 0 means no printable mapping.
// (keyboard_enqueue below is the single funnel for IRQ1 make-key delivery,
// canonical-line flush and keyboard_enqueue_byte/wheel sentinels; it also
// mirrors every delivered byte into the unified input queue.)
// Index is the raw scancode (0..0x7F).
static const uint8_t g_ScanToAscii[128] = {
    /* 0x00 */ 0,   0,   '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    /* 0x10 */ 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0,   'a',  's',
    /* 0x20 */ 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0,  '\\', 'z', 'x', 'c',  'v',
    /* 0x30 */ 'b', 'n', 'm', ',', '.', '/', 0,   '*', 0,   ' ', 0,   0,    0,   0,   0,    0,
    /* 0x40 */ 0,   0,   0,   0,   0,   0,   0,   '7', '8', '9', '-', '4',  '5', '6', '+',  '1',
    /* 0x50 */ '2', '3', '0', '.', 0,   0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,
    /* 0x60 */ 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,
    /* 0x70 */ 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0
};

static void keyboard_enqueue(uint8_t byte)
{
    // Producers run in IRQ1/IRQ11/syscall contexts; the consumer updates
    // the same counters in process context. Serialize count/tail updates.
    i686_DisableInterrupts();
    if (g_Count >= KEYBOARD_BUFFER_SIZE)
    {
        i686_EnableInterrupts();
        return;   // full: drop the newest byte
    }

    g_Buffer[g_Tail] = byte;
    g_Tail = (g_Tail + 1) % KEYBOARD_BUFFER_SIZE;
    g_Count++;
    i686_EnableInterrupts();
    input_enqueue_key(byte);
}

// Canonical echo is queued here in IRQ1 and flushed by keyboard_read() in
// process context: VGA_putc from IRQ can interleave with an interrupted
// task's own VGA output and corrupt both streams.
static void keyboard_echo_push(uint8_t c)
{
    size_t nx = (g_EchoTail + 1) % sizeof(g_EchoBuf);
    if (nx == g_EchoHead)
        return; // full: drop echo (best-effort display only)
    g_EchoBuf[g_EchoTail] = c;
    g_EchoTail = nx;
}

static void keyboard_echo_drain(void)
{
    for (;;)
    {
        i686_DisableInterrupts();
        if (g_EchoHead == g_EchoTail)
        {
            i686_EnableInterrupts();
            return;
        }
        uint8_t c = g_EchoBuf[g_EchoHead];
        g_EchoHead = (g_EchoHead + 1) % sizeof(g_EchoBuf);
        i686_EnableInterrupts();
        VGA_putc((char)c);
    }
}

static void keyboard_handle_extended(uint8_t code)
{
    // E0-prefixed keys: map the few we care about to conventional control
    // sequences / printable characters. Unknown ones are ignored.
    switch (code)
    {
        case 0x1C:  keyboard_enqueue('\n'); break;  // keypad enter
        case 0x35:  keyboard_enqueue('/');  break;  // keypad divide
        case 0x48:  keyboard_enqueue(KEYCODE_UP); break;
        case 0x50:  keyboard_enqueue(KEYCODE_DOWN); break;
        case 0x4D:  keyboard_enqueue(KEYCODE_RIGHT); break;
        case 0x4B:  keyboard_enqueue(KEYCODE_LEFT); break;
        case 0x47:  keyboard_enqueue(KEYCODE_HOME); break;
        case 0x4F:  keyboard_enqueue(KEYCODE_END); break;
        case 0x49:  keyboard_enqueue(KEYCODE_PGUP); break;
        case 0x51:  keyboard_enqueue(KEYCODE_PGDN); break;
        case 0x53:  keyboard_enqueue(KEYCODE_DELETE); break;
        default:    break;
    }
}

void keyboard_irq_handler(Registers* regs)
{
    (void)regs;

    // Read all keyboard bytes the controller has pending. Status bit 5 marks
    // data from the AUX (mouse) port: stop there and leave those bytes for
    // IRQ12 — decoding mouse packets as scancodes latches stuck Ctrl/Shift.
    while (1)
    {
        uint8_t status = i686_inb(PS2_STATUS_PORT);
        if (!(status & 0x01) || (status & 0x20))
            break;
        uint8_t scancode = i686_inb(PS2_DATA_PORT);

        if (g_PauseBytes > 0)
        {
            // Swallow the rest of a Pause sequence (E1 1D 45 ...): the
            // bytes may not have arrived yet, so consume them across IRQ
            // invocations instead of reading the port blindly (which ate
            // unrelated traffic and left 0x1D to latch Ctrl).
            g_PauseBytes--;
            continue;
        }
        if (scancode == 0xE0)
        {
            g_Escape = 1;
            continue;
        }
        if (scancode == 0xE1)
        {
            g_PauseBytes = 2;
            g_Escape = 0;
            continue;
        }

        if (g_Escape)
        {
            g_Escape = 0;
            if (!(scancode & SCANCODE_RELEASE))
                keyboard_handle_extended(scancode);
            continue;
        }

        // Track Shift keys (make 0x2A/0x36, break 0xAA/0xB6).
        if (scancode == 0x2A) { g_LShift = 1; continue; }
        if (scancode == 0x36) { g_RShift = 1; continue; }
        if (scancode == 0xAA) { g_LShift = 0; continue; }
        if (scancode == 0xB6) { g_RShift = 0; continue; }

        // Track Ctrl (make 0x1D, break 0x9D).
        if (scancode == 0x1D) { g_Ctrl = 1; continue; }
        if (scancode == 0x9D) { g_Ctrl = 0; continue; }

        // Track Alt (make 0x38, break 0xB8).
        if (scancode == 0x38) { g_Alt = 1; continue; }
        if (scancode == 0xB8) { g_Alt = 0; continue; }

        // Alt+Tab / Alt+Shift+Tab: deliver a GUI app-switch sentinel.
        if (g_Alt && scancode == 0x0F)
        {
            keyboard_enqueue((g_LShift || g_RShift) ? KEYCODE_ALT_STAB : KEYCODE_ALT_TAB);
            continue;
        }
        // Alt+F4: close the focused GUI window.
        if (g_Alt && scancode == 0x3E)
        {
            keyboard_enqueue(KEYCODE_ALT_F4);
            continue;
        }
        // F10: activate the GUI menubar (release is filtered below).
        if (scancode == 0x44)
        {
            keyboard_enqueue(KEYCODE_F10);
            continue;
        }

        // Escape key (make 0x01).
        if (scancode == 0x01) { keyboard_enqueue(0x1B); continue; }

        // Ignore key-release codes for ordinary keys.
        if (scancode & SCANCODE_RELEASE)
            continue;

        uint8_t ascii = (scancode < 128) ? g_ScanToAscii[scancode] : 0;
        // Ctrl+Shift+C / Ctrl+Shift+V: GUI copy/paste sentinels (intercepted
        // before Ctrl+C can become SIGINT or Ctrl+V a control byte).
        if (g_Ctrl && (g_LShift || g_RShift))
        {
            if (ascii == 'c') { keyboard_enqueue(KEYCODE_COPY); continue; }
            if (ascii == 'v') { keyboard_enqueue(KEYCODE_PASTE); continue; }
        }
        if (g_Ctrl && ascii >= 'a' && ascii <= 'z')
        {
            if (ascii == 'c' && (g_TermiosFlags & KB_ISIG))
            {
                // Defer: fatal signal teardown must not run in IRQ1.
                // keyboard_read() delivers it in process context.
                g_PendingSigint = 1;
            }
            else
            {
                keyboard_enqueue((uint8_t)(ascii - 'a' + 1));
            }
            continue;
        }
        if (ascii != 0 && (g_LShift || g_RShift))
            ascii = keyboard_shifted(ascii);
        if (ascii == 0)
            continue;

        if (g_TermiosFlags & KB_ICANON)
        {
            // Canonical mode: buffer until Enter, then deliver the line.
            if (ascii == '\n')
            {
                for (int i = 0; i < g_LineLen; i++)
                    keyboard_enqueue((uint8_t)g_LineBuf[i]);
                keyboard_enqueue('\n');
                g_LineLen = 0;
                if (g_TermiosFlags & KB_ECHO)
                    keyboard_echo_push('\n');
            }
            else if (ascii == '\b' || ascii == 0x7F)
            {
                if (g_LineLen > 0)
                {
                    g_LineLen--;
                    if (g_TermiosFlags & KB_ECHO)
                    {
                        keyboard_echo_push('\b');
                        keyboard_echo_push(' ');
                        keyboard_echo_push('\b');
                    }
                }
            }
            else if ((ascii >= 32 && ascii <= 126) || ascii == '\t')
            {
                if (g_LineLen < (int)sizeof(g_LineBuf))
                {
                    g_LineBuf[g_LineLen++] = (char)ascii;
                    if (g_TermiosFlags & KB_ECHO)
                        keyboard_echo_push((uint8_t)ascii);
                }
            }
            continue;
        }

        keyboard_enqueue(ascii);
    }
}

void keyboard_enqueue_byte(uint8_t byte)
{
    keyboard_enqueue(byte);
}

size_t keyboard_read(uint8_t* data, size_t size)
{
    // Deliver a Ctrl+C deferred from IRQ1 (process context is safe for
    // fatal-signal teardown; may not return if it kills this task).
    if (g_PendingSigint && (g_TermiosFlags & KB_ISIG))
    {
        g_PendingSigint = 0;
        keyboard_echo_drain();
        Scheduler_SignalCurrent(2); // SIGINT
    }
    keyboard_echo_drain();

    size_t read = 0;
    i686_DisableInterrupts();
    while (read < size && g_Count > 0)
    {
        data[read++] = g_Buffer[g_Head];
        g_Head = (g_Head + 1) % KEYBOARD_BUFFER_SIZE;
        g_Count--;
    }
    i686_EnableInterrupts();
    return read;
}

size_t keyboard_available(void)
{
    i686_DisableInterrupts();
    size_t n = g_Count;
    i686_EnableInterrupts();
    return n;
}

void keyboard_flush(void)
{
    i686_DisableInterrupts();
    g_Head = 0;
    g_Tail = 0;
    g_Count = 0;
    g_Escape = 0;
    g_PauseBytes = 0;
    g_PendingSigint = 0;
    g_EchoHead = 0;
    g_EchoTail = 0;
    g_LineLen = 0;
    i686_EnableInterrupts();
}

void keyboard_initialize(void)
{
    if (g_Initialized)
        return;
    g_Initialized = 1;

    keyboard_flush();

    // Disable the device while we reconfigure the controller.
    i686_outb(PS2_CMD_PORT, 0xAD);
    i686_iowait();

    // Flush any stale bytes in the output buffer.
    while (i686_inb(PS2_STATUS_PORT) & 1)
        (void)i686_inb(PS2_DATA_PORT);

    // Re-enable the keyboard port. The i8042 controller translates set 2
    // scancodes to set 1 by default, which matches g_ScanToAscii.
    i686_outb(PS2_CMD_PORT, 0xAE);
    i686_iowait();

    // Drain any bytes the device put out during re-enable.
    while (i686_inb(PS2_STATUS_PORT) & 1)
        (void)i686_inb(PS2_DATA_PORT);

    i686_IRQ_RegisterHandler(IRQ_KEYBOARD, keyboard_irq_handler);
    i8259_GetDriver()->Unmask(IRQ_KEYBOARD);

    log_info(MODULE, "PS/2 keyboard ready on IRQ %d", IRQ_KEYBOARD);
}
