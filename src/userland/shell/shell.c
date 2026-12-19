#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <termios.h>
#include <signal.h>

#define MAX_INPUT_LEN 128
#define MAX_ARGS      15
#define MAX_TOKENS    24
#define MAX_STAGES    8
#define MAX_PIPES     4
#define HIST_MAX      16

// Sentinel key codes from the PS/2 driver for extended keys.
#define KEY_UP     0x81
#define KEY_DOWN   0x82
#define KEY_RIGHT  0x83
#define KEY_LEFT   0x84
#define KEY_HOME   0x85
#define KEY_END    0x86
#define KEY_PGUP   0x87
#define KEY_PGDN   0x88
#define KEY_DELETE 0x89
#define KEY_WHEEL_UP   0x8A
#define KEY_WHEEL_DOWN 0x8B
#define KEY_ESC    0x1B

static void cmd_help(int argc, char** argv);
static void cmd_clear(int argc, char** argv);
static void cmd_echo(int argc, char** argv);
static void cmd_exit(int argc, char** argv);
static void cmd_shutdown(int argc, char** argv);
static void cmd_reboot(int argc, char** argv);
static void cmd_ticks(int argc, char** argv);
static void cmd_pid(int argc, char** argv);
static void cmd_uname(int argc, char** argv);
static void cmd_run(int argc, char** argv);
static void cmd_ls(int argc, char** argv);
static void cmd_cat(int argc, char** argv);
static void cmd_mem(int argc, char** argv);
static void cmd_sleep(int argc, char** argv);
static void cmd_cd(int argc, char** argv);
static void cmd_pwd(int argc, char** argv);
static void cmd_touch(int argc, char** argv);
static void cmd_rm(int argc, char** argv);
static void cmd_mkdir(int argc, char** argv);
static void cmd_rmdir(int argc, char** argv);
static void cmd_mv(int argc, char** argv);
static void cmd_stat(int argc, char** argv);
static void cmd_ps(int argc, char** argv);
static void cmd_kill(int argc, char** argv);
static void cmd_jobs(int argc, char** argv);
static void cmd_fg(int argc, char** argv);
static void cmd_wait(int argc, char** argv);
static void cmd_env(int argc, char** argv);
static void cmd_export(int argc, char** argv);
static void cmd_unset(int argc, char** argv);
static void cmd_sh(int argc, char** argv);
static void shell_set_termios_flags(uint32_t flags);
static int run_line(const char* line);

typedef void (*BuiltinFunc)(int argc, char** argv);

typedef struct {
    const char* name;
    BuiltinFunc func;
    const char* desc;
} Command;

static const Command g_Commands[] = {
    {"help",   cmd_help,   "Show this help message"},
    {"clear",  cmd_clear,  "Clear the screen"},
    {"echo",   cmd_echo,   "Print arguments to stdout (echo [-n] ...)"},
    {"ls",     cmd_ls,     "List directory (default: .); shows file size for files, dir indicator for dirs"},
    {"cat",    cmd_cat,    "Print a file to the screen"},
    {"run",    cmd_run,    "Run an ELF program (e.g. run /bin/hello.elf)"},
    {"mem",    cmd_mem,    "Show physical memory usage"},
    {"ps",     cmd_ps,     "List processes"},
    {"kill",   cmd_kill,   "Send signal: kill [-SIG] <pid>|%job"},
    {"jobs",   cmd_jobs,   "List background jobs"},
    {"fg",     cmd_fg,     "Bring background job to foreground (fg [%job])"},
    {"wait",   cmd_wait,   "Wait for background jobs (wait [%job])"},
    {"ticks",  cmd_ticks,  "Show current tick count"},
    {"sleep",  cmd_sleep,  "Sleep for N ticks (100 ticks = ~1s)"},
    {"pid",    cmd_pid,    "Show current process id"},
    {"uname",  cmd_uname,  "Show system name"},
    {"cd",     cmd_cd,     "Change directory (cd <dir>)"},
    {"pwd",    cmd_pwd,    "Print working directory"},
    {"touch",  cmd_touch,  "Create empty file"},
    {"rm",     cmd_rm,     "Delete a file"},
    {"mkdir",  cmd_mkdir,  "Create a directory"},
    {"rmdir",  cmd_rmdir,  "Remove an empty directory"},
    {"mv",     cmd_mv,     "Rename/move a file"},
    {"stat",   cmd_stat,   "Show file metadata"},
    {"env",    cmd_env,    "Print environment variables"},
    {"export", cmd_export, "Set/export a variable (export K=V)"},
    {"unset",  cmd_unset,  "Remove a variable"},
    {"sh",     cmd_sh,     "Run a shell script file"},
    {"exit",   cmd_exit,   "Exit the shell (exit [code])"},
    {"shutdown", cmd_shutdown, "Power off the machine (ACPI S5)"},
    {"reboot", cmd_reboot, "Restart the machine"},
};

static const int g_CommandCount = sizeof(g_Commands) / sizeof(g_Commands[0]);

static int g_LastStatus = 0;
static int g_ExitRequested = 0;  // set by `exit`; consumed by the main loop
static int g_ExitCode = 0;
static char g_PrevDir[128] = "/";

// --- environment ---

#define ENV_MAX 16
typedef struct { char name[32]; char value[96]; } EnvEntry;
static EnvEntry g_Env[ENV_MAX];
static int g_EnvCount = 0;

static const char* env_get(const char* name)
{
    for (int i = 0; i < g_EnvCount; i++)
        if (strcmp(g_Env[i].name, name) == 0)
            return g_Env[i].value;
    return (const char*)0;
}

static void env_set(const char* name, const char* value)
{
    for (int i = 0; i < g_EnvCount; i++)
    {
        if (strcmp(g_Env[i].name, name) == 0)
        {
            strncpy(g_Env[i].value, value ? value : "", sizeof(g_Env[i].value) - 1);
            g_Env[i].value[sizeof(g_Env[i].value) - 1] = '\0';
            return;
        }
    }
    if (g_EnvCount < ENV_MAX)
    {
        strncpy(g_Env[g_EnvCount].name, name, sizeof(g_Env[g_EnvCount].name) - 1);
        g_Env[g_EnvCount].name[sizeof(g_Env[g_EnvCount].name) - 1] = '\0';
        strncpy(g_Env[g_EnvCount].value, value ? value : "", sizeof(g_Env[g_EnvCount].value) - 1);
        g_Env[g_EnvCount].value[sizeof(g_Env[g_EnvCount].value) - 1] = '\0';
        g_EnvCount++;
    }
}

