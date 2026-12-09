/*
 * sysinfo.h - Module 13: System Information and POSIX capability checks.
 *
 * Reports the operating system (uname), CPU count, POSIX feature macros and
 * runs small runtime checks (monotonic clock, condattr clock, semaphores,
 * rwlock, timed mutex) so that compatibility can be verified on NetBSD.
 */
#ifndef TS_SYSINFO_H
#define TS_SYSINFO_H

#include "report.h"

void sysinfo_report(ts_report_t *rep);

#endif /* TS_SYSINFO_H */
