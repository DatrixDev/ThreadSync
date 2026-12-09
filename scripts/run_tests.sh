#!/bin/sh
#
# run_tests.sh - run every automated test of ThreadSync (POSIX sh).
#
#   sh scripts/run_tests.sh          unit tests + CLI smoke tests
#   sh scripts/run_tests.sh --unit   unit tests only
#
# Called by `make test` after the binaries are built. Each line prints PASS or
# FAIL; full output goes to tests/test_results.log. Every command runs under a
# time limit (timeout(1) when available, plus the watchdog thread inside each
# unit-test binary), so a deadlock can never hang the test run.
# Exit status: 0 when everything passed, 1 otherwise.

cd "$(dirname "$0")/.." || exit 2
mkdir -p logs results tests

LOG=tests/test_results.log
: > "$LOG"
PASS=0
FAIL=0
SKIP=0

EXE=""
if [ ! -f ./threadsync ] && [ -f ./threadsync.exe ]; then
    EXE=".exe"   # development host (MinGW) only
fi
PROG="./threadsync$EXE"

. ./scripts/test_timeout.sh

# run_expect <expected-exit> <seconds> <description> <command...>
run_expect() {
    expected=$1
    secs=$2
    desc=$3
    shift 3
    printf '%-62s ' "$desc"
    {
        echo "===================================================================="
        echo "== $desc"
        echo "== command: $*"
    } >> "$LOG"
    run_timed "$secs" "$@" < /dev/null >> "$LOG" 2>&1
    rc=$?
    echo "== exit status: $rc (expected $expected)" >> "$LOG"
    if [ "$rc" -eq "$expected" ]; then
        echo "PASS"
        PASS=$((PASS + 1))
    elif [ "$rc" -eq 124 ]; then
        echo "FAIL (timeout after ${secs}s)"
        FAIL=$((FAIL + 1))
    else
        echo "FAIL (exit $rc, expected $expected)"
        FAIL=$((FAIL + 1))
    fi
}

echo "ThreadSync test run - $(date)"
echo "System: $(uname -s 2>/dev/null) $(uname -r 2>/dev/null) $(uname -m 2>/dev/null)"
echo "Detailed output: $LOG"
echo

echo "== Unit tests"
for t in test_thread_manager test_task_queue test_thread_pool test_synchronization \
         test_application test_creation_failures; do
    if [ -f "tests/$t$EXE" ]; then
        run_expect 0 300 "unit: $t" "./tests/$t$EXE"
    else
        printf '%-62s %s\n' "unit: $t" "SKIP (not built: run 'make tests')"
        SKIP=$((SKIP + 1))
    fi
done

if [ "$1" != "--unit" ]; then
    if [ ! -f "$PROG" ]; then
        echo "$PROG not built: run 'make' first"
        exit 1
    fi
    echo
    echo "== CLI smoke tests (each module, small parameters)"
    run_expect 0 60  "1  threads"            $PROG run threads --threads 4 --iterations 10000 --delay 0
    run_expect 0 60  "2  compute primes"     $PROG run compute --workload primes --size 60000 --threads 4 --runs 1
    run_expect 0 60  "2  compute sum static" $PROG run compute --workload sum --size 500000 --threads 3 --runs 1 --schedule static
    run_expect 0 60  "3  race compare"       $PROG run race --mode compare --threads 4 --iterations 20000
    run_expect 0 60  "3  race inventory"     $PROG run race --scenario inventory --mode mutex --iterations 5000
    run_expect 0 60  "4  mutex compare"      $PROG run mutex --threads 4 --iterations 30 --hold_us 200 --think_us 100
    run_expect 0 60  "5  semaphore"          $PROG run semaphore --threads 6 --resources 2 --rounds 2 --hold_ms 5 --think_ms 2
    run_expect 0 60  "6  condition variable" $PROG run condvar --waiters 3 --signals 4 --timeout_ms 100 --false_wakeups 2 --delay 5
    run_expect 0 60  "7  prodcons condvar"   $PROG run prodcons --items 500 --produce_us 0 --consume_us 0 --sync condvar
    run_expect 0 60  "7  prodcons semaphore" $PROG run prodcons --items 500 --produce_us 0 --consume_us 0 --sync semaphore
    run_expect 0 60  "8  reader-writer"      $PROG run rwlock --ops 10 --read_us 500 --write_us 800 --think_us 200
    run_expect 0 60  "9  deadlock detect"    $PROG run deadlock --strategy detect --hold_ms 30
    run_expect 0 60  "9  deadlock ordering"  $PROG run deadlock --strategy ordering --hold_ms 20
    run_expect 0 60  "9  deadlock trylock"   $PROG run deadlock --strategy trylock --hold_ms 20
    run_expect 0 60  "9  deadlock timeout"   $PROG run deadlock --strategy timeout --hold_ms 20 --timeout_ms 50
    case "$(uname -s)" in
        MSYS*|MINGW*) echo "9  deadlock process   SKIP (Windows executable lacks fork)"
                      SKIP=$((SKIP + 1)) ;;
        *) run_expect 0 60 "9  deadlock process" $PROG run deadlock --strategy process --hold_ms 50 --watchdog_ms 500 ;;
    esac
    run_expect 0 60  "10 thread pool"        $PROG run pool --tasks 60 --scale 1
    run_expect 0 120 "11 task system demo"   $PROG run tasks --demo_tasks 20
    run_expect 0 120 "11 task shell script"  $PROG tasks --workers 3 --script examples/tasks_demo.txt
    run_expect 0 300 "12 benchmark (quick)"  $PROG benchmark --quick --runs 1 --threads 1,2 --no-csv
    run_expect 0 60  "13 system information" $PROG sysinfo
    run_expect 0 60  "14 logs"               $PROG logs --lines 10

    echo
    echo "== Error handling (invalid input must be rejected with exit 2)"
    run_expect 2 30 "unknown module"           $PROG run no-such-module
    run_expect 2 30 "out-of-range parameter"   $PROG run race --threads 1
    run_expect 2 30 "unknown parameter"        $PROG run mutex --bogus 3
    run_expect 2 30 "unknown global option"    $PROG --bogus
    run_expect 2 30 "invalid benchmark list"   $PROG benchmark --threads 1,x
    run_expect 0 30 "help and list"            $PROG list
fi

echo
echo "Summary: $PASS passed, $FAIL failed, $SKIP skipped"
[ "$FAIL" -eq 0 ]