static void env_unset(const char* name)
{
    for (int i = 0; i < g_EnvCount; i++)
    {
        if (strcmp(g_Env[i].name, name) == 0)
        {
            for (int j = i; j + 1 < g_EnvCount; j++)
                g_Env[j] = g_Env[j + 1];
            g_EnvCount--;
            return;
        }
    }
}

static void env_init(char** envp)
{
    env_set("PATH", "/bin");
    env_set("HOME", "/");
    if (envp)
    {
        for (int i = 0; envp[i] && i < ENV_MAX; i++)
        {
            char name[32];
            int n = 0;
            const char* v = envp[i];
            while (v[n] && v[n] != '=' && n < (int)sizeof(name) - 1)
            {
                name[n] = v[n];
                n++;
            }
            name[n] = '\0';
            if (v[n] == '=')
                env_set(name, v + n + 1);
        }
    }
    char cwd[128];
    if (getcwd(cwd, sizeof(cwd)) >= 0)
        env_set("PWD", cwd);
}

// --- background job table ---

typedef struct {
    int pids[MAX_STAGES];
    int npids;
    int done;
    int status;
    int id;             // stable job id; does not shift when other jobs are reaped
} BgJob;

static BgJob g_Jobs[8];
static int g_JobCount = 0;
static int g_NextJobId = 1;

static void jobs_remove(int idx) {
    for (int i = idx; i + 1 < g_JobCount; i++)
        g_Jobs[i] = g_Jobs[i + 1];
    if (g_JobCount > 0) g_JobCount--;
}

static int jobs_find(const char* spec) {
    if (spec[0] == '%') {
        int n = atoi(spec + 1);
        // Match by stable job id, not array index (which shifts on removal).
        for (int i = 0; i < g_JobCount; i++)
            if (g_Jobs[i].id == n) return i;
        return -1;
    }
    int pid = atoi(spec);
    for (int i = 0; i < g_JobCount; i++)
        for (int j = 0; j < g_Jobs[i].npids; j++)
            if (g_Jobs[i].pids[j] == pid) return i;
    return -1;
}

static void cmd_jobs(int argc, char** argv) {
    (void)argc; (void)argv;
    if (g_JobCount == 0) {
        puts("(no jobs)");
        return;
    }
    for (int i = 0; i < g_JobCount; i++) {
        printf("[%d] %s pid=%d", g_Jobs[i].id, g_Jobs[i].done ? "Done" : "Running",
               g_Jobs[i].npids > 0 ? g_Jobs[i].pids[0] : -1);
        if (g_Jobs[i].done)
            printf(" status=%d", g_Jobs[i].status);
        putchar('\n');
    }
}

static int jobs_wait_one(int idx) {
    BgJob* job = &g_Jobs[idx];
    int status = job->status;
    for (int i = 0; i < job->npids; i++) {
        int st = 0;
        int w = waitpid(job->pids[i], &st, 0);
        if (w == job->pids[i]) status = st;
    }
    job->done = 1;
    job->status = status;
    return status;
}

static void cmd_fg(int argc, char** argv) {
    int idx = -1;
    if (argc >= 2) idx = jobs_find(argv[1]);
    else {
        // Pick the most recent running job; never fall back to a done job.
        for (int i = g_JobCount - 1; i >= 0; i--) {
            if (!g_Jobs[i].done) { idx = i; break; }
        }
    }
    if (idx < 0) { puts("fg: no such job"); return; }
    int pid0 = g_Jobs[idx].npids > 0 ? g_Jobs[idx].pids[0] : -1;
    printf("[%d] fg pid %d\n", g_Jobs[idx].id, pid0);
    // Send SIGCONT to resume a stopped job, then wait for it to exit.
    kill(pid0, SIGCONT);
    int status = jobs_wait_one(idx);
    jobs_remove(idx);
    g_LastStatus = status;
}

static void cmd_wait(int argc, char** argv) {
    if (argc >= 2) {
        int idx = jobs_find(argv[1]);
        if (idx < 0) { puts("wait: no such job"); return; }
        int status = jobs_wait_one(idx);
        jobs_remove(idx);
        g_LastStatus = status;
        return;
    }
    int status = 0;
    while (g_JobCount > 0) {
        status = jobs_wait_one(0);
        jobs_remove(0);
    }
    g_LastStatus = status;
}

static int shell_parse_signal(const char* s) {
    if (strcmp(s, "HUP") == 0) return SIGHUP;
    if (strcmp(s, "INT") == 0) return SIGINT;
    if (strcmp(s, "QUIT") == 0) return SIGQUIT;
    if (strcmp(s, "ILL") == 0) return SIGILL;
    if (strcmp(s, "ABRT") == 0) return SIGABRT;
    if (strcmp(s, "FPE") == 0) return SIGFPE;
    if (strcmp(s, "KILL") == 0) return SIGKILL;
    if (strcmp(s, "SEGV") == 0) return SIGSEGV;
    if (strcmp(s, "PIPE") == 0) return SIGPIPE;
    if (strcmp(s, "ALRM") == 0) return SIGALRM;
    if (strcmp(s, "TERM") == 0) return SIGTERM;
    if (strcmp(s, "USR1") == 0) return SIGUSR1;
    if (strcmp(s, "USR2") == 0) return SIGUSR2;
    if (strcmp(s, "CHLD") == 0) return SIGCHLD;
    if (strcmp(s, "CONT") == 0) return SIGCONT;
    if (strcmp(s, "STOP") == 0) return SIGSTOP;
    if (s[0] >= '0' && s[0] <= '9') {
        int v = atoi(s);
        if (v >= 0 && v <= 31) return v;
    }
    return -1;
}

static void cmd_kill(int argc, char** argv) {
    int sig = SIGTERM;
    int argi = 1;
    if (argc < 2) { puts("Usage: kill [-SIG] <pid>|%job"); return; }
    if (argv[1][0] == '-' && argv[1][1] != '\0') {
        sig = shell_parse_signal(argv[1] + 1);
        if (sig < 0) { printf("kill: unknown signal '%s'\n", argv[1] + 1); return; }
        argi = 2;
    }
    if (argi >= argc) { puts("Usage: kill [-SIG] <pid>|%job"); return; }

    int pid;
    if (argv[argi][0] == '%') {
        int idx = jobs_find(argv[argi]);
        if (idx < 0 || g_Jobs[idx].npids == 0) {
            printf("kill: no such job '%s'\n", argv[argi]);
            return;
        }
        pid = g_Jobs[idx].pids[0];
    } else {
        pid = atoi(argv[argi]);
        if (pid <= 0) { printf("kill: invalid pid '%s'\n", argv[argi]); return; }
    }
    if (kill(pid, sig) == 0) printf("Sent signal %d to pid %d\n", sig, pid);
    else printf("kill: failed for %d\n", pid);
}

