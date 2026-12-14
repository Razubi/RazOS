// ptytest - terminal-session discipline test (SYS_TERMINAL_SESSION).
//
// Creates a pipe pair marked as a terminal session, spawns /bin/cat.elf
// with the slave ends on its fds 0/1, restores ptytest's own fds, then
// drives the master ends and checks the line discipline (kernel side):
//
//   1. TCSETS on the master write fd with ICANON|TECHO.
//   2. "abc" with no newline: echo "abc" reaches the master read end,
//      but cat has received nothing (no "abc\n" yet - canonical hold).
//   3. "\n": canonical delivery - cat output "abc\n" appears.
//   4. "xy<BS>z\n": backspace erases 'y' in the discipline, so cat
//      outputs "xz\n" (echo bytes may interleave; we look for "xz").
//
// Prints exactly one result line ("PTYTEST PASS" or
// "PTYTEST FAIL: <detail>") to the real stdout and always exits 0, so a
// regression harness / manual run can grep for the verdict.
//
// NOTE: cat.elf polls a non-blocking stdin and gives up after ~2000 idle
// reads, so the steps below wait only until their needle appears (with a
// bounded tick deadline) rather than sleeping fixed durations.
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <syscall.h>
#include <termios.h>

#define ACC_CAP 1024
// Tick budget per wait (100 Hz): generous, but the wait returns as soon
// as the expected bytes arrive, so cat's idle budget is not burned.
#define WAIT_TICKS 300u

static char g_Acc[ACC_CAP];
static int g_AccLen = 0;
static int g_MasterRead = -1;

// Non-blocking drain of the master read end into the accumulator.
// Returns the number of bytes appended this call (0 = would block / EOF).
static int drain_master(void)
{
    int total = 0;
    for (;;)
    {
        char buf[128];
        int n = read_raw(g_MasterRead, buf, sizeof(buf));
        if (n <= 0)
            break; // -11 would block, 0 EOF, -1 error: nothing more now
        for (int i = 0; i < n && g_AccLen < ACC_CAP - 1; i++)
            g_Acc[g_AccLen++] = buf[i];
        total += n;
    }
    g_Acc[g_AccLen] = '\0';
    return total;
}

static int acc_contains_from(const char* needle, int start)
{
    int nlen = (int)strlen(needle);
    if (nlen <= 0 || start < 0 || start + nlen > g_AccLen)
        return 0;
    for (int i = start; i + nlen <= g_AccLen; i++)
    {
        if (memcmp(g_Acc + i, needle, (size_t)nlen) == 0)
            return 1;
    }
    return 0;
}

static int acc_contains(const char* needle)
{
    return acc_contains_from(needle, 0);
}

// Poll until `needle` appears in the accumulator at/after `start`
// (or the tick deadline passes). Returns 1 if seen. Searching from a
// marker taken before a write prevents the discipline's own echo from
// satisfying a check meant for cat's output.
static int wait_for_from(const char* needle, int start)
{
    uint32_t deadline = get_ticks() + WAIT_TICKS;
    for (;;)
    {
        drain_master();
        if (acc_contains_from(needle, start))
            return 1;
        if ((int32_t)(get_ticks() - deadline) >= 0)
            return 0;
        sleep_ticks(1);
    }
}

static int wait_for(const char* needle)
{
    return wait_for_from(needle, 0);
}

// Write all bytes to the master write fd, yielding while it would block.
static int write_master(int fd, const char* s)
{
    int len = (int)strlen(s);
    int done = 0;
    uint32_t deadline = get_ticks() + WAIT_TICKS;
    while (done < len)
    {
        int w = write_raw(fd, s + done, (size_t)(len - done));
        if (w > 0)
        {
            done += w;
            continue;
        }
        if (w != -11)
            return -1; // -1 error (or 0): give up
        if ((int32_t)(get_ticks() - deadline) >= 0)
            return -1;
        yield();
    }
    return 0;
}

static void fail_and_cleanup(const char* detail, int masterWrite, int masterRead,
                             int childPid)
{
    printf("PTYTEST FAIL: %s\n", detail);
    (void)fflush(stdout);
    if (childPid > 0)
    {
        (void)kill(childPid, SIGTERM);
        int st = 0;
        (void)waitpid(childPid, &st, 0);
    }
    if (masterWrite >= 0)
        close(masterWrite);
    if (masterRead >= 0)
        close(masterRead);
}

