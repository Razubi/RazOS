// hexdump - hex+ASCII dump of a file (or stdin). Usage: hexdump [file]
#include <stdio.h>
#include <unistd.h>
#include <string.h>

static void print_offset(unsigned int off)
{
    const char* hex = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4)
        putchar(hex[(off >> shift) & 0xF]);
}

static void print_hex_byte(unsigned char b)
{
    const char* hex = "0123456789abcdef";
    putchar(hex[(b >> 4) & 0xF]);
    putchar(hex[b & 0xF]);
}

static int hexdump_stream(FILE* f)
{
    unsigned char buf[16];
    unsigned int offset = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
    {
        print_offset(offset);
        printf("  ");
        for (int i = 0; i < 16; i++)
        {
            if ((unsigned int)i < n)
                print_hex_byte(buf[i]);
            else
                printf("   ");
            if (i == 7)
                putchar(' ');
        }
        printf("  |");
        for (size_t i = 0; i < n; i++)
        {
            unsigned char c = buf[i];
            putchar((c >= 32 && c <= 126) ? (char)c : '.');
        }
        printf("|\n");
        offset += (unsigned int)n;
    }
    print_offset(offset);
    printf("\n");
    return 0;
}

int main(int argc, char** argv, char** envp)
{
    (void)envp;
    if (argc < 2)
        return hexdump_stream(stdin);

    int status = 0;
    for (int i = 1; i < argc; i++)
    {
        FILE* f = fopen(argv[i], "r");
        if (!f)
        {
            printf("hexdump: cannot open '%s'\n", argv[i]);
            status = 1;
            continue;
        }
        hexdump_stream(f);
        fclose(f);
    }
    return status;
}
