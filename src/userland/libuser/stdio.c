#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <ctype.h>

// Buffered read-ahead for regular files (fopen). Std streams and fdopen'd
// descriptors stay unbuffered: raw reads elsewhere (e.g. a game polling
// stdin) would otherwise lose bytes stranded in the buffer.
#define FILE_BUFSZ 8192

struct FILE
{
    int fd;
    unsigned char buf[FILE_BUFSZ];
    unsigned int rpos;   // next unread byte in buf
    unsigned int rlen;   // valid bytes in buf
    int buffered;        // 1 when buf is used (fopen'd regular files)
    int eof;
};

static FILE g_file_pool[8];
static int g_file_used[8];

// Standard streams (unbuffered).
static FILE g_Stdin = {0};
static FILE g_Stdout = {1};
static FILE g_Stderr = {2};
FILE* stdin = &g_Stdin;
FILE* stdout = &g_Stdout;
FILE* stderr = &g_Stderr;

static const char g_Hex[] = "0123456789abcdef";

// --- core formatter: buffer mode (buf/cap), count-only mode, or stream mode ---

// Forward declaration: write_all() is defined further below.
static int write_all(int fd, const char* buf, size_t len);

typedef struct
{
    char* buf;     // may be NULL (count only, or stream mode)
    size_t cap;    // capacity including NUL (buffer mode only)
    size_t len;    // would-be length excluding NUL
    int fd;        // stream mode: sink fd; <0: count only
    char chunk[512];  // stream mode staging buffer
    size_t chunkLen;
    size_t written;   // bytes actually written to fd (stream mode)
} FmtOut;

// Flush the staged chunk in stream mode.
static int fmt_flush_chunk(FmtOut* out)
{
    if (out->buf != NULL || out->fd < 0 || out->chunkLen == 0)
        return 0;
    if (write_all(out->fd, out->chunk, out->chunkLen) < 0)
    {
        // Drop the failed chunk: leaving chunkLen full would make the
        // next fmt_putc write past the staging array.
        out->chunkLen = 0;
        return -1;
    }
    out->written += out->chunkLen;
    out->chunkLen = 0;
    return 0;
}

static void fmt_putc(FmtOut* out, char c)
{
    if (out->buf && out->cap > 0 && out->len < out->cap - 1)
        out->buf[out->len] = c;
    else if (out->buf == NULL && out->fd >= 0)
    {
        out->chunk[out->chunkLen++] = c;
        if (out->chunkLen >= sizeof(out->chunk))
            (void)fmt_flush_chunk(out);
    }
    out->len++;
}

static void fmt_unsigned(FmtOut* out, uint64_t value, unsigned radix)
{
    char temp[32];
    int len = 0;
    do {
        temp[len++] = g_Hex[value % radix];
        value /= radix;
    } while (value != 0);
    while (len > 0)
        fmt_putc(out, temp[--len]);
}

static void fmt_signed(FmtOut* out, int64_t value)
{
    if (value < 0)
    {
        fmt_putc(out, '-');
        // Handle INT64_MIN without overflow.
        uint64_t mag = (value == (int64_t)(-9223372036854775807LL - 1))
                           ? (uint64_t)9223372036854775808ULL
                           : (uint64_t)(-value);
        fmt_unsigned(out, mag, 10);
        return;
    }
    fmt_unsigned(out, (uint64_t)value, 10);
}

static void fmt_pad(FmtOut* out, char pad, int count)
{
    while (count-- > 0)
        fmt_putc(out, pad);
}

static void fmt_emit_padded(FmtOut* out, const char* s, size_t len, int width, int left, char pad)
{
    int padCount = (width > (int)len) ? (width - (int)len) : 0;
    if (!left)
        fmt_pad(out, pad, padCount);
    for (size_t i = 0; i < len; i++)
        fmt_putc(out, s[i]);
    if (left)
        fmt_pad(out, ' ', padCount);
}

static size_t fmt_u64_buf(char* tmp, size_t tmpSize, uint64_t value, unsigned radix)
{
    char digits[32];
    int n = 0;
    do {
        digits[n++] = g_Hex[value % radix];
        value /= radix;
    } while (value != 0 && n < (int)sizeof(digits));
    size_t len = 0;
    while (n > 0 && len + 1 < tmpSize)
        tmp[len++] = digits[--n];
    tmp[len] = '\0';
    return len;
}

