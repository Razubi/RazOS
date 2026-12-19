#include "vfs.h"
#include <arch/i686/vga_text.h>
#include <arch/i686/e9.h>
#include <drivers/keyboard.h>
#include <arch/i686/serial.h>
#include <fs/fat.h>
#include <scheduler/scheduler.h>
#include <debug.h>
#include <memory.h>

#define MODULE "VFS"

#define VFS_MAX_PROCS   16
#define VFS_PIPE_BUF    2048
#define VFS_MAX_PIPES   8

typedef enum
{
    VFS_KIND_EMPTY = 0,
    VFS_KIND_DEVICE = 1,
    VFS_KIND_FAT = 2,
    VFS_KIND_PIPE = 3
} VFS_Kind;

typedef struct
{
    uint8_t buf[VFS_PIPE_BUF];
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    int readRefs;
    int writeRefs;
    int in_use;
    // Terminal-session tag (0 = ordinary pipe, see VFS_MarkTerminalSession).
    // Both pipes of a session share session_id/cols/rows/termios_flags but
    // keep independent ring buffers and refcounts.
    int is_terminal;
    uint32_t session_id;
    uint16_t cols;
    uint16_t rows;
    uint32_t termios_flags; // ICANON|TECHO|TISIG, applied on master writes
    // PTY line discipline state; only meaningful on the session input pipe
    // (term_input: master -> slave stdin). linebuf accumulates canonical
    // input until delivery; session_pid is the slave task recorded on its
    // first slave-side read/write (for TISIG SIGINT delivery).
    int term_input;          // 1 = input pipe (parent->child), 0 = output
    int session_pid;         // slave pid, 0 = unknown
    uint8_t linebuf[256];
    int linelen;
    int deliverOff;          // canonical bytes already pushed to slave ring
    int eof_pending;         // Ctrl+D on empty line: next slave read = 0
    int line_overflow_logged;
} VFS_PipeObj;

typedef struct
{
    int kind;            // VFS_Kind
    int access_mode;     // O_RDONLY / O_WRONLY / O_RDWR
    int dev_id;          // for VFS_KIND_DEVICE: FD_*
    FAT_File* fat_file;  // for VFS_KIND_FAT
    int pipe_index;      // for VFS_KIND_PIPE: index into g_Pipes
    int pipe_write_end;  // for VFS_KIND_PIPE: 1 = write end, 0 = read end
    int terminal_side;   // VFS_TERM_SIDE_*; copied by dup2/InheritFds with entry
} VFS_FileDesc;

// Per-process FD tables, indexed by scheduler slot. Spawn copies the parent's
// table (shared descriptions, refcounted); exit closes the dying process's
// table. Device fds 0-4 exist in every initialized table.
static VFS_FileDesc g_Tables[VFS_MAX_PROCS][VFS_MAX_FDS];
static int g_TableInit[VFS_MAX_PROCS];
static VFS_PipeObj g_Pipes[VFS_MAX_PIPES];

// --- /dev pseudo-devices ---
// Paths under /dev map onto the always-present device descriptors (or tiny
// internal pseudo-devices). There is no on-disk /dev: VFS_Stat/VFS_Readdir
// synthesize its entries, and mutations under /dev always fail.

// Internal device ids outside the FD_* range, used only in the fd table.
#define VFS_DEV_NULL 100  // reads return EOF, writes are discarded
#define VFS_DEV_TTY  101  // reads from stdin, writes to stdout

typedef struct
{
    const char* name;
    int devId;
} VFS_DevNode;

static const VFS_DevNode g_DevNodes[] = {
    { "null", VFS_DEV_NULL },
    { "tty", VFS_DEV_TTY },
    { "console", VFS_DEV_TTY },
    { "serial", VFS_FD_SERIAL },
    { "debug", VFS_FD_DEBUG },
};

#define VFS_DEV_COUNT (sizeof(g_DevNodes) / sizeof(g_DevNodes[0]))

static int vfs_streq(const char* a, const char* b)
{
    while (*a && *a == *b)
    {
        a++;
        b++;
    }
    return *a == *b;
}

// Copy at most outSize-1 bytes of `in`, always NUL-terminating.
static void vfs_strcpy_bounded(char* out, const char* in, size_t outSize)
{
    size_t i = 0;
    for (; in[i] && i + 1 < outSize; i++)
        out[i] = in[i];
    out[i] = '\0';
}

// Internal device id for an absolute /dev/<name> path, or -1.
static int vfs_dev_lookup(const char* path)
{
    if (path[0] != '/' || path[1] != 'd' || path[2] != 'e' || path[3] != 'v' ||
        path[4] != '/' || path[5] == '\0')
        return -1;
    for (uint32_t i = 0; i < VFS_DEV_COUNT; i++)
    {
        if (vfs_streq(path + 5, g_DevNodes[i].name))
            return g_DevNodes[i].devId;
    }
    return -1;
}

static int vfs_is_dev_dir(const char* path)
{
    return vfs_streq(path, "/dev");
}

static void vfs_init_table_locked(int slot)
{
    VFS_FileDesc* t = g_Tables[slot];
    memset(t, 0, sizeof(g_Tables[slot]));
    for (int i = 0; i <= VFS_FD_SERIAL; i++)
    {
        t[i].kind = VFS_KIND_DEVICE;
        t[i].dev_id = i;
        t[i].access_mode = O_RDWR;
        t[i].pipe_index = -1;
    }
    for (int i = VFS_FD_FAT_BASE; i < VFS_MAX_FDS; i++)
        t[i].pipe_index = -1;
    g_TableInit[slot] = 1;
}