// --- builtins ---

static void cmd_help(int argc, char** argv) {
    (void)argc; (void)argv;
    puts("Available commands:");
    for (int i = 0; i < g_CommandCount; i++) {
        printf("  %s - %s\n", g_Commands[i].name, g_Commands[i].desc);
    }
    puts("External programs in /bin (e.g. mico, hello) run by name or path.");
    puts("Operators: |  >  >>  <  ;  &&  ||  &   Quotes: 'single' \"double\"");
}

static void cmd_clear(int argc, char** argv) {
    (void)argc; (void)argv;
    printf("\x1b[2J\x1b[H");
}

static void cmd_echo(int argc, char** argv) {
    int start = 1;
    int newline = 1;
    if (argc > 1 && strcmp(argv[1], "-n") == 0) { start = 2; newline = 0; }
    for (int i = start; i < argc; i++) {
        if (i > start) putchar(' ');
        printf("%s", argv[i]);
    }
    if (newline) putchar('\n');
}

static void cmd_ticks(int argc, char** argv) {
    (void)argc; (void)argv;
    printf("ticks=%u\n", get_ticks());
}

static void cmd_pid(int argc, char** argv) {
    (void)argc; (void)argv;
    printf("pid=%d\n", getpid());
}

static void cmd_uname(int argc, char** argv) {
    (void)argc; (void)argv;
    puts("RazOS i686");
}

static void cmd_mem(int argc, char** argv) {
    (void)argc; (void)argv;
    unsigned int total = 0, free = 0;
    if (meminfo(&total, &free) == 0) {
        unsigned int used = total - free;
        printf("Memory: %u frames total, %u used, %u free (%u KiB free)\n",
               total, used, free, (free * 4));
    } else {
        puts("meminfo: unavailable");
    }
}

static void cmd_sleep(int argc, char** argv) {
    if (argc < 2) { puts("Usage: sleep <ticks>"); return; }
    unsigned int n = 0;
    const char* s = argv[1];
    while (*s >= '0' && *s <= '9') { n = n * 10 + (unsigned int)(*s - '0'); s++; }
    if (*s != '\0') { puts("sleep: invalid number"); return; }
    sleep_ticks(n);
}

static void cmd_ls(int argc, char** argv) {
    const char* path = (argc >= 2) ? argv[1] : ".";
    SyscallStat st;
    if (stat(path, &st) == 0 && !st.isDir) {
        // Simple file: show size and name
        printf("  %u %s\n", st.size, path);
        return;
    }
    // Path is a directory or stat failed: list entries
    SyscallDirent ent;
    unsigned int index = 0;
    int found = 0;
    while (1) {
        int r = readdir(path, index, &ent);
        if (r == 0) break;
        if (r < 0) {
            printf("ls: cannot read '%s'\n", path);
            return;
        }
        // Show entry name with type indicator
        if (ent.isDir)
            printf("  <DIR>  %s\n", ent.name);
        else
            printf("  %5u %s\n", ent.size, ent.name);
        found++;
        index++;
        if (index > 256) break;
    }
    if (!found)
        printf("(empty) %s\n", path);
}

static void cmd_cat(int argc, char** argv) {
    if (argc < 2) {
        char buf[128];
        int n;
        while ((n = read(FD_STDIN, buf, sizeof(buf))) > 0) {
            for (int i = 0; i < n; i++) putchar(buf[i]);
        }
        return;
    }
    for (int a = 1; a < argc; a++) {
        int fd = open(argv[a]);
        if (fd < 0) {
            printf("cat: cannot open '%s'\n", argv[a]);
            continue;
        }
        char buf[128];
        int n;
        while ((n = read(fd, buf, sizeof(buf))) > 0) {
            for (int i = 0; i < n; i++) putchar(buf[i]);
        }
        close(fd);
    }
}

static void cmd_cd(int argc, char** argv) {
    const char* path = (argc >= 2) ? argv[1] : "/";
    if (strcmp(path, "-") == 0) {
        path = g_PrevDir;
    }
    char before[128];
    before[0] = '\0';
    getcwd(before, sizeof(before));
    if (chdir(path) != 0) {
        printf("cd: cannot cd to '%s'\n", path);
        return;
    }
    if (before[0] != '\0')
        strncpy(g_PrevDir, before, sizeof(g_PrevDir) - 1);
    char now[128];
    if (getcwd(now, sizeof(now)) >= 0)
        env_set("PWD", now);
}

static void cmd_pwd(int argc, char** argv) {
    (void)argc; (void)argv;
    char buf[128];
    if (getcwd(buf, sizeof(buf)) >= 0)
        printf("%s\n", buf);
    else
        puts("pwd: unavailable");
}

static void cmd_touch(int argc, char** argv) {
    if (argc < 2) { puts("Usage: touch <file>"); return; }
    int fd = open_flags(argv[1], O_WRONLY | O_CREAT);
    if (fd < 0) {
        printf("touch: cannot create '%s'\n", argv[1]);
        return;
    }
    close(fd);
}

static void cmd_rm(int argc, char** argv) {
    if (argc < 2) { puts("Usage: rm <file>"); return; }
    if (unlink(argv[1]) != 0)
        printf("rm: cannot remove '%s'\n", argv[1]);
}

static void cmd_mkdir(int argc, char** argv) {
    if (argc < 2) { puts("Usage: mkdir <dir>"); return; }
    if (mkdir(argv[1], 0755) != 0)
        printf("mkdir: cannot create '%s'\n", argv[1]);
}

static void cmd_rmdir(int argc, char** argv) {
    if (argc < 2) { puts("Usage: rmdir <dir>"); return; }
    if (rmdir(argv[1]) != 0)
        printf("rmdir: cannot remove '%s'\n", argv[1]);
}

static void cmd_mv(int argc, char** argv) {
    if (argc < 3) { puts("Usage: mv <old> <new>"); return; }
    if (rename(argv[1], argv[2]) != 0)
        printf("mv: cannot rename '%s' to '%s'\n", argv[1], argv[2]);
}

static void cmd_stat(int argc, char** argv) {
    if (argc < 2) { puts("Usage: stat <path>"); return; }
    SyscallStat st;
    if (stat(argv[1], &st) != 0) {
        printf("stat: cannot stat '%s'\n", argv[1]);
        return;
    }
    printf("%s: %s size=%u mode=%x mtime=%u\n", argv[1],
           st.isDir ? "directory" : "file", st.size, st.mode, st.mtime);
}

