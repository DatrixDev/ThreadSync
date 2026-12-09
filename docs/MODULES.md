# ThreadSync – Modules

Each module can be run in three ways. They all use the same parameter table (`src/core/modules.c`):
- from the TUI menu;
- from the numbered text menu (`--cli`);
- non-interactively: `./threadsync run <number|name> [--param value ...]`.

`./threadsync help <module>` prints the exact limits and defaults. Each run ends with a report whose `[PASS]/[FAIL]` lines are computed from what actually happened.

---

## 1. Thread Creation and Management (`threads`)

**Files:** `src/demos/thread_manager.c`, `include/thread_manager.h`

**What happens**
- N worker threads are created with `pthread_create`. Each one computes `id · n(n+1)/2` in 10 visible steps.
- Each thread returns a `malloc`'d result through `pthread_join`. The main thread verifies every result.
- Every thread records the PID it sees; all must be equal, because threads share the process.
- **Detached thread:** a thread is started and `pthread_detach`ed. Since it cannot be joined, it reports completion through a reference-counted latch (mutex + condvar with a timed wait).
- **Thread vs process:**
  - A thread writes `999` into a shared variable, and main sees `999`.
  - A `fork()` child writes `999` and reports it through a pipe, while the parent still sees the old value: processes do not share memory.

**Life cycle shown:** NEW → RUNNING → FINISHED → JOINED (or FAILED if `pthread_create` fails). Creation failures are reported, and the threads already created are still joined.

**Parameters:** `--threads 1..64` (8), `--iterations` (2,000,000), `--delay ms` (40), `--detach yes|no`, `--process yes|no`.

**Self-checks:** all created threads joined; returned sums correct; same PID; no thread still active; detached thread finished; shared memory visible between threads; not visible between processes (when `fork` exists).

## 2. Single-thread vs Multi-thread (`compute`)

**Files:** `src/demos/parallel_compute.c`

**Workloads** (input generated before timing, deterministic seed):
- `sum`: sum of a generated `uint32_t` array;
- `primes`: count of primes up to N (uneven cost per number, which shows why dynamic scheduling helps);
- `blocks`: independent data blocks are generated and hashed.

**Versions:**
- the *single* version runs inline (`threads = 0`, no `pthread_create` at all);
- the *multi* version uses N threads, either **static** (equal contiguous chunks) or **dynamic** (threads grab chunks of `units/(threads·16)` from an atomic counter).

Thread creation and join time is included in the multi-thread measurement, because it is part of the real cost of going parallel.

**Reported:** mean/min/max per version; speedup = T₁/Tₙ; efficiency = speedup/N; items processed by each thread (load balance); whether the results are identical.

**Parameters:** `--workload sum|primes|blocks`, `--size`, `--threads`, `--runs`, `--schedule static|dynamic`, `--block_kb`.

## 3. Race Condition (`race`)

**Files:** `src/demos/race_condition.c`, `src/demos/race_unsafe.c`

**Scenarios:**
- `counter`: N threads × M increments of a shared counter;
- `inventory`: check-then-act stock decrement. Without synchronization more items are sold than exist (overselling);
- `bank`: deposits and withdrawals that should cancel out exactly.

**Modes:**
- `loadstore`: the read-modify-write is written as `atomic_load` + `atomic_store`. This is a **real race without undefined behaviour**: each access is atomic, but the pair is not, so updates are lost. `sched_yield()` inside the window (`--yield N`) makes the effect visible.
- `mutex`: the whole read-modify-write is a critical section.
- `atomic`: `atomic_fetch_add` or a compare-and-swap loop does it in one indivisible step.
- `compare` (default): runs loadstore, mutex and atomic one after another and shows a table.
- `unsafe`: the **isolated UB experiment**, counter scenario only. It is the classic plain `long long` data race and lives in its own file with a warning comment. It is never used unless explicitly selected, and its result can be anything.

**Self-checks:** the mutex and atomic versions must be exact. The load/store version is reported as `[WARN]` when updates are lost; that is the expected demonstration, not a failure.

## 4. Mutex (`mutex`)

**Files:** `src/synchronization/mutex_demo.c`

- The mutex is created with `pthread_mutexattr_settype(PTHREAD_MUTEX_ERRORCHECK)`, so misuse returns an error instead of undefined behaviour.
- Threads repeatedly enter a critical section that holds for `hold_us`, then think for `think_us` outside it.
- An atomic occupancy counter measures how many threads are inside at the same time. With a mutex it must never exceed 1.

**Modes:**
- `none`: no lock; the occupancy rises above 1;
- `lock`: `pthread_mutex_lock`;
- `trylock`: `pthread_mutex_trylock` with up to 50 attempts and a 100 µs back-off, then a fallback to `lock`;
- `compare`: all three in turn.

**Reported:** counter exact or not; maximum occupancy; overlap events; trylock failures; average and maximum wait time; per-thread entries. In the TUI the owner thread is CRITICAL and the others are WAITING.

## 5. Semaphore (`semaphore`)

**Files:** `src/synchronization/semaphore_demo.c`

