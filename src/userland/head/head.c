// head - print first N lines of files (default 10). Usage: head [-n N] [file...]
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

static int head_stream(FILE* f, int maxLines)
{
    char line[256];
    int count = 0;
    while (count < maxLines && fgets(line, sizeof(line), f))
    {
        fputs(line, stdout);
        int len = (int)strlen(line);
        if (len > 0 && line[len - 1] == '\n')
            count++;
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
        head_stream(stdin, maxLines);
        return 0;
    }

    for (int i = argi; i < argc; i++)
    {
        FILE* f = fopen(argv[i], "r");
        if (!f)
        {
            printf("head: cannot open '%s'\n", argv[i]);
            status = 1;
            continue;
        }
        if (argc - argi > 1)
            printf("==> %s <==\n", argv[i]);
        head_stream(f, maxLines);
        fclose(f);
    }
    return status;
}