static void cmd_run(int argc, char** argv) {
    if (argc < 2) {
        puts("Usage: run <path>");
        return;
    }
    const char* path = argv[1];
    char full[256];
    if (path[0] != '/') {
        int n = 0;
        const char* prefix = "/bin/";
        while (prefix[n] && n < (int)sizeof(full)-1) { full[n] = prefix[n]; n++; }
        int i = 0;
        while (path[i] && n < (int)sizeof(full)-1) { full[n++] = path[i++]; }
        full[n] = 0;
        path = full;
    }

    int pid = spawn(path, (char* const*)argv + 1, (char* const*)0);
    if (pid < 0) {
        printf("Failed to start: %s\n", path);
        return;
    }
    printf("[shell] started pid %d\n", pid);
    int status = 0;
    int r = waitpid(pid, &status, 0);
    if (r == pid)
        printf("[shell] pid %d exited with status %d\n", pid, status);
    else
        printf("[shell] waitpid failed (%d)\n", r);
}

static const char* state_name(unsigned int st) {
    switch (st) {
        case 0: return "READY";
        case 1: return "RUN";
        case 2: return "BLOCKED";
        case 3: return "EXITED";
        case 4: return "ZOMBIE";
        default: return "?";
    }
}

static void cmd_ps(int argc, char** argv) {
    (void)argc; (void)argv;
    SyscallProcInfo procs[16];
    int n = ps(procs, 16);
    if (n < 0) { puts("ps: failed"); return; }
    printf(" PID PPID STATE    USER NAME\n");
    for (int i = 0; i < n; i++) {
        printf(" %3d %4d %-7s %4u %s\n", procs[i].pid, procs[i].ppid,
               state_name(procs[i].state), procs[i].isUser, procs[i].name);
    }
}

static void cmd_env(int argc, char** argv) {
    (void)argc; (void)argv;
    for (int i = 0; i < g_EnvCount; i++)
        printf("%s=%s\n", g_Env[i].name, g_Env[i].value);
}

static void cmd_export(int argc, char** argv) {
    if (argc < 2) { cmd_env(0, argv); return; }
    for (int a = 1; a < argc; a++) {
        char* eq = strchr(argv[a], '=');
        if (eq) {
            *eq = '\0';
            env_set(argv[a], eq + 1);
            *eq = '=';
        } else {
            env_set(argv[a], "");
        }
    }
}

static void cmd_unset(int argc, char** argv) {
    if (argc < 2) { puts("Usage: unset <name>"); return; }
    env_unset(argv[1]);
}

static void cmd_sh(int argc, char** argv) {
    if (argc < 2) { puts("Usage: sh <script>"); return; }
    FILE* f = fopen(argv[1], "r");
    if (!f) {
        printf("sh: cannot open '%s'\n", argv[1]);
        return;
    }
    char line[256];
    int last = 0;
    while (fgets(line, sizeof(line), f)) {
        int len = (int)strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) line[--len] = '\0';
        if (len == 0) continue;
        last = run_line(line);
        if (g_ExitRequested) break;
    }
    fclose(f);
    g_LastStatus = last;
}

static void cmd_exit(int argc, char** argv) {
    int code = g_LastStatus;
    if (argc >= 2) code = atoi(argv[1]);
    // Defer termination to the main loop so `exit` in an `&&`/`||` list only
    // stops the remaining pipelines instead of killing the shell mid-line.
    g_ExitCode = code;
    g_ExitRequested = 1;
}

static void cmd_shutdown(int argc, char** argv) {
    (void)argc; (void)argv;
    puts("Shutting down...");
    shutdown(); // ACPI S5; returns only if the request failed
    puts("shutdown: power-off not supported by this machine");
}

static void cmd_reboot(int argc, char** argv) {
    (void)argc; (void)argv;
    puts("Rebooting...");
    reboot(); // returns only if the reset could not be triggered
    puts("reboot: reset not supported by this machine");
}

// --- tokenizer ---

typedef struct {
    char text[128];
    int isOp;
    int quoted;  // 0=none, 1=single (no expansion), 2=double
} Token;

static int is_op_char(char c) {
    return c == ';' || c == '|' || c == '&' || c == '>' || c == '<';
}

static int tokenize(const char* line, Token* toks, int maxToks) {
    int n = 0;
    int i = 0;
    while (line[i] && n < maxToks) {
        while (line[i] == ' ' || line[i] == '\t') i++;
        if (line[i] == '#') break;
        if (line[i] == '\0') break;

        if ((line[i] == '&' && line[i+1] == '&') ||
            (line[i] == '|' && line[i+1] == '|') ||
            (line[i] == '>' && line[i+1] == '>')) {
            toks[n].text[0] = line[i];
            toks[n].text[1] = line[i+1];
            toks[n].text[2] = '\0';
            toks[n].isOp = 1;
            toks[n].quoted = 0;
            n++;
            i += 2;
            continue;
        }
        if (is_op_char(line[i])) {
            toks[n].text[0] = line[i];
            toks[n].text[1] = '\0';
            toks[n].isOp = 1;
            toks[n].quoted = 0;
            n++;
            i++;
            continue;
        }

        int len = 0;
        int quoted = 0;
        while (line[i] && line[i] != ' ' && line[i] != '\t' && !is_op_char(line[i])) {
            char c = line[i];
            if (c == '\\' && line[i+1]) {
                if (len < 127) toks[n].text[len++] = line[i+1];
                i += 2;
                continue;
            }
            if (c == '\'') {
                quoted = 1;
                i++;
                while (line[i] && line[i] != '\'') {
                    if (len < 127) toks[n].text[len++] = line[i++];
                }
                if (line[i] == '\'') i++;
                continue;
            }
            if (c == '"') {
                quoted = 2;
                i++;
                while (line[i] && line[i] != '"') {
                    if (len < 127) toks[n].text[len++] = line[i++];
                }
                if (line[i] == '"') i++;
                continue;
            }
            if (len < 127) toks[n].text[len++] = c;
            i++;
        }
        toks[n].text[len] = '\0';
        toks[n].isOp = 0;
        toks[n].quoted = quoted;
        n++;
    }
    return n;
}

