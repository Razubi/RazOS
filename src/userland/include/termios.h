#pragma once
#include <stdint.h>
#include <syscall.h> // ICANON / TECHO / TISIG, TCGETS / TCSETS

typedef struct {
    uint32_t c_lflag; // ICANON | TECHO | TISIG
} termios;

int tcgetattr(int fd, termios* termios_p);
int tcsetattr(int fd, int action, const termios* termios_p);
#define TCSANOW 0
