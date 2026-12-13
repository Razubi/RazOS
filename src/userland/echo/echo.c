// echo - print arguments (standalone version of the shell builtin).
#include <stdio.h>
#include <unistd.h>
#include <string.h>

int main(int argc, char** argv, char** envp)
{
    (void)envp;
    int start = 1;
    int newline = 1;
    if (argc > 1 && strcmp(argv[1], "-n") == 0)
    {
        start = 2;
        newline = 0;
    }
    for (int i = start; i < argc; i++)
    {
        if (i > start)
            putchar(' ');
        printf("%s", argv[i]);
    }
    if (newline)
        putchar('\n');
    return 0;
}
