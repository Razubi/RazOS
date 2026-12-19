/*
 * arakio.c - Arakio, a civilization management game for RazOS.
 *
 * Runs as a regular userland program inside the GUI terminal window:
 * stdout renders a status screen with ANSI escapes (the GUI terminal
 * understands cursor-home / erase-line / SGR colors), stdin receives
 * the raw keystrokes the GUI forwards to the focused terminal.
 *
 * Bare-minimum gameplay loop: 4 settlers with hunger/health, 4 tasks,
 * 4 stockpiled resources. Each game turn (100 ms) settlers eat, work
 * and starve. Player assigns tasks; losing all settlers ends the game.
 *
 * Controls: 1-4 select settler, g/h/b/r assign task, q quit.
 *
 * Copyright (C) 2026 Arakio Project
 */

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <syscall.h>

#define NSETTLERS   4
#define TURN_TICKS  10 /* 100 ms per game turn (100 Hz timer) */
#define LINE_MAX    80

enum {
    TASK_IDLE = 0,
    TASK_GATHER, /* +1 wood  every 8 turns  */
    TASK_HUNT,   /* +2 food  every 10 turns */
    TASK_BUILD,  /* +1 stone every 12 turns */
    TASK_REST    /* -hunger / +health       */
};

static const char* kTaskName[] = { "IDLE", "GATHER", "HUNT", "BUILD", "REST" };

typedef struct {
    const char* name;
    int hunger;   /* 0..100, 100 = starving */
    int health;   /* 0..100, 0 = dead       */
    int task;
    int alive;
    int tick;     /* per-settler turn counter, paces task yields */
} Settler;

static Settler g_s[NSETTLERS];
static int g_food, g_wood, g_gold, g_stone;
static int g_turn;
static int g_sel;
static int g_over;
static int g_quit;
static char g_msg[64];

/* ------------------------------------------------------------------ */
/* Line builder: printf() has no width/precision support in RazOS, so */
/* screen lines are assembled by hand with padding helpers.           */
/* ------------------------------------------------------------------ */
static char g_line[LINE_MAX];
static int g_len;

static void lb_init(void)
{
    g_len = 0;
    g_line[0] = '\0';
}

static void lb_add(const char* s)
{
    while (*s && g_len < LINE_MAX - 1)
        g_line[g_len++] = *s++;
    g_line[g_len] = '\0';
}

/* Format v into buf (reversed digit order), return digit count. */
static int lb_fmt(char* buf, int cap, int v, int* neg)
{
    int i = 0;

    *neg = 0;
    if (v < 0) { *neg = 1; v = -v; }
    if (v == 0) buf[i++] = '0';
    while (v > 0 && i < cap - 1) {
        buf[i++] = (char)('0' + (v % 10));
        v /= 10;
    }
    return i;
}

static void lb_num(int v)
{
    char buf[12];
    int i, neg;

    i = lb_fmt(buf, sizeof(buf), v, &neg);
    if (neg)
        lb_add("-");
    while (i > 0) {
        char c[2];
        c[0] = buf[--i];
        c[1] = '\0';
        lb_add(c);
    }
}

/* Right-aligned number in width w. */
static void lb_numw(int v, int w)
{
    char buf[12];
    int i, neg, len;

    i = lb_fmt(buf, sizeof(buf), v, &neg);
    len = i + neg;
    while (len < w) { lb_add(" "); len++; }
    lb_num(v);
}

/* Left-aligned string in width w. */
static void lb_strw(const char* s, int w)
{
    int n = 0;
    while (s[n]) n++;
    lb_add(s);
    while (n < w) { lb_add(" "); n++; }
}

/* Progress bar: [====    ] with 10 slots. */
static void lb_bar(int val, int max)
{
    int i, n = 0;

    if (max > 0) n = (val * 10) / max;
    if (n > 10) n = 10;
    if (n < 0) n = 0;
    lb_add("[");
    for (i = 0; i < 10; i++)
        lb_add(i < n ? "=" : " ");
    lb_add("]");
}

static void lb_flush(void)
{
    /* Erase to end of line so stale columns never survive a redraw. */
    printf("%s\x1b[K\n", g_line);
}