static size_t fmt_i64_buf(char* tmp, size_t tmpSize, int64_t value)
{
    if (value < 0)
    {
        uint64_t mag = (value == (int64_t)(-9223372036854775807LL - 1))
                           ? (uint64_t)9223372036854775808ULL
                           : (uint64_t)(-value);
        if (tmpSize < 2) { if (tmpSize) tmp[0] = 0; return 0; }
        tmp[0] = '-';
        size_t n = fmt_u64_buf(tmp + 1, tmpSize - 1, mag, 10);
        return 1 + n;
    }
    return fmt_u64_buf(tmp, tmpSize, (uint64_t)value, 10);
}

// Emit a pre-rendered integer (tmp = optional '-' + digits) honoring
// width, left-justify, zero padding (sign-aware), and precision
// (minimum digit count; value 0 with precision 0 prints no digits).
static void fmt_emit_number(FmtOut* out, const char* tmp, size_t len, int64_t sval,
                            int isSigned, int width, int left, char pad,
                            int prec, int hasPrec)
{
    int neg = isSigned && len > 0 && tmp[0] == '-';
    const char* digits = neg ? tmp + 1 : tmp;
    size_t dlen = neg ? len - 1 : len;
    if (hasPrec && sval == 0 && prec == 0)
    {
        dlen = 0;
        neg = 0;
    }
    if (hasPrec && pad == '0')
        pad = ' '; // C: 0 flag ignored when precision is given for integers
    size_t effDigits = dlen;
    if (hasPrec && prec > 0 && (size_t)prec > effDigits)
        effDigits = (size_t)prec;
    size_t total = effDigits + (neg ? 1 : 0);
    int padCount = width > (int)total ? width - (int)total : 0;

    if (!left && pad == '0')
    {
        if (neg)
            fmt_putc(out, '-');
        fmt_pad(out, '0', padCount);
    }
    else if (!left)
    {
        fmt_pad(out, ' ', padCount);
    }
    if (neg && !(!left && pad == '0'))
        fmt_putc(out, '-');
    if (hasPrec && effDigits > dlen)
        fmt_pad(out, '0', (int)(effDigits - dlen));
    for (size_t i = 0; i < dlen; i++)
        fmt_putc(out, digits[i]);
    if (left)
        fmt_pad(out, ' ', padCount);
}

// Minimal %f rendering (also used for %e/%g to keep argument sync):
// sign, integer part, '.', fractional digits (default precision 6).
static void fmt_double_fixed(FmtOut* out, double v, int prec)
{
    if (prec < 0)
        prec = 6;
    int neg = v < 0;
    double av = neg ? -v : v;
    uint64_t ip = (uint64_t)av;
    double fracScale = 1.0;
    for (int i = 0; i < prec; i++)
        fracScale *= 10.0;
    uint64_t fp = (uint64_t)((av - (double)ip) * fracScale + 0.5);
    if (fracScale > 1.0 && fp >= (uint64_t)fracScale)
    {
        ip++;
        fp = 0;
    }
    if (neg)
        fmt_putc(out, '-');
    fmt_unsigned(out, ip, 10);
    if (prec > 0)
    {
        fmt_putc(out, '.');
        char tmp[32];
        size_t len = fmt_u64_buf(tmp, sizeof(tmp), fp, 10);
        for (size_t i = len; i < (size_t)prec; i++)
            fmt_putc(out, '0');
        for (size_t i = 0; i < len; i++)
            fmt_putc(out, tmp[i]);
    }
}

