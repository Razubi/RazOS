// cat - print files to stdout (standalone version of the shell builtin).
#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <string.h>

static int copy_fd(int fd)
{
    char buf[256];
    int retries = 0;
    for (;;)
    {
        int n = read(fd, buf, sizeof(buf));
        if (n > 0)
        {
            retries = 0;
            int done = 0;
            while (done < n)
            {
                int w = write(FD_STDOUT, buf + done, (unsigned int)(n - done));
                if (w <= 0)
                    return 1;
                done += w;
            }
        }
        else if (retries < 2000)
        {
            // Non-blocking stdin/pipe: poll briefly before treating as EOF.
            retries++;
            yield();
        }
        else
        {
            break;
        }
    }
    return 0;
}

int main(int argc, char** argv, char** envp)
{
    (void)envp;
    int status = 0;

    if (argc < 2)
    {
        return copy_fd(FD_STDIN);
    }

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-") == 0)
        {
            if (copy_fd(FD_STDIN) != 0)
                status = 1;
            continue;
        }
        int fd = open(argv[i]);
        if (fd < 0)
        {
            printf("cat: cannot open '%s'\n", argv[i]);
            status = 1;
            continue;
        }
        if (copy_fd(fd) != 0)
            status = 1;
        close(fd);
    }
    return status;
}