- An unnamed POSIX semaphore (`sem_init(&s, 0, R)`) represents a pool of R identical resources. More threads than resources compete for them.
- Each use tries `sem_trywait` first and counts the immediate successes. Otherwise it blocks in `sem_wait` and counts the contended cases.
- Each thread takes a concrete slot from a small table protected by a mutex, and finally calls `sem_post`.
- **Gauges:** available units (`sem_getvalue`), active holders, waiting threads.

**Self-checks:** never more than R holders; a free slot always existed after `sem_wait` returned; every thread completed all its uses.

## 6. Condition Variable (`condvar`)

**Files:** `src/synchronization/condition_demo.c`

The condition variable is created with `pthread_condattr_setclock(CLOCK_MONOTONIC)` when supported, and falls back to `CLOCK_REALTIME` otherwise. The run has four phases:
1. **signal:** the main thread produces tickets. Each `pthread_cond_signal` wakes one waiter, which takes exactly one ticket.
2. **broadcast:** all waiters wait for a "start" flag. One `pthread_cond_broadcast` wakes them all, and the wake-up latency is measured.
3. **timeout:** waiter A uses `pthread_cond_timedwait` and nobody signals it, so it gets `ETIMEDOUT` after the requested time. Waiter B is signalled half-way and wakes before its deadline.
4. **spurious and false wakeups:** the main thread broadcasts several times while the predicate is still false. Waiters wake, re-check the predicate in the `while` loop and go back to sleep. The program checks that the predicate was true every time a wait returned to the caller.

**Self-checks:** tickets sent = taken; broadcast woke everyone; the timeout expired; signalled-before-deadline; predicate always true on exit; no phase error.

## 7. Producer–Consumer (`prodcons`)

**Files:** `src/synchronization/producer_consumer.c`, `src/utils/circular_queue.c`

- Producers create numbered items; consumers process them through a bounded circular buffer of size B.
- **`condvar` variant:** one mutex and two condition variables (`not_full`, `not_empty`), always waited on in `while` loops. Termination: when the producers are done, the consumers are woken by a broadcast.
- **`semaphore` variant:** semaphores `empty` (B) and `full` (0) plus a mutex for the indices. Termination: poison-pill items.
- An atomic `seen[]` array checks every item.
- **TUI:** the buffer is drawn cell by cell with the head (H) and tail (T) positions, together with fill, produced and consumed gauges.

**Self-checks:** produced = consumed = items; 0 lost; 0 duplicated; maximum fill ≤ B. Also reported: producer waits (buffer full), consumer waits (buffer empty), throughput.

## 8. Reader–Writer (`rwlock`)

**Files:** `src/synchronization/reader_writer.c`

- A shared "database" of records must always satisfy `records[i] == version`. A writer updates the records one by one and pauses in the middle, so a reader that is not excluded would see a mixed state.
- Readers use `pthread_rwlock_tryrdlock`, then `rdlock`; writers use `trywrlock`, then `wrlock`. The `compare` mode runs the same workload with a plain mutex.
- **Reported:** reads and writes; read and write contention; maximum number of concurrent readers (greater than 1 with the rwlock, exactly 1 with the mutex); waiting times; throughput.
- **No fairness claim:** whether readers or writers are preferred depends on the NetBSD libpthread implementation. The module only measures it.

**Self-checks:** 0 exclusion violations; 0 inconsistent reads; all writes applied.

## 9. Deadlock Detection and Prevention (`deadlock`)

**Files:** `src/synchronization/deadlock.c`

**Setup:** dining-philosophers. Thread Tᵢ needs resources Rᵢ and R₍ᵢ₊₁₎ mod n.

| Strategy | How | Coffman condition broken |
|---|---|---|
| `detect` | Every thread holds its left resource (barrier), so the circular wait is guaranteed. A watchdog scans the **wait-for graph** every 50 ms (DFS) and confirms the cycle on two scans. It chooses the victim (highest id in the cycle), and the victim **releases its own lock** and retries after a random back-off | no preemption (cooperatively) |
| `ordering` | always lock the lower-numbered resource first | circular wait |
| `trylock` | `pthread_mutex_trylock` for the second lock; on `EBUSY` release the first lock and back off | hold and wait |
| `timeout` | `pthread_mutex_timedlock` for the second lock; on `ETIMEDOUT` release and back off | hold and wait |
| `process` | a **real** deadlock (two threads, opposite order, plain `pthread_mutex_lock`) inside a child process started with `fork` + `exec`. The parent reads its output with `poll()` and kills it with `SIGKILL` after `--watchdog_ms` | demonstrates a real deadlock safely |

**Guarantees:** the main program never hangs; every mutex is unlocked by its owner; `pthread_cancel` is never used; all threads are joined.

**Reported:** cycle text (e.g. `T1 -(R2)-> T2 -(R3)-> T3 -(R1)-> T1`), detection time, victims, retries, timeouts, rounds completed, and the Coffman conditions.

## 10. Thread Pool (`pool`)

**Files:** `src/thread_pool/task_queue.c`, `thread_pool.c`, `pool_demo.c`

