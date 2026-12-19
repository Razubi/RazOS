#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <string.h>
#include <signal.h>

#include "session.h"
#include "term.h"
#include "wm.h"

static int start_session(const char* path, char* const* argv, int* inFd, int* outFd, const char* name)
{
    (void)name;
    int inPipe[2];
    int outPipe[2];
    if (pipe(inPipe) != 0)
        return -1;
    if (pipe(outPipe) != 0)
    {
        close(inPipe[0]);
        close(inPipe[1]);
        return -1;
    }

    int savedIn = dup(0);
    int savedOut = dup(1);
    int savedErr = dup(2);

    (void)terminal_session(inPipe[1], outPipe[0], TERM_W, TERM_VIEW);

    dup2(inPipe[0], 0);
    dup2(outPipe[1], 1);
    if (savedErr >= 0)
        dup2(outPipe[1], 2); // the app's stderr shows in its terminal too
    close(inPipe[0]);
    close(outPipe[1]);

    int pid = spawn(path, argv, (char* const*)0);

    if (savedIn >= 0) { dup2(savedIn, 0); close(savedIn); }
    if (savedOut >= 0) { dup2(savedOut, 1); close(savedOut); }
    if (savedErr >= 0) { dup2(savedErr, 2); close(savedErr); }

    if (pid < 0)
    {
        close(inPipe[1]);
        close(outPipe[0]);
        return -1;
    }
    *inFd = inPipe[1];
    *outFd = outPipe[0];
    return pid;
}

int g_ShellIn = -1, g_ShellOut = -1, g_ShellPid = -1, g_ShellDead = 0;
int g_MicoIn = -1, g_MicoOut = -1, g_MicoPid = -1, g_MicoDead = 1;

int session_start_shell(void)
{
    char* argv[2];
    argv[0] = "shell";
    argv[1] = 0;
    int pid = start_session("/bin/shell.elf", argv, &g_ShellIn, &g_ShellOut, "shell");
    if (pid < 0)
        return -1;
    g_ShellPid = pid;
    g_ShellDead = 0;
    return 0;
}

void session_stop_shell(void)
{
    if (g_ShellPid > 0 && !g_ShellDead)
    {
        kill(g_ShellPid, SIGTERM);
        int st = 0;
        waitpid(g_ShellPid, &st, 0);
        g_ShellDead = 1;
    }
    if (g_ShellIn >= 0) { close(g_ShellIn); g_ShellIn = -1; }
    if (g_ShellOut >= 0) { close(g_ShellOut); g_ShellOut = -1; }
}

void session_shell_write(const char* cmd)
{
    if (g_ShellIn < 0 || g_ShellDead)
        return;
    char line[192];
    snprintf(line, sizeof(line), "%s\n", cmd);
    int len = (int)strlen(line);
    int done = 0;
    while (done < len)
    {
        int w = write_raw(g_ShellIn, line + done, (size_t)(len - done));
        if (w > 0)
            done += w;
        else if (w == -11)
            yield();
        else
            break;
    }
}

// Spawn the editor (optionally on `file`) if it is not running.
void session_mico_launch(const char* file)
{
    if (!g_MicoDead && g_MicoPid > 0)
        return;

    char* argv[3];
    argv[0] = "mico";
    argv[1] = (char*)file; // NULL means "no file"
    argv[2] = 0;

    int pid = start_session("/bin/mico.elf", argv, &g_MicoIn, &g_MicoOut, "mico");
    if (pid < 0)
        return;
    g_MicoPid = pid;
    g_MicoDead = 0;
    term_clear(&g_MicoTerm);
}

void session_mico_terminate(void)
{
    if (g_MicoPid > 0)
    {
        kill(g_MicoPid, SIGTERM);
        int st = 0;
        waitpid(g_MicoPid, &st, 0); // reap so the child does not zombie
    }
    if (g_MicoIn >= 0) { close(g_MicoIn); g_MicoIn = -1; }
    if (g_MicoOut >= 0) { close(g_MicoOut); g_MicoOut = -1; }
    g_MicoPid = -1;
    g_MicoDead = 1;
    term_clear(&g_MicoTerm);
}

// Called when the Mico child's output hits EOF.
void session_mico_end(void)
{
    if (g_MicoOut >= 0) { close(g_MicoOut); g_MicoOut = -1; }
    if (g_MicoIn >= 0) { close(g_MicoIn); g_MicoIn = -1; }
    g_MicoPid = -1;
    g_MicoDead = 1;
    win_close(APP_MICO);
}
