# ThreadSync – Build Guide

## 1. Requirements

| Item | NetBSD 10.1 base system | Notes |
|---|---|---|
| C compiler | `gcc` 10.5 (base) | any C11 compiler with `<stdatomic.h>` works (`make CC=clang`) |
| make | `make` (BSD make) | GNU make also works, since the Makefile uses only portable constructs |
| POSIX threads | `libpthread` (base) | linked with `-pthread` |
| POSIX semaphores | `librt` (base) | linked with `-lrt` (`RT_LIBS`) |
| curses | `libcurses` (base) + `/usr/include/curses.h` | only for the TUI. `make cli` builds without curses |
| math | `libm` | `-lm` |

Nothing has to be installed from pkgsrc. The program needs no database, web server, Docker or interpreter.

## 2. Check the machine first (recommended)

```sh
cd ThreadSync
sh scripts/check_netbsd_env.sh
```

The script:
- prints `uname`;
- checks for `gcc`, `make` and `curses.h`;
- compiles and runs a small probe that uses exactly the facilities the project relies on: threads + C11 atomics, an unnamed semaphore, a monotonic `pthread_cond_timedwait`, an rwlock, and curses `newterm`.

It installs nothing and changes nothing. Every line is `[PASS]`, `[WARN]` or `[FAIL]`.

## 3. Build and run

```sh
make            # builds ./threadsync (TUI + CLI)
./threadsync    # curses TUI when started in a terminal (at least 80x24)
make test       # unit tests + CLI smoke tests, PASS/FAIL per line
```

| Target | Result |
|---|---|
| `make` / `make all` | `./threadsync`: TUI + CLI, `-O2` |
| `make run` | build, then start `./threadsync` |
| `make debug` | `./threadsync-debug`: `-O0 -g -DTS_DEBUG_BUILD`, for gdb |
| `make cli` | `./threadsync-cli`: compiled with `-DTS_NO_CURSES`, no curses library needed |
| `make tests` | builds the 6 unit-test programs in `tests/` |
| `make test` | builds `./threadsync` and the tests, then runs `sh scripts/run_tests.sh` |
| `make benchmark` | `./threadsync benchmark --quick` and writes a CSV to `results/` |
| `make clean` | removes objects and executables |
| `make distclean` | `clean` + generated logs, CSV/report files and `tests/test_results.log` |
| `make help` | lists the targets and the current variables |

**Variables** (override on the command line):

```sh
make CC=clang
make CURSES_LIBS=-lncurses      # a system that uses ncurses instead of libcurses
make RT_LIBS=                   # a system whose libc already contains sem_* (e.g. glibc >= 2.34)
make EXTRA_CFLAGS=-fsanitize=thread LDFLAGS="-pthread -fsanitize=thread"   # if the toolchain supports TSan
```

**Compiler flags:** `-std=c11 -Wall -Wextra -Wpedantic -O2 -pthread -D_POSIX_C_SOURCE=200809L -D_NETBSD_SOURCE -Iinclude`
- `_NETBSD_SOURCE` makes the NetBSD extensions visible again after `_POSIX_C_SOURCE` restricted the namespace.
- No Linux-only API is used anywhere.

## 4. Running the tests

```sh
make test                         # everything
sh scripts/run_tests.sh --unit    # unit tests only
./tests/test_synchronization      # one program
```

| Program | Covers |
|---|---|
| `test_thread_manager` | thread creation/join/detach, return values, PID, life cycle, failure handling |
| `test_task_queue` | circular buffer, bounded blocking queue, close, timeouts, many producers/consumers |
| `test_thread_pool` | submit (blocking / non-blocking), wait idle, graceful and immediate shutdown, no task lost or run twice |
| `test_synchronization` | race demo (mutex/atomic exact), mutex, semaphore, condvar, producer–consumer, reader–writer, all deadlock strategies, real deadlock in a child process |
| `test_application` | task manager: every task type, FAILED for a missing file, validation, registry limit, cancel, drain, 4 submitter threads x 500 tasks, lock-order violations = 0, shell commands, module registry and option parsing, a tiny benchmark run |

How the tests are protected:
- Every unit-test binary starts a **watchdog thread**. If the test exceeds its time limit, the watchdog prints a `[FAIL] WATCHDOG` line (the last printed section shows where it stopped) and calls `_Exit(3)`, so a deadlock bug fails the run instead of hanging it.
- `run_tests.sh` also uses `timeout(1)` when the system has it.
- The full output goes to `tests/test_results.log`.

Exit status: 0 = all passed, 1 = at least one failure.