int main(int argc, char** argv, char** envp)
{
    (void)argc; (void)argv; (void)envp;

    int inPipe[2];   // master(game GUI side) -> slave(cat stdin)
    int outPipe[2];  // slave(cat stdout) -> master(game GUI side)
    if (pipe(inPipe) != 0 || pipe(outPipe) != 0)
    {
        printf("PTYTEST FAIL: pipe() failed\n");
        return 0;
    }
    int masterWrite = inPipe[1];
    int masterRead = outPipe[0];
    g_MasterRead = masterRead;

    // Save our own stdin/stdout (pattern copied from gui.c start_shell()).
    int savedIn = dup(0);
    int savedOut = dup(1);
    if (savedIn < 0 || savedOut < 0)
    {
        if (savedIn >= 0) close(savedIn);
        if (savedOut >= 0) close(savedOut);
        close(inPipe[0]); close(inPipe[1]);
        close(outPipe[0]); close(outPipe[1]);
        printf("PTYTEST FAIL: dup() of fd 0/1 failed in=%d out=%d\n", savedIn, savedOut);
        return 0;
    }

    // Mark the pair as a terminal session before dup2/spawn so cat
    // inherits slave ends with the requested window size.
    if (terminal_session(masterWrite, masterRead, 62, 17) != 0)
    {
        printf("PTYTEST FAIL: terminal_session() failed\n");
        if (savedIn >= 0) close(savedIn);
        if (savedOut >= 0) close(savedOut);
        close(inPipe[0]); close(inPipe[1]);
        close(outPipe[0]); close(outPipe[1]);
        return 0;
    }

    dup2(inPipe[0], 0);
    dup2(outPipe[1], 1);

    char* catArgv[2];
    catArgv[0] = "cat";
    catArgv[1] = (char*)0;
    int childPid = spawn("/bin/cat.elf", catArgv, (char* const*)0);

    // Restore our own fds; from here printf() reaches the real terminal.
    dup2(savedIn, 0);
    close(savedIn);
    dup2(savedOut, 1);
    close(savedOut);
    close(inPipe[0]);   // slave ends belong to the child now
    close(outPipe[1]);

    if (childPid < 0)
    {
        printf("PTYTEST FAIL: spawn /bin/cat.elf failed\n");
        close(masterWrite);
        close(masterRead);
        return 0;
    }

    // --- 1. Discipline flags via TCSETS on the master write fd. ---
    termios tio;
    tio.c_lflag = (uint32_t)(ICANON | TECHO);
    if (ioctl(masterWrite, TCSETS, &tio) != 0)
    {
        fail_and_cleanup("ioctl TCSETS (ICANON|TECHO) on master fd failed",
                         masterWrite, masterRead, childPid);
        return 0;
    }

    // --- 2. "abc" (no newline): echo only, canonical hold. ---
    if (write_master(masterWrite, "abc") != 0)
    {
        fail_and_cleanup("write_raw \"abc\" to master failed",
                         masterWrite, masterRead, childPid);
        return 0;
    }
    if (!wait_for("abc"))
    {
        fail_and_cleanup("no echo \"abc\" from discipline (TECHO?)",
                         masterWrite, masterRead, childPid);
        return 0;
    }
    // One more short settle+drain: cat must not have emitted "abc\n" yet,
    // because canonical mode holds the line until a newline arrives.
    {
        uint32_t settle = get_ticks() + 20u; // ~200 ms
        while ((int32_t)(get_ticks() - settle) < 0)
        {
            drain_master();
            sleep_ticks(1);
        }
    }
    if (acc_contains("abc\n"))
    {
        fail_and_cleanup("cat received \"abc\" before newline (canonical hold broken)",
                         masterWrite, masterRead, childPid);
        return 0;
    }

    // --- 3. "\n": the held line is delivered, cat echoes it back. ---
    // Search only bytes after this marker: the discipline's echo of the
    // newline itself would otherwise complete an "abc\n" match on its own;
    // from the marker, "abc\n" can only come from cat's output.
    int marker3 = g_AccLen;
    if (write_master(masterWrite, "\n") != 0)
    {
        fail_and_cleanup("write_raw newline to master failed",
                         masterWrite, masterRead, childPid);
        return 0;
    }
    if (!wait_for_from("abc\n", marker3))
    {
        fail_and_cleanup("no cat output \"abc\\n\" after newline (canonical delivery?)",
                         masterWrite, masterRead, childPid);
        return 0;
    }

    // --- 4. "xy<BS>z\n": backspace erases 'y', cat outputs "xz\n". ---
    int marker4 = g_AccLen;
    if (write_master(masterWrite, "xy\bz\n") != 0)
    {
        fail_and_cleanup("write_raw \"xy<BS>z\\n\" to master failed",
                         masterWrite, masterRead, childPid);
        return 0;
    }
    if (!wait_for_from("xz", marker4))
    {
        fail_and_cleanup("no \"xz\" from cat after backspace (discipline erase?)",
                         masterWrite, masterRead, childPid);
        return 0;
    }

    printf("PTYTEST PASS\n");
    (void)fflush(stdout);

    // Kill and reap cat, then drop the master ends.
    (void)kill(childPid, SIGTERM);
    {
        int st = 0;
        (void)waitpid(childPid, &st, 0);
    }
    close(masterWrite);
    close(masterRead);
    return 0;
}