static void expand_token(Token* tok) {
    if (tok->isOp || tok->quoted == 1)
        return;
    char out[160];
    int o = 0;
    const char* s = tok->text;
    for (int i = 0; s[i]; ) {
        if (s[i] == '$') {
            if (s[i+1] == '?') {
                char num[16];
                int v = g_LastStatus;
                int t = 0;
                if (v == 0) num[t++] = '0';
                char rev[16]; int r = 0;
                while (v > 0) { rev[r++] = (char)('0' + v % 10); v /= 10; }
                while (r > 0) num[t++] = rev[--r];
                num[t] = '\0';
                for (int k = 0; num[k] && o < 159; k++) out[o++] = num[k];
                i += 2;
                continue;
            }
            int braced = (s[i+1] == '{');
            int start = i + (braced ? 2 : 1);
            int j = start;
            while (s[j] && ((s[j] >= 'a' && s[j] <= 'z') || (s[j] >= 'A' && s[j] <= 'Z') ||
                            (s[j] >= '0' && s[j] <= '9') || s[j] == '_')) j++;
            if (j == start) { if (o < 159) out[o++] = '$'; i++; continue; }
            char name[40];
            int nl = j - start;
            if (nl > 39) nl = 39;
            memcpy(name, s + start, (size_t)nl);
            name[nl] = '\0';
            const char* val = env_get(name);
            if (val) {
                for (int k = 0; val[k] && o < 159; k++) out[o++] = val[k];
            }
            i = braced && s[j] == '}' ? j + 1 : j;
            continue;
        }
        if (o < 159) out[o++] = s[i];
        i++;
    }
    out[o] = '\0';
    strncpy(tok->text, out, sizeof(tok->text) - 1);
    tok->text[sizeof(tok->text) - 1] = '\0';
}

// --- execution structures ---

typedef struct {
    char* argv[MAX_ARGS + 1];
    int argc;
    const char* inPath;
    const char* outPath;
    int append;
} Stage;

typedef struct {
    Stage stages[MAX_STAGES];
    int stageCount;
    int background;
    int connector; // 0=always/;, 1=&&, 2=||
} Pipeline;

static const Command* find_builtin(const char* name) {
    for (int i = 0; i < g_CommandCount; i++)
        if (strcmp(g_Commands[i].name, name) == 0)
            return &g_Commands[i];
    return (const Command*)0;
}

static int spawn_external(char** argv) {
    const char* name = argv[0];
    int containsSlash = 0;
    for (int i = 0; name[i]; i++)
        if (name[i] == '/') containsSlash = 1;

    if (containsSlash) {
        return spawn(name, argv, (char* const*)0);
    }

    const char* pathEnv = env_get("PATH");
    if (!pathEnv || pathEnv[0] == '\0')
        pathEnv = "/bin";

    const char* p = pathEnv;
    while (1) {
        const char* colon = strchr(p, ':');
        int dirLen = colon ? (int)(colon - p) : (int)strlen(p);
        const char* suffixes[2] = { ".elf", "" };
        for (int s = 0; s < 2; s++) {
            char cand[128];
            int o = 0;
            if (dirLen == 0) {
                // Empty PATH component (leading, middle or trailing ':')
                // means the current directory: use the bare name.
                int i = 0;
                while (name[i] && o < 127) cand[o++] = name[i++];
            } else {
                for (int k = 0; k < dirLen && o < 127; k++) cand[o++] = p[k];
                if (o < 127 && cand[o-1] != '/') cand[o++] = '/';
                for (int k = 0; name[k] && o < 127; k++) cand[o++] = name[k];
            }
            for (int k = 0; suffixes[s][k] && o < 127; k++) cand[o++] = suffixes[s][k];
            cand[o] = '\0';
            int pid = spawn(cand, argv, (char* const*)0);
            if (pid >= 0)
                return pid;
        }
        if (!colon)
            break;
        p = colon + 1;
    }
    return -1;
}

static int run_stage(Stage* st, int pipeIn, int pipeOut, int stageTotal,
                     int* pidOut, int* ranBuiltin) {
    *pidOut = -1;
    *ranBuiltin = 0;
    if (st->argc == 0) {
        if (st->outPath) {
            int fd = open_flags(st->outPath, O_WRONLY | O_CREAT | (st->append ? O_APPEND : O_TRUNC));
            if (fd >= 0) close(fd);
            return fd >= 0 ? 0 : -1;
        }
        return 0;
    }

    {
        char* eq = strchr(st->argv[0], '=');
        if (eq && eq != st->argv[0] && st->argc == 1 && !find_builtin(st->argv[0])) {
            *eq = '\0';
            env_set(st->argv[0], eq + 1);
            *eq = '=';
            return 0;
        }
    }

    int savedIn = -1, savedOut = -1;
    int ok = 0;

    if (pipeIn >= 0) { savedIn = dup(0); if (savedIn >= 0) dup2(pipeIn, 0); }
    if (st->inPath) {
        int fd = open(st->inPath);
        if (fd < 0) {
            printf("%s: cannot open for reading\n", st->inPath);
            ok = -1;
        } else {
            if (savedIn < 0) savedIn = dup(0);
            dup2(fd, 0);
            close(fd);
        }
    }
    if (ok == 0) {
        if (pipeOut >= 0) { savedOut = dup(1); if (savedOut >= 0) dup2(pipeOut, 1); }
        if (st->outPath) {
            int fd = open_flags(st->outPath, O_WRONLY | O_CREAT | (st->append ? O_APPEND : O_TRUNC));
            if (fd < 0) {
                printf("%s: cannot open for writing\n", st->outPath);
                ok = -1;
            } else {
                if (savedOut < 0) savedOut = dup(1);
                dup2(fd, 1);
                close(fd);
            }
        }
    }

    if (ok == 0) {
        const Command* bc = find_builtin(st->argv[0]);
        if (bc) {
            if (bc->func == cmd_exit && stageTotal > 1) {
                puts("exit: not allowed in a pipeline");
                ok = -1;
            } else {
                bc->func(st->argc, st->argv);
                *ranBuiltin = 1;
            }
        } else {
            int pid = spawn_external(st->argv);
            if (pid < 0) {
                printf("%s: command not found\n", st->argv[0]);
                ok = -1;
            } else {
                *pidOut = pid;
            }
        }
    }

    if (savedIn >= 0) { dup2(savedIn, 0); close(savedIn); }
    if (savedOut >= 0) { dup2(savedOut, 1); close(savedOut); }
    return ok;
}