static void set_msg(const char* m)
{
    snprintf(g_msg, sizeof(g_msg), "%s", m);
}

/* ------------------------------------------------------------------ */
/* Drawing                                                            */
/* ------------------------------------------------------------------ */
static void draw(void)
{
    int i, pop = 0;

    for (i = 0; i < NSETTLERS; i++)
        if (g_s[i].alive)
            pop++;

    /* Home the cursor: every frame rewrites the same rows in place. */
    printf("\x1b[H");

    /* Row 0: title. */
    lb_init();
    lb_add("\x1b[33;1m ARAKIO\x1b[0m - Civilization Management");
    lb_add("    Turn ");
    lb_num(g_turn);
    lb_add("  Pop ");
    lb_num(pop);
    lb_flush();

    lb_init();
    lb_add("----------------------------------------------------------");
    lb_flush();

    /* Resources. */
    lb_init();
    lb_add(g_food <= 10 ? "\x1b[31m Food\x1b[0m " : " Food ");
    lb_bar(g_food, 100);
    lb_add("  ");
    lb_numw(g_food, 4);
    lb_add("    Wood ");
    lb_bar(g_wood, 100);
    lb_add("  ");
    lb_numw(g_wood, 4);
    lb_flush();

    lb_init();
    lb_add(" Gold ");
    lb_bar(g_gold, 100);
    lb_add("  ");
    lb_numw(g_gold, 4);
    lb_add("    Stone ");
    lb_bar(g_stone, 100);
    lb_add("  ");
    lb_numw(g_stone, 4);
    lb_flush();

    lb_init();
    lb_add("----------------------------------------------------------");
    lb_flush();

    /* Settler table. */
    lb_init();
    lb_add(" Settler  Hunger  Health  Task");
    lb_flush();

    for (i = 0; i < NSETTLERS; i++) {
        Settler* s = &g_s[i];

        lb_init();
        if (i == g_sel)
            lb_add("\x1b[1m");
        lb_add(" ");
        lb_num(i + 1);
        lb_add("  ");
        lb_strw(s->name, 6);
        if (!s->alive) {
            lb_add("\x1b[31m  DEAD\x1b[0m");
        } else {
            if (s->hunger >= 80)
                lb_add("\x1b[31m");
            lb_numw(s->hunger, 5);
            if (s->hunger >= 80)
                lb_add(i == g_sel ? "\x1b[37;1m" : "\x1b[0m");
            lb_numw(s->health, 8);
            lb_add("  ");
            lb_add(kTaskName[s->task]);
            if (i == g_sel)
                lb_add("\x1b[0m");
        }
        lb_flush();
    }

    lb_init();
    lb_add("----------------------------------------------------------");
    lb_flush();

    /* Command line. */
    lb_init();
    lb_add(" Sel:");
    lb_num(g_sel + 1);
    lb_add(" ");
    lb_add(g_s[g_sel].name);
    lb_add("   [g]ather [h]unt [b]uild [r]est [q]uit");
    lb_flush();

    /* Message line. */
    lb_init();
    lb_add("\x1b[36m ");
    lb_add(g_msg);
    lb_add("\x1b[0m");
    lb_flush();
}

/* ------------------------------------------------------------------ */
/* Game logic                                                          */
/* ------------------------------------------------------------------ */
static void assign_task(int settler, int task)
{
    if (!g_s[settler].alive) {
        set_msg("That settler is dead.");
        return;
    }
    g_s[settler].task = task;
    snprintf(g_msg, sizeof(g_msg), "%s now %s.",
             g_s[settler].name, kTaskName[task]);
}