static int vformat_to(FmtOut* out, const char* fmt, va_list args)
{
    while (*fmt)
    {
        if (*fmt != '%')
        {
            fmt_putc(out, *fmt++);
            continue;
        }
        fmt++;

        int left = 0;
        char pad = ' ';
        int width = 0;

        // flags
        for (;;)
        {
            if (*fmt == '-') { left = 1; fmt++; continue; }
            if (*fmt == '0') { if (!left) pad = '0'; fmt++; continue; }
            if (*fmt == '+' || *fmt == ' ' || *fmt == '#') { fmt++; continue; }
            break;
        }
        // width ('*' consumes an int argument, negative = left-justify)
        if (*fmt == '*')
        {
            fmt++;
            width = va_arg(args, int);
            if (width < 0)
            {
                left = 1;
                width = -width;
            }
            if (width > 4096) width = 4096;
        }
        else
        {
            while (*fmt >= '0' && *fmt <= '9')
            {
                width = width * 10 + (*fmt - '0');
                if (width > 4096) width = 4096;
                fmt++;
            }
        }
        // precision ('.*' consumes an int; negative = unspecified)
        int hasPrec = 0;
        int prec = 0;
        if (*fmt == '.')
        {
            hasPrec = 1;
            fmt++;
            if (*fmt == '*')
            {
                fmt++;
                prec = va_arg(args, int);
                if (prec < 0)
                    hasPrec = 0;
                if (prec > 4096) prec = 4096;
            }
            else
            {
                while (*fmt >= '0' && *fmt <= '9')
                {
                    prec = prec * 10 + (*fmt - '0');
                    if (prec > 4096) prec = 4096;
                    fmt++;
                }
            }
        }

        int is_long = 0;
        if (*fmt == 'l')
        {
            is_long = 1;
            fmt++;
            if (*fmt == 'l') { is_long = 2; fmt++; }
        }
        else if (*fmt == 'h')
        {
            fmt++; // short/half args arrive promoted to int; consume as int
            if (*fmt == 'h') fmt++;
        }

        char spec = *fmt++;
        switch (spec)
        {
            case '%':
                fmt_putc(out, '%');
                break;
            case 'c':
            {
                char c = (char)va_arg(args, int);
                fmt_emit_padded(out, &c, 1, width, left, ' ');
                break;
            }
            case 's':
            {
                const char* s = va_arg(args, const char*);
                if (!s) s = "(null)";
                size_t len = 0;
                while (s[len]) len++;
                if (hasPrec && (size_t)prec < len)
                    len = (size_t)prec;
                fmt_emit_padded(out, s, len, width, left, ' ');
                break;
            }
            case 'd':
            case 'i':
            {
                char tmp[32];
                int64_t v;
                if (is_long == 2) v = va_arg(args, long long);
                else if (is_long) v = va_arg(args, long);
                else v = va_arg(args, int);
                size_t len = fmt_i64_buf(tmp, sizeof(tmp), v);
                fmt_emit_number(out, tmp, len, v, 1, width, left, pad, prec, hasPrec);
                break;
            }
            case 'u':
            case 'o':
            {
                char tmp[32];
                uint64_t v;
                if (is_long == 2) v = va_arg(args, unsigned long long);
                else if (is_long) v = va_arg(args, unsigned long);
                else v = va_arg(args, unsigned int);
                size_t len = fmt_u64_buf(tmp, sizeof(tmp), v, spec == 'o' ? 8 : 10);
                fmt_emit_number(out, tmp, len, (int64_t)v, 0, width, left, pad, prec, hasPrec);
                break;
            }
            case 'f':
            case 'e':
            case 'g':
            {
                double dv = va_arg(args, double);
                // Build into a temp via a count-only sub-format is complex;
                // emit fixed notation directly (width/align applied loosely:
                // enough to keep output sane and arguments in sync).
                fmt_double_fixed(out, dv, hasPrec ? prec : 6);
                break;
            }
            case 'x':
            case 'X':
            case 'p':
            {
                char tmp[32];
                uint64_t v;
                if (is_long == 2) v = va_arg(args, unsigned long long);
                else if (is_long) v = va_arg(args, unsigned long);
                else v = va_arg(args, unsigned int);
                size_t len = fmt_u64_buf(tmp, sizeof(tmp), v, 16);
                fmt_emit_number(out, tmp, len, (int64_t)v, 0, width, left, pad, prec, hasPrec);
                break;
            }
            case '\0':
                fmt_putc(out, '%');
                fmt--;
                break;
            default:
                fmt_putc(out, '%');
                fmt_putc(out, spec);
                break;
        }
    }
    // Emit any staged stream output.
    (void)fmt_flush_chunk(out);
    if (out->buf && out->cap > 0)
    {
        size_t end = out->len < out->cap - 1 ? out->len : out->cap - 1;
        out->buf[end] = '\0';
    }
    return (int)out->len;
}

static int write_all(int fd, const char* buf, size_t len)
{
    size_t done = 0;
    while (done < len)
    {
        int w = write(fd, buf + done, len - done);
        if (w <= 0)
            return -1;
        done += (size_t)w;
    }
    return (int)len;
}

int vsnprintf(char* str, size_t size, const char* fmt, va_list ap)
{
    FmtOut out;
    out.buf = str;
    out.cap = size;
    out.len = 0;
    out.fd = -1;
    out.chunkLen = 0;
    out.written = 0;
    return vformat_to(&out, fmt, ap);
}

int snprintf(char* str, size_t size, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(str, size, fmt, ap);
    va_end(ap);
    return r;
}

int sprintf(char* str, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    FmtOut out;
    out.buf = str;
    out.cap = (size_t)-1;
    out.len = 0;
    out.fd = -1;
    out.chunkLen = 0;
    out.written = 0;
    int r = vformat_to(&out, fmt, ap);
    va_end(ap);
    return r;
}