static int vfs_current_slot(void)
{
    int slot = Scheduler_GetCurrentTaskIndex();
    if (slot < 0 || slot >= VFS_MAX_PROCS)
        slot = 0;
    if (!g_TableInit[slot])
        vfs_init_table_locked(slot);
    return slot;
}

static VFS_FileDesc* vfs_table(int slot)
{
    if (slot < 0 || slot >= VFS_MAX_PROCS)
        return 0;
    if (!g_TableInit[slot])
        vfs_init_table_locked(slot);
    return g_Tables[slot];
}

static VFS_FileDesc* vfs_entry(int slot, fd_t file)
{
    VFS_FileDesc* t = vfs_table(slot);
    if (t == 0 || file < 0 || file >= VFS_MAX_FDS)
        return 0;
    return &t[file];
}

static void vfs_retain_entry(VFS_FileDesc* e)
{
    if (e->kind == VFS_KIND_FAT && e->fat_file != 0)
        fat_retain(e->fat_file);
    else if (e->kind == VFS_KIND_PIPE && e->pipe_index >= 0)
    {
        if (e->pipe_write_end)
            g_Pipes[e->pipe_index].writeRefs++;
        else
            g_Pipes[e->pipe_index].readRefs++;
    }
}

static void vfs_release_entry(VFS_FileDesc* e)
{
    if (e->kind == VFS_KIND_FAT && e->fat_file != 0)
        fat_close(e->fat_file);
    else if (e->kind == VFS_KIND_PIPE && e->pipe_index >= 0)
    {
        VFS_PipeObj* p = &g_Pipes[e->pipe_index];
        if (e->pipe_write_end)
        {
            if (p->writeRefs > 0) p->writeRefs--;
        }
        else
        {
            if (p->readRefs > 0) p->readRefs--;
        }
        if (p->readRefs <= 0 && p->writeRefs <= 0)
        {
            memset(p, 0, sizeof(*p));
        }
    }
    memset(e, 0, sizeof(*e));
    e->pipe_index = -1;
}

static int vfs_alloc_fd_in(int slot)
{
    VFS_FileDesc* t = vfs_table(slot);
    if (t == 0)
        return -1;
    for (int i = VFS_FD_FAT_BASE; i < VFS_MAX_FDS; i++)
    {
        if (t[i].kind == VFS_KIND_EMPTY)
            return i;
    }
    return -1;
}

void VFS_ResetProcessFds(int slot)
{
    if (slot < 0 || slot >= VFS_MAX_PROCS)
        return;
    if (g_TableInit[slot])
    {
        for (int i = 0; i < VFS_MAX_FDS; i++)
        {
            if (g_Tables[slot][i].kind != VFS_KIND_EMPTY &&
                g_Tables[slot][i].kind != VFS_KIND_DEVICE)
            {
                vfs_release_entry(&g_Tables[slot][i]);
            }
        }
    }
    vfs_init_table_locked(slot);
}

void VFS_CloseAllForSlot(int slot)
{
    VFS_ResetProcessFds(slot);
}

void VFS_InheritFds(int parentSlot, int childSlot)
{
    VFS_FileDesc* parent = vfs_table(parentSlot);
    VFS_FileDesc* child = vfs_table(childSlot);
    if (parent == 0 || child == 0 || parentSlot == childSlot)
        return;

    // Drop anything stale in the child's table without releasing (the previous
    // occupant's exit path already released its entries).
    memset(child, 0, sizeof(g_Tables[childSlot]));
    for (int i = 0; i < VFS_MAX_FDS; i++)
    {
        // Terminal-session master ends belong to the parent (GUI) only:
        // inheriting them would let the child hold its own stdin's write
        // end (breaking EOF) and impersonate the master. Skip them.
        if (parent[i].kind == VFS_KIND_PIPE &&
            parent[i].terminal_side == VFS_TERM_SIDE_MASTER)
            continue;
        child[i] = parent[i];
        vfs_retain_entry(&child[i]);
    }
    g_TableInit[childSlot] = 1;
}

