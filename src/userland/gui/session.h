#pragma once

// ---------------------------------------------------------------------------
// Sessions: the shell (Terminal app) and the Mico editor child processes,
// connected to their terminal windows over pipes.
// ---------------------------------------------------------------------------
extern int g_ShellIn, g_ShellOut, g_ShellPid, g_ShellDead;
extern int g_MicoIn, g_MicoOut, g_MicoPid, g_MicoDead;

int session_start_shell(void);
void session_stop_shell(void);
void session_shell_write(const char* cmd);

void session_mico_launch(const char* file);
void session_mico_terminate(void); // kill + reap + close fds + clear terminal
void session_mico_end(void);       // called on child output EOF
