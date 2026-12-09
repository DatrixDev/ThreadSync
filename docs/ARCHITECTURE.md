# ThreadSync – Architecture

This document describes how the program is organized, which threads exist at run time, which locks protect what, and how the user interface observes worker threads without disturbing them. All diagrams describe the code as it is in `src/`.

## 1. Layers

```mermaid
flowchart TB
    subgraph UI["User interfaces (src/ui, src/main.c)"]
        MAIN[main.c<br/>global options, mode selection]
        TUI[tui.c<br/>curses, UI thread only]
        CLI[cli.c<br/>subcommands + numbered menu]
    end
    subgraph CORE["Core (src/core)"]
        REG[modules.c<br/>table of the 14 modules + parameters]
        REP[report.c<br/>report + PASS/FAIL checks]
        LOG[logger.c<br/>thread-safe logger]
        RT[runtime.c<br/>signals, cooperative cancel]
        OPT[options.c]
    end
    subgraph MODS["Modules"]
        DEMOS[demos/<br/>1 threads, 2 compute, 3 race]
        SYNC[synchronization/<br/>4 mutex 5 semaphore 6 condvar<br/>7 prodcons 8 rwlock 9 deadlock]
        POOL[thread_pool/<br/>task queue, pool, 10 demo]
        APP[application/<br/>11 task manager + shell]
        BENCH[benchmark/<br/>12 benchmark]
        SYS[monitor/sysinfo.c<br/>13 system information]
    end
    subgraph INFRA["Infrastructure"]
        MON[monitor.c<br/>thread-state snapshots]
        SU[sync_utils.c<br/>wrappers, gate, barrier]
        LO[lock_order.c<br/>rank checker]
        PLAT[platform.c<br/>clock, sleep, OS info]
        WL[workloads.c / circular_queue.c / strutil.c]
    end
    MAIN --> TUI & CLI
    TUI --> REG
    CLI --> REG
    REG --> DEMOS & SYNC & POOL & APP & BENCH & SYS
    APP --> POOL
    BENCH --> POOL
    DEMOS & SYNC & POOL & APP --> MON & LOG & SU
    APP --> LO
    MODS --> PLAT & WL
    TUI -. reads snapshots .-> MON
    TUI -. reads ring buffer .-> LOG
```

Every module exposes the same shape of API: `xxx_default_config`, `xxx_validate`, `xxx_run(cfg, result)` and `xxx_report(cfg, result, report)`. `modules.c` maps the 14 menu entries onto these functions with a parameter table (`ts_param_def_t`: key, label, min, max, default, step, choices). Because of this, the CLI options (`--threads 8`), the numbered menu and the TUI parameter editor all share the same limits and validation.

## 2. Threads at run time

| Thread | Created by | Purpose |
|---|---|---|
| Main / UI thread | process | parses options. In the TUI it is the **only** thread calling curses; it redraws every 100 ms (`timeout(100)` + `getch`) |
| Runner | `tui.c start_run()` | runs one module (`modules_execute`) so that the UI stays responsive. Joined by the UI thread when it signals completion |
| Module worker threads | each module | the threads being demonstrated (workers, producers, readers, philosophers...) |
| Watchdog (deadlock) | `deadlock.c` | scans the wait-for graph every 50 ms, chooses a victim |
| Dispatcher | `task_manager.c` | moves task ids from the intake FIFO into the pool queue |
| Pool workers | `thread_pool.c` | execute tasks |
| Test watchdog | `tests/test_framework.h` | aborts a test binary that runs too long |

Signal handlers (SIGINT, SIGTERM) only set a `lock-free atomic integer` flag (async-signal-safe). Every waiting loop in the program uses either a time slice (`ts_pause_ms` sleeps in 10 ms slices) or a timed wait, so it notices the flag quickly. Threads are never killed or cancelled: they finish cooperatively and are always joined.

## 3. How the UI observes threads without disturbing them

```mermaid
sequenceDiagram
    participant W as Worker thread
    participant M as monitor.c (mutex-protected registry)
    participant L as logger.c (ring buffer + file)
    participant U as UI thread (curses)
    W->>M: monitor_set_state(id, WAITING, waits for R2)
    W->>L: LOG_INFO(...)
    loop every 100 ms
        U->>M: monitor_snapshot() - short lock, copy
        U->>L: logger_snapshot() - short lock, copy
        U->>U: draw from the copies (no lock held)
    end
```

- Workers never wait for the UI: publishing a state is a short critical section or an atomic store.
- The UI holds no application lock while drawing, and no curses call is made while a monitor or logger lock is held.
- The monitor and logger locks are *leaf locks*: no other lock is ever taken while holding them, so they cannot be part of a deadlock cycle.
- The console log sink is switched off in TUI mode, so log lines never overwrite the curses screen.

## 4. Thread state model (visualization)

```mermaid
stateDiagram-v2
    [*] --> NEW: monitor_register()
    NEW --> RUNNING
    RUNNING --> WAITING: blocks on lock / semaphore / condvar / queue
    WAITING --> RUNNING
    RUNNING --> CRITICAL: inside critical section / holds resource
    CRITICAL --> RUNNING
    RUNNING --> SLEEPING: simulated work or think time
    SLEEPING --> RUNNING
    RUNNING --> FINISHED: thread function returns
    WAITING --> ABORTED: cancelled / deadlock victim / timeout
    FINISHED --> JOINED: creator called pthread_join
    ABORTED --> JOINED
```

## 5. Concurrent Task Processing System (module 11)

