#pragma once
#include <stdint.h>

// RazOS i386 int 0x80 syscall ABI (shared by kernel and userland).
// Registers: eax = syscall number, ebx/ecx/edx/esi/edi/ebp = args 1..6.
// Return value: eax (negative values indicate errors).

#define SYS_EXIT        0
#define SYS_WRITE       1
#define SYS_GET_TICKS   2
#define SYS_YIELD       3
#define SYS_READ        4
#define SYS_OPEN        5
#define SYS_CLOSE       6
#define SYS_EXEC        7
#define SYS_GETPID      8
#define SYS_SLEEP       9
#define SYS_SPAWN       10
#define SYS_WAITPID     11
#define SYS_READDIR     12
#define SYS_MEMINFO     13
#define SYS_GETPPID     14
#define SYS_KILL        15
#define SYS_PS          16
#define SYS_LSEEK       17
#define SYS_STAT        18
#define SYS_FSTAT       19
#define SYS_GETCWD      20
#define SYS_CHDIR       21
#define SYS_UNLINK      22
#define SYS_MKDIR       23
#define SYS_RMDIR       24
#define SYS_RENAME      25
#define SYS_TRUNCATE    26
#define SYS_FDREADDIR   27
#define SYS_DUP2        28
#define SYS_PIPE        29
#define SYS_SIGNAL      30
#define SYS_SIGRETURN   31
#define SYS_SIGPROCMASK 32
#define SYS_IOCTL       33
#define SYS_BRK         34
#define SYS_MOUSE       35
#define SYS_PRESENT_FRAME 36
#define SYS_TERMINAL_SESSION 37
#define SYS_FB_INFO     38
#define SYS_FB_ENABLE   39
#define SYS_FB_BLIT     40
#define SYS_FB_TEXT     41
// NOTE: spec asked for 41 after FB_BLIT(40), but 41 is already SYS_FB_TEXT;
// INPUT_NEXT takes the next free number 42 to avoid renumbering the ABI.
#define SYS_INPUT_NEXT  42
#define SYS_GET_TIME    43
#define SYS_FB_GET_FONT 44
#define SYS_SHUTDOWN    45
#define SYS_REBOOT      46
#define SYS_FB_MAP      47
#define SYS_MMAP        48
#define SYS_MUNMAP      49

// mmap prot/flags (minimal subset)
#define PROT_NONE   0x0
#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define PROT_EXEC   0x4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON      MAP_ANONYMOUS

#define MAP_FAILED ((void*)-1)

// Framebuffer modes for SYS_FB_ENABLE (arg1). FB_MODE_OFF restores the
// text console.
#define FB_MODE_1024x768x32 0
#define FB_MODE_1280x720x32 1
#define FB_MODE_OFF         (-1)

// Mouse event snapshot (SYS_MOUSE). x/y are text-cell coordinates (80x25).
typedef struct {
    int x;
    int y;
    int dx;
    int dy;
    int wheel;    // accumulated wheel delta since last poll (+up / -down)
    int buttons;  // bit0=left, bit1=right, bit2=middle
    int pressed;  // bit mask (same bits as buttons): went down since last poll
    int released; // bit mask (same bits as buttons): went up since last poll
} SyscallMouseEvent;

// Unified input event (SYS_INPUT_NEXT, arg1 = InputEvent*). Returns 1 when
// an event was filled, 0 when the queue is empty, -1 on a bad pointer.
// seq increments per event; ticks = Scheduler_GetTicks() at enqueue.
#define INPUT_EVENT_KEY   1  // key = byte delivered to the keyboard ring
                             // (incl. sentinels >= 0x80, e.g. wheel/extended)
#define INPUT_EVENT_MOUSE 2  // snapshot after a mouse packet: x/y absolute
                             // cells, dx/dy raw counts of that packet
                             // (dy positive = down), wheel delta, buttons
                             // level + this-packet pressed/released edges
typedef struct {
    uint32_t seq;
    uint32_t ticks;
    int type;     // INPUT_EVENT_*
    int x;
    int y;
    int dx;
    int dy;
    int wheel;
    int buttons;  // bit0=left, bit1=right, bit2=middle
    int pressed;  // edge mask from that packet (same bits as buttons)
    int released; // edge mask from that packet
    int key;      // INPUT_EVENT_KEY only: delivered byte
} InputEvent;

// Full 80x25 text frame for SYS_PRESENT_FRAME (arg1 = SyscallFrame*).
// Cell packing (little-endian): low byte = char, high byte = VGA attr.
typedef struct {
    unsigned short cells[2000];
    int cursor_x;
    int cursor_y;
    int cursor_visible; // nonzero = show hardware cursor at cursor_x/cursor_y
} SyscallFrame;

// Terminal-session marking for SYS_TERMINAL_SESSION (arg1 = SyscallTerminalSession*).
// Marks a pipe pair as a GUI<->shell terminal session (PTY-like endpoint):
// master_write_fd = write end fed to the child's stdin, master_read_fd = read
// end receiving the child's stdout. cols/rows = terminal size (0 = default).
typedef struct {
    int master_write_fd;
    int master_read_fd;
    unsigned short cols;
    unsigned short rows;
} SyscallTerminalSession;

