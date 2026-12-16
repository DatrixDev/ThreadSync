
#ifndef TS_TASK_SHELL_H
#define TS_TASK_SHELL_H

#include "common.h"
#include "task_manager.h"

typedef void (*tshell_out_fn)(void *ctx, const char *line);

typedef enum {
    TSHELL_OK = 0,
    TSHELL_ERROR,     
    TSHELL_QUIT       
} tshell_status_t;

tshell_status_t tshell_execute(taskmgr_t *tm, const char *line, tshell_out_fn out, void *ctx);
void            tshell_help(tshell_out_fn out, void *ctx);


int tshell_interactive(taskmgr_t *tm);

int tshell_run_script(taskmgr_t *tm, const char *path, tshell_out_fn out, void *ctx);

#endif 