- A fixed number of workers consume a bounded queue (mutex + `not_full`/`not_empty`).
- **Submission:**
  - blocking: back-pressure when the queue is full;
  - non-blocking: `EAGAIN` is returned and the demo retries.
- `pool_wait_idle` has a timeout. `pool_shutdown` is either GRACEFUL (drain) or IMMEDIATE (discard queued tasks through a callback); a running task always finishes. `pool_destroy` runs only after every worker has been joined.
- **Demo:** prime, sum and checksum tasks write into their own slot and bump an atomic execution counter. After the pool is destroyed, each result is recomputed sequentially.

**Self-checks:** no task lost, none executed twice, every result correct, the queue never exceeded its capacity.

## 11. Concurrent Task Processing System (`tasks`)

**Files:** `src/application/task_manager.c`, `task_shell.c`

**Task types:**

| Type | Parameters | Result |
|---|---|---|
| `prime` | lo hi | number of primes in [lo, hi] |
| `sum` | count [seed] | sum of a generated data set |
| `text` | "text" | words, characters, letters, longest word, top letters |
| `file` | path | lines, words, bytes (I/O-bound, limited by a semaphore) |
| `checksum` | path | CRC-32 of the file (I/O-bound, limited by a semaphore) |
| `block` | bytes [seed] | FNV-1a hash, min/max/mean of a generated block |

**Task record:** id, type, parameters, status, worker id, submit/queued/start/end timestamps, queue wait, execution time, result value and text, error message.

**Statuses:** PENDING → QUEUED → RUNNING → COMPLETED or FAILED, plus CANCELLED for tasks that had not started.

**Synchronization actually used:**

| Mechanism | Why |
|---|---|
| `pthread_rwlock` | task registry: list/show/statistics are frequent readers, state transitions are short writes |
| mutex + condvar | intake FIFO: the dispatcher sleeps until a task is submitted |
| bounded queue (thread pool) | producer–consumer with back-pressure: the dispatcher blocks when workers are saturated |
| mutex + condvar | statistics and the "all tasks finished" condition (`wait`) |
| POSIX semaphore | at most `io_limit` concurrent file tasks, even when more workers are idle |
| lock ordering | registry (10) → stats (20), verified at run time |

**Shell commands:** `submit`, `batch`, `list`, `show`, `cancel <id>|all`, `stats`, `workers`, `wait`, `sleep`, `help`, `quit`. See the [User Guide](USER_GUIDE.md).

**Non-interactive run (`run tasks`):** a scripted session. It submits a mixed batch, a task on a missing file (which must end FAILED) and a text task, cancels two queued tasks, waits, and prints statistics.

## 12. Performance Benchmark (`benchmark`)

**Files:** `src/benchmark/benchmark.c`

| Suite | Variants | Verified against |
|---|---|---|
| compute | single (inline) vs multi-static / multi-dynamic for array sum and prime counting | the single-thread result |
| sync | unsynchronized single-thread loop vs mutex vs C11 atomic, N threads | exact final counter |
| pool | thread-per-task (create + join per task, waves of N) vs thread pool (whole life measured) | sum of task results |
| prodcons | condvar vs semaphore buffer, N/2 producers, N/2 consumers | `pc_run` self-check |

**Method:**
- One warm-up execution is followed by `runs` measured executions; mean, min, max and sample standard deviation are reported.
- Inputs are generated outside the timed region, and the visual monitor is disabled during measurement.
- **CSV columns:** `suite, variant, threads, workload, runs, mean_ms, min_ms, max_ms, stddev_ms, throughput, throughput_unit, speedup, efficiency, completed, failed, avg_wait_us, contention, verified, cpu_count`.
- No value is invented or adjusted.

## 13. System Information (`sysinfo`)

**Files:** `src/monitor/sysinfo.c`

- **Static facts:** version, compiler, build type, `uname`, CPU count, default thread stack size, and the POSIX feature macros.
- **Live checks:**
  - CLOCK_MONOTONIC never goes backwards, and its resolution is reported;
  - `pthread_cond_timedwait` returns `ETIMEDOUT` on the monotonic clock;
  - rwlock: two readers together, writer refused (`EBUSY`);
  - `pthread_mutex_timedlock` returns `ETIMEDOUT`;
  - an ERRORCHECK relock returns `EDEADLK`;
  - the cost of creating and joining 32 threads;
  - the unnamed semaphore self-test;
  - the log file is open.

## 14. View Logs (`logs`)

**Files:** `src/core/logger.c`

- **Logger:** a mutex-protected ring buffer of 1024 entries plus `logs/threadsync.log`, rotated at 4 MB. Each sink (memory, file, console) has its own level.
- **Entry fields:** wall-clock time, level, logical thread name (`Worker-03`, `Producer-01`, `T2`...), module, message. The message is formatted outside the lock.
- **Viewers:**
  - TUI: a live viewer with level filter and scrolling;
  - CLI: the most recent entries of the session, or the tail of the log file when the session has none.

See CODE_REVIEW_REPORT.md for current test results, lifecycle requirements and NetBSD verification status.