// Framebuffer info for SYS_FB_INFO (arg1 = SyscallFbInfo*). fb_active=1 when
// a Bochs/QEMU VBE display + linear framebuffer were probed; mode_set=1 after
// SYS_FB_ENABLE programmed the graphics mode. width/height/pitch(px)/bpp
// describe the mode SYS_FB_ENABLE will set (1024x768x32).
typedef struct {
    int width;
    int height;
    int pitch;      // row stride in pixels
    int bpp;
    int fb_active;
    int mode_set;
} SyscallFbInfo;

// Map the linear framebuffer into the calling process's address space
// (user-accessible, identity-mapped). Returns the LFB virtual address and
// geometry so games can render directly without per-frame SYS_FB_BLIT copies.
typedef struct {
    uint32_t addr;      // virtual address of linear framebuffer (identity-mapped)
    uint32_t size;      // bytes mapped
    uint32_t width;
    uint32_t height;
    uint32_t pitch;     // bytes per scanline
    uint32_t bpp;
} SyscallFbMap;

// SYS_MMAP arg (arg1 = SyscallMmap*). Anonymous mappings only for now.
// On success returns mapped address in `result` and 0 from syscall; on error -1.
typedef struct {
    uint32_t addr;    // hint (0 = kernel chooses)
    uint32_t length;
    uint32_t prot;    // PROT_*
    uint32_t flags;   // MAP_*
    uint32_t fd;      // unused for anonymous
    uint32_t offset;  // unused for anonymous
    uint32_t result;  // out: mapped address
} SyscallMmap;

// SYS_MUNMAP arg
typedef struct {
    uint32_t addr;
    uint32_t length;
} SyscallMunmap;

// Pixel blit for SYS_FB_BLIT (arg1 = SyscallFbBlit*). pixels points to w*h
// user pixels, row-major, each 0x00RRGGBB. x/y may be negative (clipped).
typedef struct {
    int x;
    int y;
    int w;
    int h;
    const uint32_t* pixels;
} SyscallFbBlit;

// Text-frame presentation for SYS_FB_TEXT (arg1 = SyscallFbText*). Renders a
// cols x rows grid of VGA text cells (low byte = char, high byte = VGA attr)
// into the active framebuffer using the VGA 8x16 font, each cell scaled by
// `scale` (1 = 8x16 px, 2 = 16x32 px, ...). cursor_x/cursor_y are cell
// coordinates; cursor_visible swaps that cell's colors (block cursor).
// Requires a framebuffer mode set via SYS_FB_ENABLE.
typedef struct {
    const unsigned short* cells;
    int cols;
    int rows;
    int scale;
    int cursor_x;
    int cursor_y;
    int cursor_visible;
} SyscallFbText;

// Window size for TIOCGWINSZ/TIOCSWINSZ ioctls on terminal-session fds.
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414
typedef struct {
    unsigned short ws_row;
    unsigned short ws_col;
    unsigned short ws_xpixel;
    unsigned short ws_ypixel;
} SyscallWinSize;

// Signal numbers (subset).
#define SIGHUP      1
#define SIGINT      2
#define SIGQUIT     3
#define SIGILL      4
#define SIGTRAP     5
#define SIGABRT     6
#define SIGBUS      7
#define SIGFPE      8
#define SIGKILL     9
#define SIGUSR1     10
#define SIGSEGV     11
#define SIGUSR2     12
#define SIGPIPE     13
#define SIGALRM     14
#define SIGTERM     15
#define SIGCHLD     17
#define SIGCONT     18
#define SIGSTOP     19
#define SIGTSTP     20

// Signal dispositions (SYS_SIGNAL handler argument / return value).
#define SIG_DFL     0
#define SIG_IGN     1

// Saved user context for signal delivery (see SYS_SIGRETURN).
typedef struct {
    unsigned int eax, ebx, ecx, edx, esi, edi, ebp;
    unsigned int esp, eip, eflags;
} SyscallSigFrame;

// termios ioctl commands / flags (SYS_IOCTL on fd 0).
#define TCGETS      0x5401
#define TCSETS      0x5402
#define ICANON      0x0001
#define TECHO       0x0002
#define TISIG       0x0004

// open() flags
#define O_RDONLY        0x0000
#define O_WRONLY        0x0001
#define O_RDWR          0x0002
#define O_CREAT         0x0040
#define O_TRUNC         0x0200
#define O_APPEND        0x0400

// lseek() whence
#define SEEK_SET        0
#define SEEK_CUR        1
#define SEEK_END        2

// waitpid options
#define WNOHANG         1

// Standard file descriptors
#define FD_STDIN        0
#define FD_STDOUT       1
#define FD_STDERR       2
#define FD_DEBUG        3
#define FD_SERIAL       4

#define TASK_NAME_MAX   16

typedef struct {
    unsigned int size;
    unsigned char isDir;
    unsigned char pad[3];
    unsigned int mode;    // file type + permissions (0100644 file, 0040755 dir)
    unsigned int mtime;   // seconds since 1970-01-01 UTC (0 if unknown)
} SyscallStat;

typedef struct {
    int pid;
    int ppid;
    unsigned int state;   // 0=ready,1=running,2=blocked,3=exited,4=zombie
    unsigned int isUser;
    char name[TASK_NAME_MAX];
} SyscallProcInfo;

typedef struct {
    char name[64];
    unsigned int size;
    unsigned char isDir;
    unsigned char pad[3];
} SyscallDirent;