// Resolve (possibly relative) `path` against the current task CWD, normalizing
// "." / ".." / duplicate slashes. `path` may be a user pointer when called
// from a syscall in the caller's address space.
int VFS_ResolvePath(const char* path, char* out, size_t outSize)
{
    if (path == NULL || out == NULL || outSize < 2)
        return -1;

    char joined[256];
    size_t joinedLen = 0;

    if (path[0] == '/')
    {
        size_t i = 0;
        while (path[i] != '\0' && i < sizeof(joined) - 1)
        {
            joined[i] = path[i];
            i++;
        }
        if (path[i] != '\0')
            return -1;
        joinedLen = i;
    }
    else
    {
        char cwd[128];
        cwd[0] = '/';
        cwd[1] = '\0';
        Scheduler_GetCwd(cwd, sizeof(cwd));

        size_t i = 0;
        while (cwd[i] != '\0' && joinedLen < sizeof(joined) - 1)
            joined[joinedLen++] = cwd[i++];
        if (joinedLen == 0 || joined[joinedLen - 1] != '/')
        {
            if (joinedLen >= sizeof(joined) - 1)
                return -1;
            joined[joinedLen++] = '/';
        }
        size_t j = 0;
        while (path[j] != '\0' && joinedLen < sizeof(joined) - 1)
            joined[joinedLen++] = path[j++];
        if (path[j] != '\0')
            return -1;
    }
    joined[joinedLen] = '\0';

    size_t outLen = 0;
    out[0] = '\0';
    size_t i = 0;
    while (i < joinedLen)
    {
        while (i < joinedLen && joined[i] == '/')
            i++;
        if (i >= joinedLen)
            break;
        size_t start = i;
        while (i < joinedLen && joined[i] != '/')
            i++;
        size_t len = i - start;

        if (len == 1 && joined[start] == '.')
            continue;
        if (len == 2 && joined[start] == '.' && joined[start + 1] == '.')
        {
            while (outLen > 0 && out[outLen - 1] != '/')
                outLen--;
            if (outLen > 0)
                outLen--;
            out[outLen] = '\0';
            continue;
        }

        if (outLen + 1 + len >= outSize)
            return -1;
        out[outLen++] = '/';
        for (size_t k = 0; k < len; k++)
            out[outLen++] = joined[start + k];
        out[outLen] = '\0';
    }

    if (outLen == 0)
    {
        if (outSize < 2)
            return -1;
        out[0] = '/';
        out[1] = '\0';
    }
    return 0;
}

// --- pipe helpers ---

static int vfs_pipe_read(VFS_PipeObj* p, uint8_t* data, size_t size)
{
    if (size == 0)
        return 0;
    if (p->count == 0)
        return p->writeRefs > 0 ? -11 : 0; // would-block vs EOF
    size_t n = size < p->count ? size : p->count;
    for (size_t i = 0; i < n; i++)
    {
        data[i] = p->buf[p->head];
        p->head = (p->head + 1) % VFS_PIPE_BUF;
    }
    p->count -= (uint32_t)n;
    return (int)n;
}

static int vfs_pipe_write(VFS_PipeObj* p, const uint8_t* data, size_t size)
{
    if (size == 0)
        return p->readRefs > 0 ? 0 : -1;
    if (p->readRefs <= 0)
        return -1;
    size_t avail = VFS_PIPE_BUF - p->count;
    if (avail == 0 && size > 0)
        return -11; // would block (full)
    size_t n = size < avail ? size : avail;
    for (size_t i = 0; i < n; i++)
    {
        p->buf[p->tail] = data[i];
        p->tail = (p->tail + 1) % VFS_PIPE_BUF;
    }
    p->count += (uint32_t)n;
    return (int)n;
}

// --- PTY line discipline (terminal-session master writes only) ---
//
// Applied in VFS_Write when the fd is the master write end of a session's
// input pipe (term_input) and any of ICANON/TECHO/TISIG is set in the
// session termios_flags. Ordinary pipes and the default flags==0 raw path
// are untouched. Delivered bytes land in the same ring the slave reads;
// echo goes to the peer (output) pipe so the master (GUI) displays it.

static VFS_PipeObj* vfs_terminal_peer(VFS_PipeObj* p)
{
    if (p == 0 || !p->is_terminal || p->session_id == 0)
        return 0;
    for (int i = 0; i < VFS_MAX_PIPES; i++)
    {
        VFS_PipeObj* q = &g_Pipes[i];
        if (q != p && q->in_use && q->is_terminal && q->session_id == p->session_id)
            return q;
    }
    return 0;
}

// Best-effort bounded push into a pipe ring: stops on would-block/error.
// Returns the number of bytes actually pushed (may be < size when full).
static size_t vfs_pipe_push_best_effort(VFS_PipeObj* p, const uint8_t* data, size_t size)
{
    size_t off = 0;
    while (off < size)
    {
        int r = vfs_pipe_write(p, data + off, size - off);
        if (r <= 0)
            break;
        off += (size_t)r;
    }
    return off;
}

static void vfs_terminal_echo(VFS_PipeObj* inPipe, const uint8_t* data, size_t size)
{
    VFS_PipeObj* peer = vfs_terminal_peer(inPipe);
    if (peer != 0)
        vfs_pipe_push_best_effort(peer, data, size);
}

// Record the slave task's pid on both session pipes (first slave-side
// read/write). Slave side is structural: read end of the input pipe or
// write end of the output pipe. Used for TISIG SIGINT delivery.
static void vfs_terminal_record_slave_pid(VFS_PipeObj* p, int pipe_write_end)
{
    int is_slave_side = p->term_input ? !pipe_write_end : pipe_write_end;
    if (!is_slave_side || p->session_pid != 0)
        return;
    int pid = Scheduler_GetPid();
    if (pid <= 0)
        return;
    p->session_pid = pid;
    VFS_PipeObj* peer = vfs_terminal_peer(p);
    if (peer != 0)
        peer->session_pid = pid;
}

