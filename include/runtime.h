
#ifndef TS_RUNTIME_H
#define TS_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

void        runtime_init(int argc, char **argv);
const char *runtime_argv0(void);
int         runtime_install_signal_handlers(void);


bool runtime_interrupted(void);
int  runtime_last_signal(void);
void runtime_clear_interrupt(void);


bool ts_cancel_requested(void);
void ts_request_cancel(void);
void ts_clear_cancel(void);


bool ts_pause_ms(uint64_t ms);
bool ts_pause_us(uint64_t us);

#endif 