static void advance_turn(void)
{
    int i, pop = 0;
    const char* death = NULL;

    g_turn++;

    for (i = 0; i < NSETTLERS; i++) {
        Settler* s = &g_s[i];

        if (!s->alive)
            continue;
        s->tick++;

        /* Hunger rises every 5 turns; eating (when food is left)
         * drops it back down. */
        if (s->tick % 5 == 0 && s->hunger < 100)
            s->hunger++;
        if (s->hunger >= 60 && g_food > 0 && s->tick % 10 == 0) {
            g_food--;
            s->hunger -= 40;
            if (s->hunger < 0)
                s->hunger = 0;
        }

        switch (s->task) {
        case TASK_GATHER:
            if (s->tick % 8 == 0 && g_wood < 999)
                g_wood++;
            break;
        case TASK_HUNT:
            if (s->tick % 10 == 0 && g_food < 998)
                g_food += 2;
            break;
        case TASK_BUILD:
            if (s->tick % 12 == 0 && g_stone < 999)
                g_stone++;
            break;
        case TASK_REST:
            if (s->tick % 4 == 0) {
                if (s->hunger > 0)
                    s->hunger--;
                if (s->health < 100)
                    s->health += 2;
            }
            break;
        default:
            break;
        }

        /* Starvation damages health; the dead are buried. */
        if (s->hunger >= 100 && s->tick % 5 == 0) {
            s->health -= 4;
            if (s->health <= 0) {
                s->health = 0;
                s->alive = 0;
                death = s->name;
            }
        }

        if (s->alive)
            pop++;
    }

    if (death)
        snprintf(g_msg, sizeof(g_msg), "%s has starved to death!", death);

    if (pop == 0 && !g_over) {
        g_over = 1;
        set_msg("All settlers perished. Press q to exit.");
    }
}

static void handle_key(unsigned char ch)
{
    if (ch >= 0x80)
        return; /* extended-key sentinel: arrows, wheel, ... */

    if (ch == 'q' || ch == 'Q' || ch == 3) { /* q or Ctrl+C */
        g_quit = 1;
        return;
    }

    if (ch >= '1' && ch <= '4') {
        g_sel = ch - '1';
        return;
    }

    switch (ch) {
    case 'g': case 'G': assign_task(g_sel, TASK_GATHER); break;
    case 'h': case 'H': assign_task(g_sel, TASK_HUNT);   break;
    case 'b': case 'B': assign_task(g_sel, TASK_BUILD);  break;
    case 'r': case 'R': assign_task(g_sel, TASK_REST);   break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* Entry point                                                         */
/* ------------------------------------------------------------------ */
int main(int argc, char** argv, char** envp)
{
    uint32_t next;
    unsigned char ch;
    int acted;

    (void)argc;
    (void)argv;
    (void)envp;

    /* Starting state. */
    g_s[0].name = "Alde";  g_s[0].hunger = 20; g_s[0].health = 90;  g_s[0].task = TASK_GATHER;
    g_s[1].name = "Borin"; g_s[1].hunger = 5;  g_s[1].health = 80;  g_s[1].task = TASK_HUNT;
    g_s[2].name = "Cael";  g_s[2].hunger = 95; g_s[2].health = 30;  g_s[2].task = TASK_REST;
    g_s[3].name = "Dalia"; g_s[3].hunger = 45; g_s[3].health = 100; g_s[3].task = TASK_BUILD;
    for (int i = 0; i < NSETTLERS; i++) {
        g_s[i].alive = 1;
        g_s[i].tick = i; /* stagger task yields */
    }

    g_food = 50;
    g_wood = 100;
    g_gold = 5;
    g_stone = 0;
    g_turn = 0;
    g_sel = 0;
    g_over = 0;
    g_quit = 0;
    set_msg("Select 1-4, assign g/h/b/r, q quits.");

    /* Full clear once; afterwards frames redraw in place from home. */
    printf("\x1b[2J");
    draw();

    next = get_ticks() + TURN_TICKS;
    while (!g_quit) {
        acted = 0;
        /* read_raw (not read): read() retries on EAGAIN and would block
         * the game loop until a key arrives. */
        while (read_raw(FD_STDIN, &ch, 1) > 0) {
            handle_key(ch);
            acted = 1;
        }
        if (g_quit)
            break;

        if ((int32_t)(get_ticks() - next) >= 0) {
            if (!g_over)
                advance_turn();
            next += TURN_TICKS;
            draw();
        } else if (acted) {
            draw();
        }

        yield();
    }

    printf("\x1b[0m\x1b[2J");
    printf("[arakio] left the camp at turn %d\n", g_turn);
    return 0;
}
