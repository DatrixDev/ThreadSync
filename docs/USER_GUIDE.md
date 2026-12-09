# ThreadSync – User Guide

## 1. Starting the program

```sh
./threadsync                 # TUI if stdin and stdout are a terminal, otherwise the text menu
./threadsync --tui           # force the curses TUI
./threadsync --cli           # numbered text menu (no curses)
./threadsync <command> ...   # non-interactive command (see section 3)
./threadsync --version
./threadsync --help
```

**Global options** (before the command):

| Option | Meaning |
|---|---|
| `--log-level debug\|info\|warn\|error` | level of the log file `logs/threadsync.log` (default info) |
| `--verbose` | also print log lines on the console at DEBUG level (CLI only) |
| `--quiet` | print no log lines on the console |

By default the console shows only warnings and errors. In the TUI the console sink is off so that log lines never overwrite the screen; use the Logs screen instead.

**Ctrl+C:**
- Every module stops at its next safe point: threads finish cooperatively and are joined.
- In the text menu you go back to the menu; in the TUI the program exits cleanly and restores the terminal.

## 2. The curses TUI

The terminal must be at least **80 columns x 24 lines**. Only the main (UI) thread draws. The screen is refreshed 10 times per second from snapshots that the worker threads publish.

### 2.1 Screens and keys

| Screen | Keys |
|---|---|
| **Main menu** | `Up/Down` or `k/j` select · `Home/End` · `1`–`9` jump to module 1–9, `0` to module 10 · `Enter` or `Right` open · `?` help · `q` quit |
| **Parameters** | `Up/Down` select a parameter · `Left/Right` (or `h/l`, `-/+`) change it by one step · `Enter` type a value (`Enter` accept, `Esc` cancel) · `d` defaults · `r` or `F5` run · `?` help · `q`/`Esc` back. The screen shows the allowed range, the choices and the equivalent CLI command |
| **Run (live view)** | while running: `c` cancel safely. After the run: `Enter`/`v` view the report · `r` run again · `q` back |
| **Report** | `Up/Down`, `PgUp/PgDn`, `Space` scroll · `g/G` or `Home/End` top/bottom · `s` save to `results/report_<module>_<time>.txt` · `r` run again · `q` back |
| **Logs** (module 14) | `1` debug · `2` info · `3` warn · `4` error (minimum level) · `Up/PgUp` scroll back · `Down/PgDn` forward · `End`/`f` follow new entries · `q` back |
| **Task dashboard** (module 11) | see 2.3 |
| **Help** | any key returns |

Modules without parameters (13 System Information) start immediately when opened.

### 2.2 Reading the live view

Each thread is one line: its logical name (`Worker-03`, `Producer-01`, `T2`...), a coloured state and a note saying what it is doing or waiting for.

| State | Meaning |
|---|---|
| RUNNING | executing code |
| WAITING | blocked on a mutex, semaphore, condition variable or queue (the note says which) |
| CRITICAL | inside a critical section or holding a resource |
| SLEEPING | simulated work or think time |
| FINISHED / JOINED | the thread function returned / the creator joined it |
| ABORTED | gave up: cancelled, deadlock victim, or timeout |

**Under the thread table:**
- live gauges: the counter and its expected value, semaphore units, buffer fill...;
- for modules 7 and 11, the circular buffer drawn cell by cell;
- event notes, e.g. the cycle found by the deadlock watchdog;
- the newest log lines.

The title bar shows RUNNING or FINISHED and the elapsed time; after the run, the bottom line says whether all self-checks passed.

### 2.3 Task dashboard (module 11)

Choose the parameters (workers, queue, I/O limit, registry size, batch size), then press `r` to start the system. The dashboard shows:
- **statistics:** submitted, completed, failed, cancelled, in progress, throughput, average queue wait, average execution time;
- **the workers:** idle or running, and which task;
- **the bounded queue**, cell by cell;
- **the newest tasks** with their status;
- **the output** of the commands you entered.

| Key | Action |
|---|---|
| `b` | submit a batch of mixed tasks (size = "Tasks in demo / batch") |
| `p` | submit a prime-counting task |
| `t` | submit a text-statistics task |
| `f` | submit a file-statistics task on `data/sample.txt` |
| `k` | submit a CRC-32 task on `data/sample.txt` |
| `x` | cancel every task that has not started yet |
| `:` or `/` | type any shell command (section 4), `Enter` to execute, `Esc` to abort |
| `?` | help |
| `q` | stop the system: unstarted tasks are cancelled, running tasks finish, threads are joined |

`wait` and `sleep` are refused in the TUI because they would freeze the screen. Watch the dashboard instead, or use the CLI shell.

## 3. Command-line interface

```
threadsync list                      list the 14 modules and their parameters
threadsync help <module>             parameters, ranges and defaults of one module
threadsync run <module> [--k v ...]  run one module and print its report
threadsync tasks [options]           Concurrent Task Processing System shell
threadsync benchmark [options]       performance benchmark with CSV export
threadsync sysinfo                   system information and POSIX checks
threadsync logs [--lines N] [--level L]
```