// Run one master-written byte through the discipline. Returns 1 when the
// byte was consumed (echoed/buffered/delivered/signaled), 0 when delivery
// to the slave ring could not complete (ring full): the caller reports a
// short write and the un-consumed byte is retried later. Canonical line
// bytes already pushed are tracked in deliverOff so a retry never
// duplicates the partial line.
static int vfs_terminal_discipline_byte(VFS_PipeObj* inPipe, uint8_t b)
{
    uint32_t flags = inPipe->termios_flags;
    int canon = (flags & ICANON) != 0;
    int echo = (flags & TECHO) != 0;

    // Ctrl+C with TISIG: discard the line, echo ^C, signal the slave.
    // Never delivered as a byte.
    if (b == 0x03 && (flags & TISIG))
    {
        inPipe->linelen = 0;
        inPipe->deliverOff = 0;
        inPipe->line_overflow_logged = 0;
        if (echo)
            vfs_terminal_echo(inPipe, (const uint8_t*)"^C\n", 3);
        if (inPipe->session_pid > 0)
        {
            if (Scheduler_SendSignal(inPipe->session_pid, SIGINT) != 0)
                log_warn(MODULE, "PTY Ctrl+C: SIGINT to pid %d failed", inPipe->session_pid);
        }
        else
        {
            log_warn(MODULE, "PTY Ctrl+C dropped: slave pid unknown");
        }
        return 1;
    }

    if (!canon)
    {
        // Raw delivery plus optional echo; unconsumed when the ring is full.
        if (vfs_pipe_push_best_effort(inPipe, &b, 1) < 1)
            return 0;
        if (echo)
            vfs_terminal_echo(inPipe, &b, 1);
        return 1;
    }

    // Canonical mode: gate delivery until end-of-line.
    if (b == '\n')
    {
        // Deliver any not-yet-pushed line bytes, then the newline. On a
        // partial push, keep state so the caller's retry completes the
        // line without duplicating the already-pushed prefix. A pending
        // Ctrl+D EOF is NOT cancelled by later input.
        while (inPipe->deliverOff < inPipe->linelen)
        {
            size_t pushed = vfs_pipe_push_best_effort(
                inPipe, inPipe->linebuf + inPipe->deliverOff,
                (size_t)(inPipe->linelen - inPipe->deliverOff));
            inPipe->deliverOff += (int)pushed;
            if ((int)pushed == 0)
                return 0;
        }
        if (vfs_pipe_push_best_effort(inPipe, &b, 1) < 1)
            return 0;
        if (echo)
            vfs_terminal_echo(inPipe, &b, 1);
        inPipe->eof_pending = 0;
        inPipe->linelen = 0;
        inPipe->deliverOff = 0;
        inPipe->line_overflow_logged = 0;
    }
    else if (b == 0x08 || b == 0x7F)
    {
        if (inPipe->deliverOff > 0)
            return 0; // mid-delivery retry state: only '\n' may proceed
        if (inPipe->linelen > 0)
        {
            inPipe->linelen--;
            if (echo)
                vfs_terminal_echo(inPipe, (const uint8_t*)"\b \b", 3);
        }
    }
    else if (b == 0x04) // Ctrl+D: deliver buffered line, or EOF if empty
    {
        if (inPipe->linelen > inPipe->deliverOff)
        {
            size_t pushed = vfs_pipe_push_best_effort(
                inPipe, inPipe->linebuf + inPipe->deliverOff,
                (size_t)(inPipe->linelen - inPipe->deliverOff));
            inPipe->deliverOff += (int)pushed;
            if (inPipe->deliverOff < inPipe->linelen)
                return 0;
            inPipe->eof_pending = 0;
            inPipe->linelen = 0;
            inPipe->deliverOff = 0;
            inPipe->line_overflow_logged = 0;
        }
        else
        {
            inPipe->eof_pending = 1;
        }
    }
    else
    {
        if (inPipe->deliverOff > 0)
            return 0; // mid-delivery retry state: only '\n' may proceed
        if (inPipe->linelen < (int)sizeof(inPipe->linebuf))
        {
            inPipe->linebuf[inPipe->linelen++] = b;
        }
        else if (!inPipe->line_overflow_logged)
        {
            inPipe->line_overflow_logged = 1; // drop extra bytes, still echo
            log_warn(MODULE, "PTY line buffer full (session %u): dropping input",
                     inPipe->session_id);
        }
        if (echo)
            vfs_terminal_echo(inPipe, &b, 1);
    }
    return 1;
}

// --- read/write dispatch ---

int VFS_Write(fd_t file, uint8_t* data, size_t size)
{
    int slot = vfs_current_slot();
    VFS_FileDesc* e = vfs_entry(slot, file);
    if (e == 0 || e->kind == VFS_KIND_EMPTY)
        return -1;

    if (e->kind == VFS_KIND_DEVICE)
    {
        switch (e->dev_id)
        {
        case VFS_DEV_NULL:
            return (int)size; // /dev/null: discard writes
        case VFS_DEV_TTY:     // fall through: tty writes are console writes
        case VFS_FD_STDOUT:
        case VFS_FD_STDERR:
            for (size_t i = 0; i < size; i++)
                VGA_putc(data[i]);
            return (int)size;
        case VFS_FD_DEBUG:
            for (size_t i = 0; i < size; i++)
                e9_putc(data[i]);
            return (int)size;
        case VFS_FD_SERIAL:
            return (int)serial_write(data, size);
        case VFS_FD_STDIN:
            return 0;
        default:
            return -1;
        }
    }

    if (e->kind == VFS_KIND_PIPE)
    {
        if (!e->pipe_write_end)
            return -1;
        VFS_PipeObj* p = &g_Pipes[e->pipe_index];
        if (p->in_use && p->is_terminal)
            vfs_terminal_record_slave_pid(p, e->pipe_write_end);
        // PTY line discipline: master writes on the session input pipe only,
        // and only when the session opted in via termios flags (default 0 =
        // raw passthrough, unchanged behavior).
        if (p->in_use && p->is_terminal && p->term_input && p->termios_flags != 0)
        {
            size_t consumed = 0;
            for (size_t i = 0; i < size; i++)
            {
                if (!vfs_terminal_discipline_byte(p, data[i]))
                    break;
                consumed++;
            }
            if (consumed == 0 && size > 0)
                return -11; // slave ring full: caller retries (EAGAIN)
            return (int)consumed;
        }
        return vfs_pipe_write(p, data, size);
    }

    // FAT
    if (e->access_mode == O_RDONLY)
        return -1;
    if (e->fat_file->IsDirectory)
        return -1;
    return (int)fat_write(e->fat_file, (uint32_t)size, data);
}