static int vfprintf_fd(int fd, const char* fmt, va_list ap)
{
    FmtOut out;
    out.buf = NULL;
    out.cap = 0;
    out.len = 0;
    out.fd = fd;
    out.chunkLen = 0;
    out.written = 0;
    vformat_to(&out, fmt, ap);
    // vformat_to already flushed all staged output; return the number
    // of bytes actually written; only report the would-be length when
    // everything was written.
    if (out.written < out.len)
        return (int)out.written;
    return (int)out.len;
}

int fprintf(FILE* stream, const char* fmt, ...)
{
    if (!stream)
        return -1;
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf_fd(stream->fd, fmt, ap);
    va_end(ap);
    return r;
}

int vfprintf(FILE* stream, const char* fmt, va_list ap)
{
    if (!stream)
        return -1;
    return vfprintf_fd(stream->fd, fmt, ap);
}

int printf(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf_fd(FD_STDOUT, fmt, ap);
    va_end(ap);
    return r;
}

// --- unbuffered FILE* basics ---

int putchar(int c)
{
    char ch = (char)c;
    (void)write(FD_STDOUT, &ch, 1);
    return (unsigned char)ch;
}

// --- buffered reads ------------------------------------------------------

// Refill the read buffer. Returns the number of bytes read (<= 0 at EOF/error).
static int file_refill(FILE* f)
{
    if (!f->buffered)
        return 0;
    int r = read(f->fd, f->buf, (int)sizeof(f->buf));
    if (r <= 0)
    {
        f->rpos = f->rlen = 0;
        if (r == 0)
            f->eof = 1;
        return r;
    }
    f->rpos = 0;
    f->rlen = (unsigned int)r;
    return r;
}

// Next byte, or -1 at EOF/error.
static int file_getc(FILE* f)
{
    if (f->buffered)
    {
        if (f->rpos >= f->rlen && file_refill(f) <= 0)
            return -1;
        return f->buf[f->rpos++];
    }
    unsigned char c;
    int r = read(f->fd, &c, 1);
    return r == 1 ? c : -1;
}

// Discard unread buffered bytes, seeking the fd back so the logical file
// position is preserved (needed before writes and seeks).
static void file_drop_read_ahead(FILE* f)
{
    long unread = (long)(f->rlen - f->rpos);
    f->rpos = f->rlen = 0;
    if (unread > 0)
        (void)lseek(f->fd, -unread, SEEK_CUR);
}

int fputc(int c, FILE* stream)
{
    if (!stream)
        return EOF;
    file_drop_read_ahead(stream);
    char ch = (char)c;
    if (write(stream->fd, &ch, 1) != 1)
        return EOF;
    return c;
}

int fputs(const char* s, FILE* stream)
{
    if (!stream || !s)
        return EOF;
    file_drop_read_ahead(stream);
    size_t len = strlen(s);
    if (len > 0 && write_all(stream->fd, s, len) < 0)
        return EOF;
    return 0;
}

void puts(const char* str)
{
    if (!str)
        str = "(null)";
    (void)fputs(str, stdout);
    (void)write(FD_STDOUT, "\n", 1);
}

int fflush(FILE* stream)
{
    (void)stream;
    return 0; // unbuffered
}

FILE* fopen(const char* path, const char* mode)
{
    if (!path || !mode)
        return (FILE*)0;

    int flags;
    int plus = 0;
    // Detect trailing '+' anywhere in mode (e.g. "r+", "w+").
    for (const char* p = mode; *p; p++)
        if (*p == '+')
            plus = 1;

    switch (mode[0])
    {
        case 'r': flags = plus ? O_RDWR : O_RDONLY; break;
        case 'w': flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC; break;
        case 'a': flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND; break;
        default:
            errno = EINVAL;
            return (FILE*)0;
    }

    int fd = open_flags(path, flags);
    if (fd < 0)
        return (FILE*)0;

    FILE* f = 0;
    for (int i=0;i<8;i++){ if(!g_file_used[i]){ g_file_used[i]=1; f=&g_file_pool[i]; break; } }
    if (!f)
    {
        close(fd);
        return (FILE*)0;
    }
    f->fd = fd;
    f->rpos = f->rlen = 0;
    f->eof = 0;
    // Buffer regular-file reads (the WAD/ELF access pattern is many small
    // reads); this is what makes binary fread() efficient.
    f->buffered = 1;
    return f;
}

