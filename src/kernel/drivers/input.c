#include "input.h"
#include <stddef.h>
#include <arch/i686/io.h>
#include <scheduler/scheduler.h>
#include <debug.h>

// Fixed ring, IRQ-safe producers. Single consumer context (syscall) plus
// IRQ producers: dequeue runs with interrupts disabled, enqueue only ever
// appends at the tail / bumps counters, so no lock is needed on 1 CPU.
static InputEvent g_Queue[INPUT_QUEUE_SIZE];
static uint32_t g_Head = 0;   // next dequeue index
static uint32_t g_Tail = 0;   // next enqueue index
static uint32_t g_Count = 0;  // events buffered
static uint32_t g_Seq = 0;    // per-event sequence, increments per enqueue
static uint32_t g_Drops = 0;  // events dropped on overflow (newest dropped)

void input_initialize(void)
{
    g_Head = 0;
    g_Tail = 0;
    g_Count = 0;
    g_Seq = 0;
    g_Drops = 0;
}

static int input_push(InputEvent* ev)
{
    if (g_Count >= INPUT_QUEUE_SIZE)
    {
        g_Drops++; // drop newest: producer never blocks (may be IRQ context)
        return 0;
    }
    ev->seq = ++g_Seq;
    ev->ticks = Scheduler_GetTicks();
    g_Queue[g_Tail] = *ev;
    g_Tail = (g_Tail + 1) % INPUT_QUEUE_SIZE;
    g_Count++;
    return 1;
}

void input_enqueue_key(uint8_t key)
{
    InputEvent ev;
    ev.type = INPUT_EVENT_KEY;
    ev.x = 0;
    ev.y = 0;
    ev.dx = 0;
    ev.dy = 0;
    ev.wheel = 0;
    ev.buttons = 0;
    ev.pressed = 0;
    ev.released = 0;
    ev.key = (int)key;
    (void)input_push(&ev);
}

void input_enqueue_mouse(int x, int y, int dx, int dy, int wheel,
                         int buttons, int pressed, int released)
{
    InputEvent ev;
    ev.type = INPUT_EVENT_MOUSE;
    ev.x = x;
    ev.y = y;
    ev.dx = dx;
    ev.dy = dy;
    ev.wheel = wheel;
    ev.buttons = buttons;
    ev.pressed = pressed;
    ev.released = released;
    ev.key = 0;
    (void)input_push(&ev);
}

int input_next(InputEvent* out)
{
    if (out == NULL)
        return 0;

    i686_DisableInterrupts();
    if (g_Count == 0)
    {
        i686_EnableInterrupts();
        return 0;
    }
    *out = g_Queue[g_Head];
    g_Head = (g_Head + 1) % INPUT_QUEUE_SIZE;
    g_Count--;
    i686_EnableInterrupts();
    // Wheel observability for queue consumers (the SYS_MOUSE poll path
    // logs its own line in mouse_poll): one line per wheel event dequeued.
    if (out->type == INPUT_EVENT_MOUSE && out->wheel != 0)
        log_info("INPUT", "wheel delta=%d x=%d y=%d", out->wheel, out->x, out->y);
    return 1;
}

uint32_t input_dropped_count(void)
{
    return g_Drops;
}