int VFS_Read(fd_t file, uint8_t* data, size_t size)
{
    int slot = vfs_current_slot();
    VFS_FileDesc* e = vfs_entry(slot, file);
    if (e == 0 || e->kind == VFS_KIND_EMPTY)
        return -1;

    if (e->kind == VFS_KIND_DEVICE)
    {
        switch (e->dev_id)
        {
        case VFS_DEV_NULL:
            return 0; // /dev/null: EOF
        case VFS_DEV_TTY: // fall through: tty reads are stdin reads
        case VFS_FD_STDIN:
        {
            if (size == 0)
                return 0;
            int r = (int)keyboard_read(data, size);
            return r == 0 ? -11 : r; // would-block: libuser read() polls
        }
        case VFS_FD_SERIAL:
        {
            if (size == 0)
                return 0;
            int r = (int)serial_read(data, size);
            return r == 0 ? -11 : r;
        }
        default:
            return -1;
        }
    }

    if (e->kind == VFS_KIND_PIPE)
    {
        if (e->pipe_write_end)
            return -1;
        VFS_PipeObj* p = &g_Pipes[e->pipe_index];
        if (p->in_use && p->is_terminal)
        {
            vfs_terminal_record_slave_pid(p, e->pipe_write_end);
            // Ctrl+D on an empty canonical line reads as EOF (one 0), then
            // normal would-block/EOF ring semantics resume.
            if (p->term_input && p->eof_pending && p->count == 0)
            {
                p->eof_pending = 0;
                return 0;
            }
        }
        // Reads are otherwise raw: canonical gating already happened on the
        // master write path, so only completed lines are in the ring.
        return vfs_pipe_read(p, data, size);
    }

    // FAT
    if (e->access_mode == O_WRONLY)
        return -1;
    if (e->fat_file->IsDirectory)
        return -1;
    return (int)fat_read(e->fat_file, (uint32_t)size, data);
}

fd_t VFS_Open(const char* path, int flags)
{
    if (path == NULL)
        return -1;

    char resolved[VFS_PATH_MAX];
    if (VFS_ResolvePath(path, resolved, sizeof(resolved)) != 0)
        return -1;

    int slot = vfs_current_slot();
    int fd = vfs_alloc_fd_in(slot);
    if (fd < 0)
    {
        log_warn(MODULE, "Out of VFS file descriptors");
        return -1;
    }

    // /dev pseudo-devices: never touch the FAT volume.
    int devId = vfs_dev_lookup(resolved);
    if (devId >= 0)
    {
        VFS_FileDesc* dev = vfs_table(slot) + fd;
        dev->kind = VFS_KIND_DEVICE;
        dev->dev_id = devId;
        dev->access_mode = flags & (O_RDONLY | O_WRONLY | O_RDWR);
        if (dev->access_mode == 0)
            dev->access_mode = O_RDONLY;
        dev->fat_file = 0;
        dev->pipe_index = -1;
        dev->pipe_write_end = 0;
        log_debug(MODULE, "Opened %s as device fd %d", resolved, fd);
        return fd;
    }

    FAT_File* f = fat_open_ex(resolved, flags);
    if (f == NULL)
        return -1;

    VFS_FileDesc* t = vfs_table(slot);
    t[fd].kind = VFS_KIND_FAT;
    t[fd].access_mode = flags & (O_RDONLY | O_WRONLY | O_RDWR);
    if (t[fd].access_mode == 0)
        t[fd].access_mode = O_RDONLY;
    t[fd].dev_id = -1;
    t[fd].fat_file = f;
    t[fd].pipe_index = -1;
    t[fd].pipe_write_end = 0;

    log_debug(MODULE, "Opened %s as fd %d (flags 0x%x)", resolved, fd, flags);
    return fd;
}

int VFS_Close(fd_t file)
{
    int slot = vfs_current_slot();
    VFS_FileDesc* e = vfs_entry(slot, file);
    if (e == 0 || e->kind == VFS_KIND_EMPTY)
        return -1;
    vfs_release_entry(e);
    log_debug(MODULE, "Closed fd %d", file);
    return 0;
}