static int run_pipeline(Pipeline* pl) {
    int pids[MAX_STAGES];
    int npids = 0;
    int prevRead = -1;
    int status = g_LastStatus;

    int hasExternal = 0;
    for (int i = 0; i < pl->stageCount; i++) {
        if (pl->stages[i].argc > 0 && !find_builtin(pl->stages[i].argv[0]))
            hasExternal = 1;
    }
    if (hasExternal)
        shell_set_termios_flags(TISIG);

    for (int i = 0; i < pl->stageCount; i++) {
        int pipeFds[2] = {-1, -1};
        int isLast = (i == pl->stageCount - 1);
        if (!isLast) {
            if (pipe(pipeFds) != 0) {
                puts("shell: pipe failed");
                if (prevRead >= 0) close(prevRead);
                break;
            }
        }
        int pid = -1, ranBuiltin = 0;
        int r = run_stage(&pl->stages[i], prevRead, isLast ? -1 : pipeFds[1],
                          pl->stageCount, &pid, &ranBuiltin);
        if (prevRead >= 0) { close(prevRead); prevRead = -1; }
        if (!isLast) {
            close(pipeFds[1]);
            prevRead = pipeFds[0];
        }
        if (pid > 0) pids[npids++] = pid;
        if (r != 0) status = 1;
        else if (ranBuiltin) status = 0;
    }
    if (prevRead >= 0) close(prevRead);

    if (pl->background) {
        if (npids > 0) {
            if (g_JobCount < 8) {
                BgJob* job = &g_Jobs[g_JobCount++];
                memset(job, 0, sizeof(*job));
                job->id = g_NextJobId++;
                job->npids = npids;
                for (int i = 0; i < npids; i++)
                    job->pids[i] = pids[i];
                printf("[%d] %d\n", job->id, pids[0]);
            } else {
                printf("[shell] background pid %d\n", pids[0]);
            }
        }
        shell_set_termios_flags(0);
        return 0;
    }

    for (int i = 0; i < npids; i++) {
        int st = 0;
        int w = waitpid(pids[i], &st, 0);
        if (w == pids[i]) status = st;
    }
    shell_set_termios_flags(0);
    return status;
}

static int run_line(const char* line) {
    Token toks[MAX_TOKENS];
    int ntok = tokenize(line, toks, MAX_TOKENS);
    if (ntok == 0)
        return g_LastStatus;
    for (int i = 0; i < ntok; i++)
        expand_token(&toks[i]);

    Pipeline pipes[MAX_PIPES];
    int npipes = 0;
    int overflow = 0; // pipeline/stage capacity exhausted: refuse to run
    int syntax_error = 0;
    Pipeline* cur = &pipes[0];
    memset(cur, 0, sizeof(*cur));
    cur->connector = 0;
    cur->stageCount = 1;
    Stage* st = &cur->stages[0];

    for (int i = 0; i < ntok; i++) {
        Token* t = &toks[i];
        if (t->isOp && strcmp(t->text, ";") == 0) {
            st->argv[st->argc] = 0;
            if (npipes < MAX_PIPES - 1) { npipes++; cur = &pipes[npipes]; memset(cur, 0, sizeof(*cur)); cur->stageCount = 1; cur->connector = 0; st = &cur->stages[0]; }
            else overflow = 1;
            continue;
        }
        if (t->isOp && strcmp(t->text, "&&") == 0) {
            st->argv[st->argc] = 0;
            if (npipes < MAX_PIPES - 1) { npipes++; cur = &pipes[npipes]; memset(cur, 0, sizeof(*cur)); cur->stageCount = 1; cur->connector = 1; st = &cur->stages[0]; }
            else overflow = 1;
            continue;
        }
        if (t->isOp && strcmp(t->text, "||") == 0) {
            st->argv[st->argc] = 0;
            if (npipes < MAX_PIPES - 1) { npipes++; cur = &pipes[npipes]; memset(cur, 0, sizeof(*cur)); cur->stageCount = 1; cur->connector = 2; st = &cur->stages[0]; }
            else overflow = 1;
            continue;
        }
        if (t->isOp && strcmp(t->text, "&") == 0) {
            cur->background = 1;
            st->argv[st->argc] = 0;
            if (npipes < MAX_PIPES - 1) { npipes++; cur = &pipes[npipes]; memset(cur, 0, sizeof(*cur)); cur->stageCount = 1; cur->connector = 0; st = &cur->stages[0]; }
            else overflow = 1;
            continue;
        }
        if (t->isOp && strcmp(t->text, "|") == 0) {
            st->argv[st->argc] = 0;
            if (cur->stageCount < MAX_STAGES) { cur->stageCount++; st = &cur->stages[cur->stageCount - 1]; }
            else overflow = 1;
            continue;
        }
        if (t->isOp && (strcmp(t->text, ">") == 0 || strcmp(t->text, ">>") == 0)) {
            st->append = (strcmp(t->text, ">>") == 0);
            if (i + 1 < ntok && !toks[i+1].isOp) st->outPath = toks[++i].text;
            else { puts("shell: syntax error: missing redirection operand"); syntax_error = 1; }
            continue;
        }
        if (t->isOp && strcmp(t->text, "<") == 0) {
            if (i + 1 < ntok && !toks[i+1].isOp) st->inPath = toks[++i].text;
            else { puts("shell: syntax error: missing redirection operand"); syntax_error = 1; }
            continue;
        }
        if (!overflow && st->argc < MAX_ARGS) {
            st->argv[st->argc++] = t->text;
            st->argv[st->argc] = 0;
        }
    }
    st->argv[st->argc] = 0;

    if (overflow)
    {
        puts("shell: command line too long (too many pipelines/stages)");
        g_LastStatus = 2;
        return 2;
    }
    if (syntax_error)
    {
        g_LastStatus = 2;
        return 2;
    }

    int status = g_LastStatus;
    for (int p = 0; p <= npipes; p++) {
        Pipeline* pl = &pipes[p];
        if (pl->stages[0].argc == 0 && !pl->stages[0].outPath && !pl->stages[0].inPath)
            continue;
        if (g_ExitRequested) break;
        if (pl->connector == 1 && status != 0) continue;
        if (pl->connector == 2 && status == 0) continue;
        status = run_pipeline(pl);
    }
    g_LastStatus = status;
    return status;
}

// --- line editor ---

static char g_History[HIST_MAX][MAX_INPUT_LEN];
static int g_HistCount = 0;

static void history_add(const char* line) {
    if (line[0] == '\0')
        return;
    if (g_HistCount > 0 && strcmp(g_History[g_HistCount - 1], line) == 0)
        return;
    if (g_HistCount < HIST_MAX) {
        strncpy(g_History[g_HistCount++], line, MAX_INPUT_LEN - 1);
    } else {
        for (int i = 1; i < HIST_MAX; i++)
            memcpy(g_History[i-1], g_History[i], MAX_INPUT_LEN);
        strncpy(g_History[HIST_MAX-1], line, MAX_INPUT_LEN - 1);
    }
    g_History[g_HistCount - 1][MAX_INPUT_LEN - 1] = '\0';
}

static void redraw_line(const char* prompt, const char* buf, int len, int cursor) {
    printf("\r\x1b[K%s%s", prompt, buf);
    for (int i = cursor; i < len; i++)
        putchar('\b');
}

// --- tab completion (builtins, PATH executables, directories/files) ---
#define COMP_MAX 24

typedef struct {
    char name[64];
    unsigned char isDir;
} CompMatch;

static int is_word_sep(char c) {
    return c == ' ' || c == '\t' || c == ';' || c == '|' ||
           c == '&' || c == '<' || c == '>' || c == '(' || c == ')';
}