int fclose(FILE* stream)
{
    if (!stream)
        return EOF;
    if (stream == stdin || stream == stdout || stream == stderr)
        return 0;
    int r = close(stream->fd);
    for (int i=0;i<8;i++){ if (&g_file_pool[i]==stream){ g_file_used[i]=0; stream->fd=-1; stream->rpos=stream->rlen=0; stream->buffered=0; stream->eof=0; break; } }
    return r < 0 ? EOF : 0;
}

// Wrap an already-open descriptor in a FILE* (mode only selects binary/text,
// which makes no difference on RazOS). The descriptor is closed by fclose().
// No read-ahead: the descriptor may carry externally-managed state.
FILE* fdopen(int fd, const char* mode)
{
    (void)mode;
    if (fd < 0)
        return (FILE*)0;
    FILE* f = 0;
    for (int i=0;i<8;i++){ if(!g_file_used[i]){ g_file_used[i]=1; f=&g_file_pool[i]; break; } }
    if (!f)
        return (FILE*)0;
    f->fd = fd;
    f->rpos = f->rlen = 0;
    f->buffered = 0;
    f->eof = 0;
    return f;
}

// Seeking drops the read-ahead buffer; for SEEK_CUR the fd has already moved
// past the logical position by the unread byte count, so compensate.
int fseek(FILE* stream, long offset, int whence)
{
    if (!stream)
        return -1;
    file_drop_read_ahead(stream); // fd returns to the logical position
    stream->eof = 0;
    return lseek(stream->fd, offset, whence) < 0 ? -1 : 0;
}

long ftell(FILE* stream)
{
    if (!stream)
        return -1;
    long pos = (long)lseek(stream->fd, 0, SEEK_CUR);
    if (pos < 0)
        return -1;
    return pos - (long)(stream->rlen - stream->rpos);
}

void rewind(FILE* stream)
{
    if (stream)
        (void)fseek(stream, 0, SEEK_SET);
}

size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream)
{
    if (!stream || !ptr || size == 0 || nmemb == 0)
        return 0;
    size_t total = size * nmemb;
    size_t done = 0;
    unsigned char* out = (unsigned char*)ptr;
    while (done < total)
    {
        if (stream->buffered)
        {
            if (stream->rpos >= stream->rlen && file_refill(stream) <= 0)
                break;
            size_t avail = stream->rlen - stream->rpos;
            size_t want = total - done;
            size_t n = avail < want ? avail : want;
            memcpy(out + done, stream->buf + stream->rpos, n);
            stream->rpos += (unsigned int)n;
            done += n;
        }
        else
        {
            int r = read(stream->fd, out + done, total - done);
            if (r <= 0)
                break;
            done += (size_t)r;
        }
    }
    return done / size;
}

size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream)
{
    if (!stream || !ptr || size == 0 || nmemb == 0)
        return 0;
    file_drop_read_ahead(stream);
    size_t total = size * nmemb;
    if (write_all(stream->fd, (const char*)ptr, total) < 0)
        return 0;
    return nmemb;
}

char* fgets(char* s, int size, FILE* stream)
{
    if (!stream || !s || size <= 0)
        return (char*)0;
    int i = 0;
    while (i < size - 1)
    {
        int c = file_getc(stream);
        if (c < 0)
        {
            if (i == 0)
                return (char*)0;
            break;
        }
        s[i++] = (char)c;
        if (c == '\n')
            break;
    }
    s[i] = '\0';
    return s;
}

const char* strerror(int err)
{
    switch (err)
    {
        case 0: return "Success";
        case EPERM: return "Operation not permitted";
        case ENOENT: return "No such file or directory";
        case ESRCH: return "No such process";
        case EINTR: return "Interrupted system call";
        case EIO: return "Input/output error";
        case EBADF: return "Bad file descriptor";
        case EAGAIN: return "Resource temporarily unavailable";
        case ENOMEM: return "Cannot allocate memory";
        case EACCES: return "Permission denied";
        case EFAULT: return "Bad address";
        case EINVAL: return "Invalid argument";
        case ENOSPC: return "No space left on device";
        case EPIPE: return "Broken pipe";
        case ERANGE: return "Numerical result out of range";
        case ENOSYS: return "Function not implemented";
        default: return "Unknown error";
    }
}

int remove(const char* path)
{
    // POSIX: remove() handles regular files (unlink) and empty dirs (rmdir).
    if (unlink(path) == 0)
        return 0;
    return rmdir(path);
}

void perror(const char* s)
{
    if (s && s[0] != '\0')
        fprintf(stderr, "%s: %s\n", s, strerror(errno));
    else
        fprintf(stderr, "%s\n", strerror(errno));
}