A `<module>` is its number (`1`–`14`) or its key: `threads`, `compute`, `race`, `mutex`, `semaphore`, `condvar`, `prodcons`, `rwlock`, `deadlock`, `pool`, `tasks`, `benchmark`, `sysinfo`, `logs`. Every value is checked against the range shown by `help`, and an invalid value is refused with a message.

**Examples**

```sh
./threadsync run threads --threads 4 --delay 0
./threadsync run compute --workload primes --size 3000000 --threads 4 --schedule dynamic
./threadsync run race --mode compare --threads 8 --iterations 200000
./threadsync run race --scenario inventory --mode loadstore
./threadsync run mutex --mode compare
./threadsync run semaphore --threads 12 --resources 3
./threadsync run condvar --waiters 6 --timeout_ms 300
./threadsync run prodcons --sync semaphore --buffer 4 --items 200 --produce_us 0 --consume_us 0
./threadsync run rwlock --lock compare
./threadsync run deadlock --strategy detect
./threadsync run deadlock --strategy ordering
./threadsync run deadlock --strategy process --watchdog_ms 1500
./threadsync run pool --workers 4 --queue 8 --tasks 500 --nonblocking yes
./threadsync run tasks                   # scripted demo of the task system
./threadsync sysinfo
./threadsync logs --lines 100 --level warn
```

**`tasks` options:** `--workers N` (1–64, default 4), `--queue N` (1–4096, 16), `--io_limit N` (1–64, 2), `--max_tasks N` (registry size, default 8192), `--script FILE`.
- Without `--script` an interactive `tasks>` prompt opens.
- With `--script`, each line of the file is echoed (`> command`) and executed. Blank lines and lines starting with `#` are ignored.
- At the end the system drains: it finishes accepted tasks, joins every thread and prints the final counts.

**`benchmark` options:**

| Option | Meaning |
|---|---|
| `--quick` (default) / `--full` | input sizes: seconds vs larger inputs |
| `--runs N` | measured runs per variant (one warm-up run comes first) |
| `--warmup N` | number of warm-up runs |
| `--threads 1,2,4,8` | thread counts to test |
| `--suites all\|compute\|sync\|pool\|prodcons` | which suites to run |
| `--csv FILE` / `--no-csv` | CSV file name (default `results/benchmark_<time>.csv`) / no CSV |

**Exit status** (useful in scripts):

| Status | Meaning |
|---|---|
| 0 | success, every self-check passed |
| 1 | the run completed, but at least one `[FAIL]` self-check (or a failing script command) |
| 2 | invalid usage: unknown command, module or parameter, value out of range |
| 3 | run-time error (e.g. a thread could not be created) |

## 4. Task shell commands (module 11)

| Command | Effect |
|---|---|
| `submit prime <lo> <hi>` | count the primes in [lo, hi] |
| `submit sum <count> [seed]` | sum a generated data set |
| `submit text "<text>"` | word, letter and character statistics of the text |
| `submit file <path>` | lines, words and bytes of a file (I/O-bound, limited by the semaphore) |
| `submit checksum <path>` | CRC-32 of a file (I/O-bound) |
| `submit block <bytes> [seed]` | generate a block and hash it |
| `batch <n> [type\|mixed] [scale]` | submit n generated tasks (stress test) |
| `list [status] [n]` | newest tasks first, optionally only one status (`pending`, `queued`, `running`, `completed`, `failed`, `cancelled`) |
| `show <id>` | full record of one task: parameters, worker, timestamps, wait and execution time, result or error |
| `cancel <id>` / `cancel all` | cancel PENDING/QUEUED task(s). A RUNNING or finished task cannot be cancelled (the reason is printed) |
| `stats` | totals, throughput, average/max wait and execution time, per-type statistics, lock-order violations |
| `workers` | pool size, queue fill, state of each worker |
| `wait [timeout_ms]` | wait until every accepted task has finished (Ctrl+C interrupts) |
| `sleep <ms>` | pause (scripts) |
| `help` / `quit` | help / leave the shell |

A missing file does not crash anything: that task ends **FAILED**, its error message is kept, and the other tasks continue. Invalid commands print an error and change nothing.

Example script: [`examples/tasks_demo.txt`](../examples/tasks_demo.txt).

```sh
./threadsync tasks --workers 4 --script examples/tasks_demo.txt
```

## 5. Output files

| Path | Content |
|---|---|
| `logs/threadsync.log` | every log entry: time, level, thread, module, message. Rotated to `threadsync.log.old` at 4 MB |
| `results/benchmark_<time>.csv` | benchmark results (one row per suite / variant / thread count) |
| `results/report_<module>_<time>.txt` | reports saved from the TUI with `s` |
| `tests/test_results.log` | full output of the last `make test` |

## 6. Stress test

```sh
sh examples/stress_test.sh 5      # 5 rounds (default 10)
```

Each round runs, with heavy settings and self-checks:
- race (mutex counter, atomic inventory), mutex trylock, producer–consumer (semaphore), reader–writer, deadlock detection and the thread pool;
- a task script with 1000 generated tasks.

Every run must exit with status 0. The first failure stops the script and its output is kept in `results/stress_failure.txt`.

See CODE_REVIEW_REPORT.md for current test results, lifecycle requirements and NetBSD verification status.