int VFS_Dup2(fd_t oldfd, fd_t newfd)
{
    int slot = vfs_current_slot();
    VFS_FileDesc* t = vfs_table(slot);
    if (t == 0)
        return -1;

    VFS_FileDesc* src = vfs_entry(slot, oldfd);
    if (src == 0 || src->kind == VFS_KIND_EMPTY)
        return -1;

    if (newfd < 0)
    {
        newfd = vfs_alloc_fd_in(slot);
        if (newfd < 0)
            return -1;
    }
    if (newfd < 0 || newfd >= VFS_MAX_FDS)
        return -1;
    if (newfd == oldfd)
        return newfd;

    VFS_FileDesc copy = *src;
    if (t[newfd].kind != VFS_KIND_EMPTY)
        vfs_release_entry(&t[newfd]);
    t[newfd] = copy;
    vfs_retain_entry(&t[newfd]);
    return newfd;
}

int VFS_Pipe(fd_t fds[2])
{
    if (fds == NULL)
        return -1;

    int pipeIdx = -1;
    for (int i = 0; i < VFS_MAX_PIPES; i++)
    {
        if (!g_Pipes[i].in_use)
        {
            pipeIdx = i;
            break;
        }
    }
    if (pipeIdx < 0)
        return -1;

    int slot = vfs_current_slot();
    VFS_FileDesc* t = vfs_table(slot);
    if (t == 0)
        return -1;

    int rfd = -1;
    int wfd = -1;
    for (int i = VFS_FD_FAT_BASE; i < VFS_MAX_FDS; i++)
    {
        if (t[i].kind == VFS_KIND_EMPTY)
        {
            if (rfd < 0)
                rfd = i;
            else
            {
                wfd = i;
                break;
            }
        }
    }
    if (rfd < 0 || wfd < 0)
        return -1;

    VFS_PipeObj* p = &g_Pipes[pipeIdx];
    memset(p, 0, sizeof(*p));
    p->in_use = 1;
    p->readRefs = 1;
    p->writeRefs = 1;

    memset(&t[rfd], 0, sizeof(t[rfd]));
    t[rfd].kind = VFS_KIND_PIPE;
    t[rfd].access_mode = O_RDONLY;
    t[rfd].dev_id = -1;
    t[rfd].pipe_index = pipeIdx;
    t[rfd].pipe_write_end = 0;

    memset(&t[wfd], 0, sizeof(t[wfd]));
    t[wfd].kind = VFS_KIND_PIPE;
    t[wfd].access_mode = O_WRONLY;
    t[wfd].dev_id = -1;
    t[wfd].pipe_index = pipeIdx;
    t[wfd].pipe_write_end = 1;

    fds[0] = rfd;
    fds[1] = wfd;
    return 0;
}

// --- terminal session helpers ---

static uint32_t g_NextTerminalSession = 1;

static VFS_PipeObj* vfs_terminal_pipe_for(fd_t fd)
{
    VFS_FileDesc* e = vfs_entry(vfs_current_slot(), fd);
    if (e == 0 || e->kind != VFS_KIND_PIPE || e->pipe_index < 0)
        return 0;
    VFS_PipeObj* p = &g_Pipes[e->pipe_index];
    return (p->in_use && p->is_terminal) ? p : 0;
}

int VFS_MarkTerminalSession(fd_t master_write_fd, fd_t master_read_fd,
                            uint16_t cols, uint16_t rows)
{
    int slot = vfs_current_slot();
    VFS_FileDesc* t = vfs_table(slot);
    VFS_FileDesc* mw = vfs_entry(slot, master_write_fd);
    VFS_FileDesc* mr = vfs_entry(slot, master_read_fd);
    if (t == 0 || mw == 0 || mr == 0)
        return -1;
    // Master write fd: write end of the parent->child pipe.
    // Master read fd:  read end of the child->parent pipe.
    if (mw->kind != VFS_KIND_PIPE || !mw->pipe_write_end ||
        mr->kind != VFS_KIND_PIPE || mr->pipe_write_end ||
        mw->pipe_index < 0 || mr->pipe_index < 0 ||
        mw->pipe_index == mr->pipe_index)
        return -1;

    VFS_PipeObj* inPipe = &g_Pipes[mw->pipe_index];   // GUI -> shell
    VFS_PipeObj* outPipe = &g_Pipes[mr->pipe_index];  // shell -> GUI
    if (!inPipe->in_use || !outPipe->in_use ||
        inPipe->is_terminal || outPipe->is_terminal)
        return -1;

    if (cols == 0)
        cols = VFS_TERMINAL_DEFAULT_COLS;
    if (rows == 0)
        rows = VFS_TERMINAL_DEFAULT_ROWS;

    uint32_t sessionId = g_NextTerminalSession++;
    if (g_NextTerminalSession == 0)
        g_NextTerminalSession = 1; // session 0 means "not a terminal pipe"

    VFS_PipeObj* both[2] = { inPipe, outPipe };
    for (int i = 0; i < 2; i++)
    {
        both[i]->is_terminal = 1;
        both[i]->session_id = sessionId;
        both[i]->cols = cols;
        both[i]->rows = rows;
        both[i]->termios_flags = 0; // raw: ICANON/TECHO/TISIG clear
        both[i]->session_pid = 0;
        both[i]->linelen = 0;
        both[i]->deliverOff = 0;
        both[i]->eof_pending = 0;
        both[i]->line_overflow_logged = 0;
    }
    inPipe->term_input = 1;  // master -> slave stdin (discipline applies here)
    outPipe->term_input = 0; // slave stdout -> master (echo lands here)

    mw->terminal_side = VFS_TERM_SIDE_MASTER;
    mr->terminal_side = VFS_TERM_SIDE_MASTER;
    // Tag the peer (slave) ends present in this table so dup2/spawn carry
    // the slave side into the child. Peers already dup2'ed onto 0/1 are
    // found by pipe_index here too.
    for (int i = 0; i < VFS_MAX_FDS; i++)
    {
        if (t[i].kind == VFS_KIND_PIPE &&
            t[i].pipe_index == mw->pipe_index && !t[i].pipe_write_end)
            t[i].terminal_side = VFS_TERM_SIDE_SLAVE;
        else if (t[i].kind == VFS_KIND_PIPE &&
                 t[i].pipe_index == mr->pipe_index && t[i].pipe_write_end)
            t[i].terminal_side = VFS_TERM_SIDE_SLAVE;
    }
    return 0;
}

