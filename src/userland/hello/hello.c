#include <stdio.h>
#include <unistd.h>
#include <syscall.h>

// A minimal ring-3 program. It exercises write(), get_ticks(), yield() and
// read() through the int 0x80 syscall interface - no kernel functions are
// called directly.

int main(int argc, char** argv, char** envp)
{
    (void)envp;

    puts("[USER] Hello from userland!");
    printf("[USER] argc=%d\n", argc);
    for (int i = 0; i < argc; i++)
        printf("[USER] argv[%d]=%s\n", i, argv[i] ? argv[i] : "(null)");

    // Also emit a debug-port line so headless QEMU runs can confirm execution.
    const char* dbg = "[USER] running at ring 3\n";
    int dbg_len = 0;
    while (dbg[dbg_len])
        dbg_len++;
    (void)write(FD_DEBUG, dbg, dbg_len);

    uint32_t start = get_ticks();
    printf("[USER] tick at start: %u\n", start);

    for (int i = 0; i < 3; i++)
    {
        printf("[USER] iteration %d, tick %u\n", i, get_ticks());
        yield();
    }

    puts("[USER] reading a line (non-blocking); echo until newline:");
    char c;
    int count;
    do
    {
        count = read(FD_STDIN, &c, 1);
        if (count == 1)
            putchar(c);
        else if (count == 0)
            yield(); // No input ready yet; yield instead of busy-spinning.
    } while (count == 1 && c != '\n');

    puts("\n[USER] done, exiting.");
    return 0;
}
