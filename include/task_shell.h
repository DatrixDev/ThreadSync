/*
 * task_shell.h - Command interpreter for the Concurrent Task Processing
 * System. The same parser is used by the interactive CLI shell, by script
 * files (examples/ scripts, automated tests) and by the TUI command line, so
 * every front-end drives the system through exactly the same code path.
 */
#ifndef TS_TASK_SHELL_H
#define TS_TASK_SHELL_H

#include "common.h"
#include "task_manager.h"

typedef void (*tshell_out_fn)(void *ctx, const char *line);

typedef enum {
    TSHELL_OK = 0,
    TSHELL_ERROR,     /* invalid command or arguments (reported via out) */
    TSHELL_QUIT       /* user asked to leave the shell                   */
} tshell_status_t;

tshell_status_t tshell_execute(taskmgr_t *tm, const char *line, tshell_out_fn out, void *ctx);
void            tshell_help(tshell_out_fn out, void *ctx);

/* Runs the interactive shell on stdin/stdout. Returns a process exit code. */
int tshell_interactive(taskmgr_t *tm);
/* Executes every line of a script file. Returns 0 if all commands succeeded. */
int tshell_run_script(taskmgr_t *tm, const char *path, tshell_out_fn out, void *ctx);

#endif /* TS_TASK_SHELL_H */