int VFS_TerminalIsTerminal(fd_t fd)
{
    return vfs_terminal_pipe_for(fd) != 0;
}

int VFS_TerminalSide(fd_t fd)
{
    VFS_FileDesc* e = vfs_entry(vfs_current_slot(), fd);
    if (e == 0 || vfs_terminal_pipe_for(fd) == 0)
        return VFS_TERM_SIDE_NONE;
    if (e->terminal_side == VFS_TERM_SIDE_MASTER ||
        e->terminal_side == VFS_TERM_SIDE_SLAVE)
        return e->terminal_side;
    // Inherited/dup2'ed before marking, or a peer closed at mark time:
    // fall back to "not the fd the parent marked" is unknowable, so
    // report NONE rather than guessing a side.
    return VFS_TERM_SIDE_NONE;
}

int VFS_TerminalGetWinsize(fd_t fd, VFS_WinSize* out)
{
    VFS_PipeObj* p = vfs_terminal_pipe_for(fd);
    if (p == 0 || out == NULL)
        return -1;
    memset(out, 0, sizeof(*out));
    out->ws_col = p->cols;
    out->ws_row = p->rows;
    return 0;
}

int VFS_TerminalSetWinsize(fd_t fd, uint16_t cols, uint16_t rows)
{
    VFS_PipeObj* p = vfs_terminal_pipe_for(fd);
    if (p == 0)
        return -1;
    if (cols == 0)
        cols = VFS_TERMINAL_DEFAULT_COLS;
    if (rows == 0)
        rows = VFS_TERMINAL_DEFAULT_ROWS;
    // Both pipes of the session share the size (update via any fd).
    for (int i = 0; i < VFS_MAX_PIPES; i++)
    {
        if (g_Pipes[i].in_use && g_Pipes[i].is_terminal &&
            g_Pipes[i].session_id == p->session_id && p->session_id != 0)
        {
            g_Pipes[i].cols = cols;
            g_Pipes[i].rows = rows;
        }
    }
    p->cols = cols;
    p->rows = rows;
    return 0;
}

int VFS_Ioctl(fd_t fd, unsigned long request, void* arg)
{
    VFS_PipeObj* p = vfs_terminal_pipe_for(fd);
    if (p == 0 || arg == NULL)
        return -1;

    if (request == VFS_TIOCGWINSZ)
        return VFS_TerminalGetWinsize(fd, (VFS_WinSize*)arg);
    if (request == VFS_TIOCSWINSZ)
    {
        VFS_WinSize* ws = (VFS_WinSize*)arg;
        return VFS_TerminalSetWinsize(fd, ws->ws_col, ws->ws_row);
    }
    if (request == TCGETS)
    {
        *(uint32_t*)arg = p->termios_flags;
        return 0;
    }
    if (request == TCSETS)
    {
        // Keep both pipes of the session in agreement. The stored bits now
        // drive the PTY line discipline on master writes (see vfs.h).
        uint32_t flags = *(uint32_t*)arg & (ICANON | TECHO | TISIG);
        if ((p->termios_flags & ICANON) && !(flags & ICANON))
        {
            // Leaving canonical mode: discard any partial line (matches the
            // console keyboard driver's TCSETS behavior).
            VFS_PipeObj* peer = vfs_terminal_peer(p);
            if (p->term_input)
                p->linelen = 0;
            if (peer != 0 && peer->term_input)
                peer->linelen = 0;
        }
        for (int i = 0; i < VFS_MAX_PIPES; i++)
        {
            if (g_Pipes[i].in_use && g_Pipes[i].is_terminal &&
                g_Pipes[i].session_id == p->session_id && p->session_id != 0)
                g_Pipes[i].termios_flags = flags;
        }
        p->termios_flags = flags;
        return 0;
    }
    return -1;
}

int VFS_Lseek(fd_t file, int32_t offset, int whence)
{
    int slot = vfs_current_slot();
    VFS_FileDesc* e = vfs_entry(slot, file);
    if (e == 0 || e->kind != VFS_KIND_FAT)
        return -1;
    return fat_seek(e->fat_file, offset, whence);
}

int VFS_Stat(const char* path, SyscallStat* out)
{
    if (path == NULL || out == NULL)
        return -1;
    char resolved[VFS_PATH_MAX];
    if (VFS_ResolvePath(path, resolved, sizeof(resolved)) != 0)
        return -1;
    if (vfs_is_dev_dir(resolved))
    {
        memset(out, 0, sizeof(*out));
        out->isDir = 1;
        out->mode = 0040755u;
        return 0;
    }
    if (vfs_dev_lookup(resolved) >= 0)
    {
        memset(out, 0, sizeof(*out));
        out->mode = 0020666u; // character device
        return 0;
    }
    FAT_Stat st;
    if (fat_stat(resolved, &st) != 0)
        return -1;
    memset(out, 0, sizeof(*out));
    out->size = st.size;
    out->isDir = (unsigned char)(st.isDir ? 1 : 0);
    out->mode = st.mode;
    out->mtime = st.mtime;
    return 0;
}

