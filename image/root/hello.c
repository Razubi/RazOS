// Demo C program for the on-OS TCC toolchain.
// Inside RazOS:
//   tcc /hello.c -o /hello.elf
//   run /hello.elf RazOS
#include <stdio.h>

int main(int argc, char** argv)
{
    printf("Hello from C on RazOS!\n");
    printf("argc = %d\n", argc);
    for (int i = 0; i < argc; i++)
        printf("  argv[%d] = %s\n", i, argv[i] ? argv[i] : "(null)");
    return 0;
}
