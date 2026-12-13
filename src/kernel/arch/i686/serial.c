#include "serial.h"
#include <arch/i686/io.h>
#include <arch/i686/irq.h>
#include <arch/i686/i8259.h>
#include <debug.h>

#define MODULE         "SERIAL"
#define IRQ_SERIAL     4

// 16550 register offsets from the base port.
#define UART_RBR       0   // receive buffer  (read)
#define UART_THR       0   // transmit holding (write)
#define UART_IER       1   // interrupt enable
#define UART_IIR       2   // interrupt identification
#define UART_FCR       2   // FIFO control (write)
#define UART_LCR       3   // line control
#define UART_MCR       4   // modem control
#define UART_LSR       5   // line status
#define UART_MSR       6   // modem status
#define UART_SCR       7   // scratch
#define UART_DLL       0   // divisor latch low  (DLAB=1)
#define UART_DLH       1   // divisor latch high (DLAB=1)

#define LCR_8N1        0x03
#define LCR_DLAB       0x80
#define FCR_ENABLE     0x01
#define FCR_CLEAR_RX   0x02
#define FCR_CLEAR_TX   0x04
#define IER_RX         0x01
#define IER_THR_EMPTY  0x02
#define LSR_THRE       0x20
#define LSR_DR         0x01

static uint8_t  g_Buffer[SERIAL_BUFFER_SIZE];
static size_t   g_Head = 0;
static size_t   g_Tail = 0;
static size_t   g_Count = 0;
static int      g_Initialized = 0;

static void serial_enqueue(uint8_t byte)
{
    if (g_Count >= SERIAL_BUFFER_SIZE)
        return;
    g_Buffer[g_Tail] = byte;
    g_Tail = (g_Tail + 1) % SERIAL_BUFFER_SIZE;
    g_Count++;
}

void serial_putc(char c)
{
    // Wait for the transmit holding register to be empty, then write.
    while (!(i686_inb(SERIAL_COM1_PORT + UART_LSR) & LSR_THRE))
        ;
    i686_outb(SERIAL_COM1_PORT + UART_THR, (uint8_t)c);
}

void serial_puts(const char* str)
{
    while (*str)
        serial_putc(*str++);
}

size_t serial_write(const uint8_t* data, size_t size)
{
    if (!g_Initialized)
        return 0;

    for (size_t i = 0; i < size; i++)
        serial_putc((char)data[i]);
    return size;
}

void serial_irq_handler(Registers* regs)
{
    (void)regs;

    // Drain the receive FIFO / buffer.
    while (i686_inb(SERIAL_COM1_PORT + UART_LSR) & LSR_DR)
        serial_enqueue(i686_inb(SERIAL_COM1_PORT + UART_RBR));
}

size_t serial_read(uint8_t* data, size_t size)
{
    size_t read = 0;
    while (read < size && g_Count > 0)
    {
        data[read++] = g_Buffer[g_Head];
        g_Head = (g_Head + 1) % SERIAL_BUFFER_SIZE;
        g_Count--;
    }
    return read;
}

size_t serial_available(void)
{
    return g_Count;
}

void serial_flush(void)
{
    g_Head = 0;
    g_Tail = 0;
    g_Count = 0;
}

void serial_initialize(void)
{
    if (g_Initialized)
        return;
    g_Initialized = 1;
    serial_flush();

    uint16_t base = SERIAL_COM1_PORT;

    // 115200 baud / 8N1 / FIFO.
    i686_outb(base + UART_IER, 0x00);          // disable all interrupts
    i686_outb(base + UART_LCR, LCR_DLAB);      // enable divisor latch
    i686_outb(base + UART_DLL, 0x01);          // 115200 / 115200 = 1
    i686_outb(base + UART_DLH, 0x00);
    i686_outb(base + UART_LCR, LCR_8N1);       // 8 data bits, 1 stop, no parity
    i686_outb(base + UART_FCR, FCR_ENABLE | FCR_CLEAR_RX | FCR_CLEAR_TX);
    i686_outb(base + UART_MCR, 0x03);          // DTR + RTS
    i686_outb(base + UART_IER, IER_RX);        // enable received-data interrupt

    i686_IRQ_RegisterHandler(IRQ_SERIAL, serial_irq_handler);
    i8259_GetDriver()->Unmask(IRQ_SERIAL);

    log_info(MODULE, "COM1 serial ready on IRQ %d at 115200 8N1", IRQ_SERIAL);
}