int VFS_Fstat(fd_t file, SyscallStat* out)
{
    if (out == NULL)
        return -1;
    memset(out, 0, sizeof(*out));

    int slot = vfs_current_slot();
    VFS_FileDesc* e = vfs_entry(slot, file);
    if (e == 0 || e->kind == VFS_KIND_EMPTY)
        return -1;

    if (e->kind == VFS_KIND_FAT)
    {
        FAT_File* f = e->fat_file;
        out->isDir = f->IsDirectory ? 1 : 0;
        out->size = f->IsDirectory ? 0 : f->Size;
        out->mode = f->IsDirectory ? 0040755u : 0100644u;
        out->mtime = 0;
        return 0;
    }

    out->isDir = 0;
    out->size = 0;
    out->mode = 0020666u; // character device, rw for all (approximation)
    out->mtime = 0;
    return 0;
}

int VFS_GetCwd(char* buf, size_t size)
{
    if (buf == NULL || size == 0)
        return -1;
    return Scheduler_GetCwd(buf, (uint32_t)size);
}

int VFS_Chdir(const char* path)
{
    if (path == NULL)
        return -1;
    char resolved[VFS_PATH_MAX];
    if (VFS_ResolvePath(path, resolved, sizeof(resolved)) != 0)
        return -1;
    if (vfs_is_dev_dir(resolved))
        return Scheduler_SetCwd(resolved);
    FAT_Stat st;
    if (fat_stat(resolved, &st) != 0 || !st.isDir)
        return -1;
    return Scheduler_SetCwd(resolved);
}

int VFS_Unlink(const char* path)
{
    if (path == NULL)
        return -1;
    char resolved[VFS_PATH_MAX];
    if (VFS_ResolvePath(path, resolved, sizeof(resolved)) != 0)
        return -1;
    return fat_unlink(resolved);
}

int VFS_Mkdir(const char* path)
{
    if (path == NULL)
        return -1;
    char resolved[VFS_PATH_MAX];
    if (VFS_ResolvePath(path, resolved, sizeof(resolved)) != 0)
        return -1;
    return fat_mkdir(resolved);
}

int VFS_Rmdir(const char* path)
{
    if (path == NULL)
        return -1;
    char resolved[VFS_PATH_MAX];
    if (VFS_ResolvePath(path, resolved, sizeof(resolved)) != 0)
        return -1;
    return fat_rmdir(resolved);
}

int VFS_Rename(const char* oldPath, const char* newPath)
{
    if (oldPath == NULL || newPath == NULL)
        return -1;
    char oldResolved[VFS_PATH_MAX];
    char newResolved[VFS_PATH_MAX];
    if (VFS_ResolvePath(oldPath, oldResolved, sizeof(oldResolved)) != 0)
        return -1;
    if (VFS_ResolvePath(newPath, newResolved, sizeof(newResolved)) != 0)
        return -1;
    return fat_rename(oldResolved, newResolved);
}

int VFS_Truncate(const char* path, uint32_t newSize)
{
    if (path == NULL)
        return -1;
    char resolved[VFS_PATH_MAX];
    if (VFS_ResolvePath(path, resolved, sizeof(resolved)) != 0)
        return -1;
    return fat_truncate(resolved, newSize);
}

int VFS_Readdir(const char* path, uint32_t index, SyscallDirent* out)
{
    if (path == NULL || out == NULL)
        return -1;
    char resolved[VFS_PATH_MAX];
    if (VFS_ResolvePath(path, resolved, sizeof(resolved)) != 0)
        return -1;
    if (vfs_is_dev_dir(resolved))
    {
        if (index >= VFS_DEV_COUNT)
            return 0;
        memset(out, 0, sizeof(*out));
        vfs_strcpy_bounded(out->name, g_DevNodes[index].name, sizeof(out->name));
        out->isDir = 0;
        return 1;
    }
    uint32_t size = 0;
    int isDir = 0;
    int r = fat_readdir(resolved, index, out->name, sizeof(out->name), &size, &isDir);
    if (r == 1)
    {
        out->size = size;
        out->isDir = (unsigned char)(isDir ? 1 : 0);
        out->pad[0] = out->pad[1] = out->pad[2] = 0;
    }
    return r;
}

int VFS_FdReaddir(fd_t file, SyscallDirent* out)
{
    if (out == NULL)
        return -1;
    int slot = vfs_current_slot();
    VFS_FileDesc* e = vfs_entry(slot, file);
    if (e == 0 || e->kind != VFS_KIND_FAT)
        return -1;
    uint32_t size = 0;
    int isDir = 0;
    int r = fat_readdir_fd(e->fat_file, out->name, sizeof(out->name), &size, &isDir);
    if (r == 1)
    {
        out->size = size;
        out->isDir = (unsigned char)(isDir ? 1 : 0);
        out->pad[0] = out->pad[1] = out->pad[2] = 0;
    }
    return r;
}
