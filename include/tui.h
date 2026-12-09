/*
 * tui.h - curses Terminal User Interface.
 *
 * Only the UI thread calls curses functions. Running demos execute in a
 * separate runner thread; worker threads publish their state into the
 * monitor and the logger, and the UI renders periodic snapshots of them.
 */
#ifndef TS_TUI_H
#define TS_TUI_H

#include <stdbool.h>

/* False when the program was built with -DTS_NO_CURSES. */
bool tui_compiled_in(void);
/* Returns 0 on normal exit, -1 if the terminal could not be initialized. */
int  tui_run(void);

#endif /* TS_TUI_H */