static void comp_add(CompMatch* m, int* count, const char* name, int isDir) {
    if (*count >= COMP_MAX || !name || !name[0])
        return;
    for (int i = 0; i < *count; i++)
        if (strcmp(m[i].name, name) == 0)
            return;
    int n = *count;
    strncpy(m[n].name, name, sizeof(m[n].name) - 1);
    m[n].name[sizeof(m[n].name) - 1] = '\0';
    m[n].isDir = (unsigned char)(isDir ? 1 : 0);
    (*count)++;
}

static void comp_sort(CompMatch* m, int count) {
    for (int i = 1; i < count; i++) {
        CompMatch key = m[i];
        int j = i - 1;
        while (j >= 0 && strcmp(m[j].name, key.name) > 0) {
            m[j + 1] = m[j];
            j--;
        }
        m[j + 1] = key;
    }
}

static int comp_has_suffix(const char* s, const char* suffix) {
    int sl = (int)strlen(s), fl = (int)strlen(suffix);
    if (sl < fl) return 0;
    return strcmp(s + sl - fl, suffix) == 0;
}

static void comp_scan_dir(const char* dirPath, const char* base, int baseLen,
                          int stripElf, CompMatch* m, int* count) {
    int fd = opendir(dirPath);
    if (fd < 0)
        return;
    SyscallDirent ent;
    while (readdir_fd(fd, &ent) == 1) {
        if (strcmp(ent.name, ".") == 0 || strcmp(ent.name, "..") == 0)
            continue;
        if (stripElf) {
            if (ent.isDir) continue;
            if (!comp_has_suffix(ent.name, ".elf")) continue;
        }
        if (strncmp(ent.name, base, (size_t)baseLen) != 0)
            continue;
        if (stripElf) {
            int nl = (int)strlen(ent.name) - 4;
            if (nl <= 0) continue;
            char tmp[64];
            if (nl > (int)sizeof(tmp) - 1) nl = (int)sizeof(tmp) - 1;
            memcpy(tmp, ent.name, (size_t)nl);
            tmp[nl] = '\0';
            comp_add(m, count, tmp, 0);
        } else {
            comp_add(m, count, ent.name, ent.isDir);
        }
    }
    close(fd);
}

static void shell_complete(char* buf, int bufSize, int* pLen, int* pCursor) {
    int len = *pLen;
    int cursor = *pCursor;
    int start = cursor;
    while (start > 0 && !is_word_sep(buf[start - 1]))
        start--;

    char prefix[128];
    int plen = cursor - start;
    if (plen >= (int)sizeof(prefix))
        return;
    memcpy(prefix, buf + start, (size_t)plen);
    prefix[plen] = '\0';

    // Command position: at line start or after a control/separator token.
    int cmdPos = 1;
    for (int i = start - 1; i >= 0; i--) {
        if (buf[i] == ' ' || buf[i] == '\t') continue;
        cmdPos = (buf[i] == ';' || buf[i] == '|' || buf[i] == '&' || buf[i] == '(');
        break;
    }

    int slash = -1;
    for (int i = 0; i < plen; i++)
        if (prefix[i] == '/') slash = i;

    char dirPart[128];
    char base[64];
    int dlen = slash >= 0 ? slash + 1 : 0;
    if (dlen >= (int)sizeof(dirPart)) dlen = (int)sizeof(dirPart) - 1;
    memcpy(dirPart, prefix, (size_t)dlen);
    dirPart[dlen] = '\0';
    int blen = plen - dlen;
    if (blen >= (int)sizeof(base)) blen = (int)sizeof(base) - 1;
    memcpy(base, prefix + dlen, (size_t)blen);
    base[blen] = '\0';

    CompMatch matches[COMP_MAX];
    int nmatch = 0;

    if (slash < 0 && cmdPos) {
        // Builtin command names.
        for (int i = 0; i < g_CommandCount; i++) {
            if (strncmp(g_Commands[i].name, base, (size_t)blen) == 0)
                comp_add(matches, &nmatch, g_Commands[i].name, 0);
        }
        // PATH executables (strip .elf for the command name).
        const char* pathEnv = env_get("PATH");
        if (!pathEnv || !pathEnv[0]) pathEnv = "/bin";
        const char* p = pathEnv;
        while (1) {
            const char* colon = strchr(p, ':');
            int segLen = colon ? (int)(colon - p) : (int)strlen(p);
            char dir[128];
            if (segLen == 0) {
                dir[0] = '.'; dir[1] = '\0';
            } else {
                if (segLen >= (int)sizeof(dir)) segLen = (int)sizeof(dir) - 1;
                memcpy(dir, p, (size_t)segLen);
                dir[segLen] = '\0';
            }
            comp_scan_dir(dir, base, blen, 1, matches, &nmatch);
            if (!colon) break;
            p = colon + 1;
        }
    } else {
        // Filesystem path completion relative to the typed directory prefix.
        char openPath[128];
        if (dlen == 0) {
            strncpy(openPath, ".", sizeof(openPath) - 1);
            openPath[sizeof(openPath) - 1] = '\0';
        } else {
            int n = dlen;
            if (n >= (int)sizeof(openPath)) n = (int)sizeof(openPath) - 1;
            memcpy(openPath, dirPart, (size_t)n);
            openPath[n] = '\0';
            while (n > 1 && openPath[n - 1] == '/')
                openPath[--n] = '\0';
        }
        comp_scan_dir(openPath, base, blen, 0, matches, &nmatch);
    }

    if (nmatch == 0)
        return;
    comp_sort(matches, nmatch);

    if (nmatch > 1) {
        putchar('\n');
        for (int i = 0; i < nmatch; i++)
            printf("%s%s  ", matches[i].name, matches[i].isDir ? "/" : "");
        putchar('\n');
        return;
    }

    // Single match: replace the token and add a trailing slash/space.
    char rep[192];
    int rn = 0;
    for (int i = 0; i < dlen && rn < (int)sizeof(rep) - 4; i++)
        rep[rn++] = dirPart[i];
    const char* name = matches[0].name;
    for (int i = 0; name[i] && rn < (int)sizeof(rep) - 4; i++)
        rep[rn++] = name[i];
    char suffix = 0;
    if (matches[0].isDir)
        suffix = '/';
    else if (slash < 0 && cmdPos)
        suffix = ' ';
    else if (!cmdPos)
        suffix = ' ';
    if (suffix && rn < (int)sizeof(rep) - 1)
        rep[rn++] = suffix;
    rep[rn] = '\0';

    int newLen = len - plen + rn;
    if (newLen >= bufSize)
        return;
    memmove(buf + start + rn, buf + cursor, (size_t)(len - cursor + 1));
    memcpy(buf + start, rep, (size_t)rn);
    len = newLen;
    cursor = start + rn;
    *pLen = len;
    *pCursor = cursor;
}

