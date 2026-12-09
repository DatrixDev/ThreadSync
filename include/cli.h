/*
 * cli.h - Command line interface (no curses).
 *
 * Used for automated testing, scripting and terminals without curses:
 *   threadsync run <module> [--param value ...]
 *   threadsync tasks [--workers N ...] [--script file]
 *   threadsync benchmark [--quick] [--runs N] [--threads 1,2,4]
 *   threadsync sysinfo | logs | list | help
 *   threadsync --cli          (interactive numbered menu)
 */
#ifndef TS_CLI_H
#define TS_CLI_H

int  cli_dispatch(int argc, char **argv, int first);
int  cli_interactive_menu(void);
void cli_print_usage(void);

#endif /* TS_CLI_H */
