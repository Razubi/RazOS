// tail - print last N lines of files (default 10). Usage: tail [-n N] [file...]
#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <stdlib.h>
#include <string.h>

static int write_all_fd(int fd, const char* buf, size_t len)
{
    size_t done = 0;
    while (done < len)
    {
        int w = write(fd, buf + done, len - done);
        if (w <= 0)
            return 1;
        done += (size_t)w;
    }
    return 0;
}

// Fallback for non-seekable input (stdin/pipe): read everything into memory.
static int tail_fallback(int fd, int maxLines)
{
    size_t cap = 8192;
    size_t len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf)
        return 1;
    for (;;)
    {
        if (len == cap)
        {
            size_t ncap = cap * 2;
            char* nb = (char*)realloc(buf, ncap);
            if (!nb)
            {
                free(buf);
                return 1;
            }
            buf = nb;
            cap = ncap;
        }
        int n = read(fd, buf + len, cap - len);
        if (n <= 0)
            break;
        len += (size_t)n;
    }

    // Find start of the last maxLines lines.
    size_t start = 0;
    if (maxLines <= 0)
    {
        start = len;
    }
    else
    {
        int lines = 0;
        // Skip a single trailing newline when counting lines from the end.
        size_t i = len;
        if (i > 0 && buf[i - 1] == '\n')
            i--;
        while (i > 0)
        {
            if (buf[i - 1] == '\n')
            {
                lines++;
                if (lines >= maxLines)
                    break;
            }
            i--;
        }
        start = i;
        if (lines < maxLines)
            start = 0;
    }

    int status = 0;
    if (len > start && write_all_fd(FD_STDOUT, buf + start, len - start) != 0)
        status = 1;
    free(buf);
    return status;
}

static int tail_fallback_from_start(int fd, int maxLines)
{
    if (lseek(fd, 0, SEEK_SET) < 0)
        return 1;
    return tail_fallback(fd, maxLines);
}

static int tail_stream(int fd, int maxLines)
{
    if (maxLines <= 0)
        return 0;

    int size = lseek(fd, 0, SEEK_END);
    if (size < 0)
        return tail_fallback(fd, maxLines);

    // Scan backwards in blocks counting newlines to find the start of the
    // last maxLines lines, skipping a single trailing newline.
    char block[512];
    int end = size;
    int lines = 0;
    int start = 0;
    int found = 0;
    int firstBlock = 1;
    while (end > 0 && !found)
    {
        int blockSize = end > (int)sizeof(block) ? (int)sizeof(block) : end;
        int blockStart = end - blockSize;
        if (lseek(fd, blockStart, SEEK_SET) < 0)
            return tail_fallback_from_start(fd, maxLines);
        int got = 0;
        while (got < blockSize)
        {
            int n = read(fd, block + got, (size_t)(blockSize - got));
            if (n <= 0)
                break;
            got += n;
        }
        if (got <= 0)
            return tail_fallback_from_start(fd, maxLines);
        int i = got;
        if (firstBlock && blockStart + got == size && block[got - 1] == '\n')
            i--;
        firstBlock = 0;
        while (i > 0)
        {
            if (block[i - 1] == '\n')
            {
                lines++;
                if (lines >= maxLines)
                {
                    found = 1;
                    break;
                }
            }
            i--;
        }
        if (found)
        {
            start = blockStart + i;
            break;
        }
        end = blockStart;
    }

    if (lseek(fd, start, SEEK_SET) < 0)
        return tail_fallback_from_start(fd, maxLines);

    // Copy forward from the start of the last maxLines lines to EOF.
    char buf[512];
    for (;;)
    {
        int n = read(fd, buf, sizeof(buf));
        if (n <= 0)
            break;
        if (write_all_fd(FD_STDOUT, buf, (size_t)n) != 0)
            return 1;
    }
    return 0;
}

int main(int argc, char** argv, char** envp)
{
    (void)envp;
    int maxLines = 10;
    int argi = 1;

    if (argc >= 3 && strcmp(argv[1], "-n") == 0)
    {
        maxLines = atoi(argv[2]);
        if (maxLines < 0)
            maxLines = 0;
        argi = 3;
    }
    else if (argc >= 2 && argv[1][0] == '-' && argv[1][1] >= '0' && argv[1][1] <= '9')
    {
        maxLines = atoi(argv[1] + 1);
        argi = 2;
    }

    int status = 0;
    if (argi >= argc)
    {
        tail_stream(FD_STDIN, maxLines);
        return 0;
    }

    for (int i = argi; i < argc; i++)
    {
        int fd = open(argv[i]);
        if (fd < 0)
        {
            printf("tail: cannot open '%s'\n", argv[i]);
            status = 1;
            continue;
        }
        if (argc - argi > 1)
            printf("==> %s <==\n", argv[i]);
        if (tail_stream(fd, maxLines) != 0)
            status = 1;
        close(fd);
    }
    return status;
}
