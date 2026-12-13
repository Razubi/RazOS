// ls - list directory entries (standalone version of the shell builtin).
#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <string.h>

static int list_one(const char* path)
{
    SyscallStat st;
    if (stat(path, &st) == 0 && !st.isDir)
    {
        printf("  %u %s\n", st.size, path);
        return 0;
    }

    SyscallDirent ent;
    unsigned int index = 0;
    int found = 0;
    for (;;)
    {
        int r = readdir(path, index, &ent);
        if (r == 0)
            break;
        if (r < 0)
        {
            printf("ls: cannot read '%s'\n", path);
            return 1;
        }
        if (ent.isDir)
            printf("  <DIR>  %s\n", ent.name);
        else
            printf("  %u %s\n", ent.size, ent.name);
        found++;
        index++;
        if (index > 256)
            break;
    }
    if (!found)
        printf("(empty) %s\n", path);
    return 0;
}

int main(int argc, char** argv, char** envp)
{
    (void)envp;
    int status = 0;
    if (argc < 2)
    {
        status = list_one(".");
    }
    else
    {
        for (int i = 1; i < argc; i++)
        {
            if (list_one(argv[i]) != 0)
                status = 1;
        }
    }
    return status;
}