## 5. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `curses.h: No such file` | install the `comp` set (it contains the headers), or build with `make cli` |
| `undefined reference to sem_init` | add `-lrt` (default). On another OS where libc contains it, use `make RT_LIBS=` |
| `cannot find -lrt` | that OS has no separate librt: `make RT_LIBS=` |
| `cannot find -lcurses` | `make CURSES_LIBS=-lncurses` (non-NetBSD systems) |
| TUI shows "Terminal too small" | enlarge the terminal to at least 80x24 |
| garbled TUI / wrong colours | check `echo $TERM` (e.g. `xterm`, `vt220`, `wsvt25`). The TUI also works without colours |
| `./threadsync` prints the text menu instead of the TUI | stdin or stdout is not a terminal (pipe, redirection). Use `--tui` to force it |
| module 9 `process` reports "fork not available" | only on non-POSIX development hosts. On NetBSD `fork`/`exec` are always available |
| BSD make complains about a rule | report the line. The Makefile has been written for both makes, but has only been executed with GNU make (see below) |

## 6. Development host used for this package

The code was developed and tested on **Windows 11 with MinGW-w64 GCC 15.2 (UCRT) and winpthreads**, because no NetBSD machine was available in the development environment.
- The build used a copy of the project in an ASCII-only path and the command:
  `mingw32-make CURSES_LIBS=-lncursesw RT_LIBS= EXTRA_CFLAGS="-D__USE_MINGW_ANSI_STDIO=1 -I<ncursesw include dir>"`
- On that host, `fork`, `exec`, `poll` and `waitpid` do not exist. The code paths that need them are compiled out there (`TS_HAVE_FORK = 0`): the real-deadlock child process and the thread-vs-process memory demo are reported as "not available", and the matching tests are SKIPPED.
- These POSIX branches were checked for syntax and type errors with stub headers (`-fsyntax-only`), but they have **not been executed**.

No executable is included in the package: build it on the target machine.

## 7. Known limitations

**Not verified on NetBSD.** Building and running on NetBSD 10.1 has **not** been done. The following points are expected to work from the documentation and the portable code, but only a run on NetBSD can confirm them:
- BSD make: the Makefile uses only portable syntax (suffix rule `.c.o` with objects in subdirectories, `.PHONY`, explicit lists), but it was executed only with GNU make.
- `-lrt`: in the NetBSD base system the semaphore functions are believed to live in librt. If the link reports that `-lrt` is unnecessary or missing, use `make RT_LIBS=`.
- NetBSD curses:
  - `newterm`, `use_default_colors` (guarded by `#if defined(NCURSES_VERSION) || defined(__NetBSD__)`), `KEY_RESIZE` (guarded by `#if defined(KEY_RESIZE)`), `curs_set` and colour pairs were exercised only against ncurses.
  - The TUI was compiled and linked, but not used interactively.
- The process-isolated real deadlock (`fork` + `execvp` + `poll` + `kill(SIGKILL)` + `waitpid`), the thread-vs-process memory demo, `sigaction`, `uname` and `sysconf(_SC_NPROCESSORS_ONLN)` are written to POSIX, but they have not been run anywhere yet.
- **Process deadlock mode:** the hidden `--internal-deadlock-child` mode re-executes the program through `argv[0]`. If the program is started through `PATH` from another directory, `execvp` searches `PATH` as well, which works as long as the same binary is found there.

**Design limitations:**
- **Timings:** all timing values depend on the machine, the load and the scheduler. Speed-ups on a virtual machine with few vCPUs can be small or below 1; the program reports what it measures and does not adjust it.
- **Reader–writer fairness:** the module does not implement or claim writer preference or fairness. It reports the waiting times that the NetBSD libpthread rwlock produces.
- **Race demo:** the load/store race is real, but how many updates are lost varies from run to run. On a single CPU it may be 0 unless `--yield` is used; the report explains this.
- **The `unsafe` race mode** is undefined behaviour by definition (a plain data race). It is isolated in one file, opt-in only, and its numbers mean nothing beyond "a data race can corrupt data".
- **Running tasks cannot be interrupted.** Cancelling only affects tasks that are PENDING or QUEUED. A running task finishes its (bounded) work. Ctrl+C makes every module stop at the next safe point.
- **Task registry size:** the registry holds at most `max_tasks` records per session (default 8192, maximum 1 000 000). Further submissions are refused with `ENOSPC`.
- **TUI size:** the TUI needs at least 80x24. Below that it shows a message instead of drawing.
- **Benchmark noise:** the benchmark measures wall-clock time with `CLOCK_MONOTONIC`. Very short workloads are dominated by thread creation and noise, so the quick preset uses sizes large enough to be meaningful on typical hardware.

See CODE_REVIEW_REPORT.md for current test results, lifecycle requirements and NetBSD verification status.
