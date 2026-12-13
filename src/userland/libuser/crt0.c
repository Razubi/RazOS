#include <unistd.h>

// Entry point of every user program. It is linked first so that it sits at the
// program's load address / ELF entry point.
//
// Initial stack layout established by the kernel before first entry:
//   [esp + 0]  return address (0)
//   [esp + 4]  argc
//   [esp + 8]  argv
//   [esp + 12] envp
// so _start can be an ordinary cdecl function.
extern int main(int argc, char** argv, char** envp);

// Defined here; the initial value is set from envp in _start (see unistd.h).
char** environ = 0;

void _start(int argc, char** argv, char** envp)
{
    environ = envp;
    int status = main(argc, argv, envp);

    // A program that returns from main terminates with that status.
    exit(status);

    for (;;);
}