// Returns 1 line ready, 0 cancelled (Ctrl+C).
static int read_line_editor(const char* prompt, char* buf, int bufSize) {
    int len = 0;
    int cursor = 0;
    int histPos = g_HistCount;
    char saved[MAX_INPUT_LEN];
    saved[0] = '\0';
    buf[0] = '\0';

    printf("%s", prompt);
    for (;;) {
        uint8_t ch = 0;
        int count = read(FD_STDIN, &ch, 1);
        if (count <= 0) { yield(); continue; }
        uint8_t c = ch;

        if (c >= 0x80) {
            if (c == KEY_LEFT && cursor > 0) cursor--;
            else if (c == KEY_RIGHT && cursor < len) cursor++;
            else if (c == KEY_HOME) cursor = 0;
            else if (c == KEY_END) cursor = len;
            else if (c == KEY_DELETE) {
                if (cursor < len) {
                    memmove(buf + cursor, buf + cursor + 1, (size_t)(len - cursor));
                    len--;
                }
            } else if (c == KEY_UP || c == KEY_DOWN || c == KEY_WHEEL_UP || c == KEY_WHEEL_DOWN) {
                int up = (c == KEY_UP || c == KEY_WHEEL_UP);
                if (up && histPos > 0) {
                    if (histPos == g_HistCount)
                    {
                        strncpy(saved, buf, sizeof(saved) - 1);
                        saved[sizeof(saved) - 1] = '\0';
                    }
                    histPos--;
                    strncpy(buf, g_History[histPos], (size_t)bufSize - 1);
                    buf[bufSize - 1] = '\0';
                    len = (int)strlen(buf);
                    cursor = len;
                } else if (!up && histPos < g_HistCount) {
                    histPos++;
                    if (histPos == g_HistCount)
                        strncpy(buf, saved, (size_t)bufSize - 1);
                    else
                        strncpy(buf, g_History[histPos], (size_t)bufSize - 1);
                    buf[bufSize - 1] = '\0';
                    len = (int)strlen(buf);
                    cursor = len;
                }
            }
            redraw_line(prompt, buf, len, cursor);
            continue;
        }

        if (c == 0x03) { // Ctrl+C
            printf("^C\n");
            return 0;
        }
        if (c == 0x01) { cursor = 0; redraw_line(prompt, buf, len, cursor); continue; }
        if (c == 0x05) { cursor = len; redraw_line(prompt, buf, len, cursor); continue; }
        if (c == 0x0B) { // Ctrl+K
            buf[cursor] = '\0';
            len = cursor;
            redraw_line(prompt, buf, len, cursor);
            continue;
        }
        if (c == 0x15) { // Ctrl+U
            len = 0;
            cursor = 0;
            buf[0] = '\0';
            redraw_line(prompt, buf, len, cursor);
            continue;
        }
        if (c == 0x0C) { // Ctrl+L
            printf("\x1b[2J\x1b[H");
            redraw_line(prompt, buf, len, cursor);
            continue;
        }
        if (c == '\b' || c == 0x7F) {
            if (cursor > 0) {
                memmove(buf + cursor - 1, buf + cursor, (size_t)(len - cursor + 1));
                cursor--;
                len--;
            }
            redraw_line(prompt, buf, len, cursor);
            continue;
        }
        if (c == '\t') {
            shell_complete(buf, bufSize, &len, &cursor);
            redraw_line(prompt, buf, len, cursor);
            continue;
        }
        if (c == '\n' || c == '\r') {
            putchar('\n');
            buf[len] = '\0';
            history_add(buf);
            return 1;
        }
        if (c < 0x20) {
            continue;
        }
        if (len < bufSize - 1) {
            memmove(buf + cursor + 1, buf + cursor, (size_t)(len - cursor + 1));
            buf[cursor] = (char)c;
            len++;
            cursor++;
            buf[len] = '\0';
        }
        redraw_line(prompt, buf, len, cursor);
    }
}

static void reap_background(void) {
    for (int i = 0; i < g_JobCount; i++) {
        BgJob* job = &g_Jobs[i];
        if (job->done || job->npids == 0)
            continue;
        int allDone = 1;
        int lastStatus = job->status;
        for (int j = 0; j < job->npids; j++) {
            int st = 0;
            int w = waitpid(job->pids[j], &st, WNOHANG);
            if (w == job->pids[j]) {
                lastStatus = st;
            } else if (w == 0) {
                allDone = 0;
            } else {
                lastStatus = st;
            }
        }
        if (allDone) {
            job->done = 1;
            job->status = lastStatus;
            printf("[%d]+ Done pid=%d status=%d\n", i + 1, job->pids[0], lastStatus);
        }
    }
}

static void shell_set_termios_flags(uint32_t flags) {
    termios tio;
    tio.c_lflag = flags;
    tcsetattr(0, TCSANOW, &tio);
}

int main(int argc, char** argv, char** envp) {
    env_init(envp);
    char input[MAX_INPUT_LEN];

    puts("\x1b[1;36m=== RazOS shell ===\x1b[0m");
    puts("\x1b[90mType 'help' for available commands.\x1b[0m");

    if (argc >= 2 && argv && argv[1]) {
        FILE* f = fopen(argv[1], "r");
        if (!f) {
            printf("sh: cannot open '%s'\n", argv[1]);
            return 1;
        }
        char line[256];
        int last = 0;
        while (fgets(line, sizeof(line), f)) {
            int len = (int)strlen(line);
            while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) line[--len] = '\0';
            if (len == 0) continue;
            last = run_line(line);
        }
        fclose(f);
        return last;
    }

    for (;;) {
        if (g_ExitRequested) break;
        shell_set_termios_flags(0);
        reap_background();
        char prompt[160];
        char cwdbuf[128];
        if (getcwd(cwdbuf, sizeof(cwdbuf)) >= 0 && cwdbuf[0] != '\0')
            snprintf(prompt, sizeof(prompt), "\x1b[1;36m%s\x1b[0m\x1b[1;32m$ \x1b[0m", cwdbuf);
        else
            strncpy(prompt, "\x1b[1;36m~\x1b[0m\x1b[1;32m$ \x1b[0m", sizeof(prompt));
        prompt[sizeof(prompt)-1] = '\0';

        if (!read_line_editor(prompt, input, sizeof(input)))
            continue;
        if (input[0] == '\0')
            continue;
        run_line(input);
    }
    return g_ExitRequested ? g_ExitCode : g_LastStatus;
}