```mermaid
flowchart LR
    U[User input<br/>CLI shell / script / TUI] -->|taskmgr_submit| REG[(Task registry<br/>pthread_rwlock)]
    U -->|task id| IN[Intake FIFO<br/>mutex + condvar]
    IN --> D[Dispatcher thread]
    D -->|PENDING to QUEUED<br/>pool_submit, blocks when full| Q[[Bounded task queue<br/>mutex + not_full / not_empty]]
    Q --> W1[Worker-01]
    Q --> W2[Worker-02]
    Q --> Wn[Worker-N]
    W1 & W2 & Wn -->|file tasks| S{{I/O semaphore<br/>io_limit}}
    W1 & W2 & Wn -->|RUNNING to COMPLETED / FAILED| REG
    REG --> ST[Statistics<br/>mutex + idle condvar]
    ST --> LOGF[Logger]
```

Task life cycle:

```mermaid
stateDiagram-v2
    [*] --> PENDING: submit (validated, id assigned)
    PENDING --> QUEUED: dispatcher hands it to the pool
    QUEUED --> RUNNING: a worker starts it
    RUNNING --> COMPLETED: kernel returned 0
    RUNNING --> FAILED: kernel returned an error (bad file, no memory)
    PENDING --> CANCELLED: cancel id, cancel all, shutdown
    QUEUED --> CANCELLED: cancel id, cancel all, shutdown
```

A running task is never interrupted: cancellation only applies to tasks that have not started, which is always safe. A worker that dequeues a task already marked CANCELLED simply skips it.

**Lock hierarchy (resource ordering, checked at run time by `lock_order.c`):**

| Rank | Lock | Protects |
|---|---|---|
| 10 | `registry` (rwlock) | task records and results |
| 20 | `stats_lock` (mutex) + `idle_cv` | counters, per-type statistics, "all done" condition |
| 30 | `intake_lock` (mutex) + `intake_cv` | intake FIFO (never held together with another lock) |

A thread that needs both the registry and the statistics always takes the registry first (rank 10 → 20). Taking a lower rank while holding a higher one is reported as a violation; the stress test checks that the count stays 0. Heavy work (computation, file I/O) runs with **no lock held**.

**Shutdown (`taskmgr_drain`):**
1. Stop accepting new tasks.
2. Wait until no task is pending, queued or running. On Ctrl+C, unstarted tasks are cancelled instead.
3. Close the intake and join the dispatcher.
4. Gracefully shut down the pool and join every worker.

Memory is freed only after every thread has been joined, so there is no use-after-free.

## 6. Thread pool internals (module 10)

```mermaid
flowchart TB
    S[pool_submit] -->|lock| Q{queue full?}
    Q -->|no| P[push, signal not_empty]
    Q -->|yes, block| WF[wait not_full<br/>back-pressure]
    Q -->|yes, non-blocking| E[return EAGAIN]
    WF --> P
    P --> W[worker: tq_pop]
    W -->|empty| WE[wait not_empty<br/>no busy polling]
    W -->|item| X[run task with no lock held]
    X --> C[update counters, broadcast idle_cv]
    C --> W
    SH[pool_shutdown] --> CL[tq_close: broadcast both condvars]
    CL --> J[join all workers]
```

- **Graceful shutdown:** workers drain the queue and then see `TQ_CLOSED`.
- **Immediate shutdown:** queued tasks are discarded through the `on_discard` callback so that their owner can release their arguments. A task that is already running always finishes.

## 7. Deadlock module (module 9)

- **Detection:**
  - Each thread records "holds" and "waits for" in a registry.
  - A watchdog builds the wait-for graph every 50 ms and runs a DFS to find a cycle.
  - It confirms the cycle on two consecutive scans, then picks the thread with the highest id in the cycle as the victim.
  - The victim waits with `pthread_mutex_timedlock` in 50 ms slices. It sees the abort request and **releases its own lock**, then retries after a random back-off.
- **Prevention:** resource ordering (lower index first), trylock with release and back-off, or timedlock with a timeout.
- **Real deadlock in isolation:** this breaks no rule of the main program.

```mermaid
sequenceDiagram
    participant P as ThreadSync (parent)
    participant C as child process (exec'd copy)
    P->>P: prepare argv and pipe (before fork)
    P->>C: fork() + execvp(self, "--internal-deadlock-child", hold)
    Note over C: two threads, two mutexes,<br/>opposite order, plain pthread_mutex_lock<br/>-> genuine deadlock
    C-->>P: progress lines through the pipe (poll with timeout)
    P->>P: watchdog_ms elapsed, child still alive
    P->>C: kill(SIGKILL)
    P->>P: waitpid() then report child killed, main program never blocked
```

The child only runs async-signal-safe code between `fork()` and `exec`. The hidden `--internal-deadlock-child` mode is handled at the very top of `main()`, before any logger, thread or terminal state exists.

## 8. Error handling policy

- **Invalid user input:** parameters are validated against the module table. Commands return `EINVAL` with a message; the CLI exits with status 2.
- **Resource exhaustion:** `pthread_create` failure, out of memory or a full registry is reported. The module stops cleanly, joins the threads it did create, and returns an errno value.
- **Programming errors:** an unlock that fails, or destroying a busy mutex, cannot happen in a correct program. `TS_PT_CHECK` aborts with file and line, and does not use the logger, which may be the failing component.
- **Self-checks:** each report contains `[PASS]/[FAIL]` lines. `threadsync run` exits with status 1 when any self-check fails.
