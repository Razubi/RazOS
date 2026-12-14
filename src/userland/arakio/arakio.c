/*
 * shell.c - Minimal Arachio shell for RazOS
 * Uses standard C library syscall wrappers (puts, printf, yield, exit)
 * Copyright (C) 2026 Arachio Project
 */

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <unistd.h>
#include <syscall.h>

int main(int argc, char** argv, char** envp)
{
    (void)argc;
    (void)argv;
    (void)envp;

    puts("[ARAKIO] Arachio Civilization Management");
    puts("[ARAKIO] -------------------------------");
    puts("[ARAKIO] Initializing game systems...");

    int turn = 0;

    while (1)
    {
        yield();

        turn++;
        if (turn % 10 == 0)
        {
            printf("[ARAKIO] Game turn %d\n", turn);
        }
    }

    return 0;
}
