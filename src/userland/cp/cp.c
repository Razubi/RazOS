// cp - copy files: cp src dest | cp src... destdir
#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <string.h>

// Advance past any slashes and "." segments (covers leading "./" prefixes,
// redundant slashes and trailing slashes when comparing whole paths).
static const char* skip_dots_and_slashes(const char* p)
{
    for (;;)
    {
        while (*p == '/')
            p++;
        if (p[0] == '.' && (p[1] == '/' || p[1] == '\0'))
        {
            p++;
            continue;
        }
        return p;
    }
}

// True when both paths name the same file once leading "./" segments and
// trailing slashes are stripped (e.g. "./foo", "foo/" and "foo").
static int same_path(const char* a, const char* b)
{
    if ((a[0] == '/') != (b[0] == '/'))
        return 0;
    const char* pa = skip_dots_and_slashes(a);
    const char* pb = skip_dots_and_slashes(b);
    for (;;)
    {
        int la = 0;
        int lb = 0;
        while (pa[la] && pa[la] != '/')
            la++;
        while (pb[lb] && pb[lb] != '/')
            lb++;
        if (la != lb || memcmp(pa, pb, (size_t)la) != 0)
            return 0;
        pa = skip_dots_and_slashes(pa + la);
        pb = skip_dots_and_slashes(pb + lb);
        if (*pa == '\0' || *pb == '\0')
            return *pa == '\0' && *pb == '\0';
    }
}

static int copy_one(const char* srcPath, const char* dstPath)
{
    int in = open(srcPath);
    if (in < 0)
    {
        printf("cp: cannot open '%s'\n", srcPath);
        return 1;
    }
    int out = open_flags(dstPath, O_WRONLY | O_CREAT | O_TRUNC);
    if (out < 0)
    {
        printf("cp: cannot create '%s'\n", dstPath);
        close(in);
        return 1;
    }
    char buf[256];
    int n;
    int status = 0;
    while ((n = read(in, buf, sizeof(buf))) > 0)
    {
        int done = 0;
        while (done < n)
        {
            int w = write(out, buf + done, (unsigned int)(n - done));
            if (w <= 0)
            {
                status = 1;
                break;
            }
            done += w;
        }
        if (status)
            break;
    }
    close(in);
    close(out);
    return status;
}

int main(int argc, char** argv, char** envp)
{
    (void)envp;
    if (argc < 3)
    {
        puts("Usage: cp <src> <dest> | cp <src>... <destdir>");
        return 1;
    }

    const char* dest = argv[argc - 1];
    SyscallStat st;
    int destIsDir = (stat(dest, &st) == 0 && st.isDir);

    if (argc > 3 && !destIsDir)
    {
        printf("cp: target '%s' is not a directory\n", dest);
        return 1;
    }

    int status = 0;
    for (int i = 1; i < argc - 1; i++)
    {
        char dstPath[256];
        const char* target = dest;
        if (destIsDir)
        {
            const char* base = argv[i];
            const char* slash = 0;
            for (const char* p = argv[i]; *p; p++)
                if (*p == '/')
                    slash = p;
            if (slash)
                base = slash + 1;
            snprintf(dstPath, sizeof(dstPath), "%s/%s", dest, base);
            target = dstPath;
        }
        if (same_path(argv[i], target))
        {
            printf("cp: '%s' and '%s' are the same file\n", argv[i], target);
            status = 1;
            continue;
        }
        if (copy_one(argv[i], target) != 0)
            status = 1;
    }
    return status;
}
