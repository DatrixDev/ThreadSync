#!/bin/sh
#
# stress_test.sh - repeat the concurrency-sensitive modules many times to
# look for rare failures (lost updates in synchronized code, hangs, crashes).
#
#   sh examples/stress_test.sh [rounds]        (default 10 rounds)
#
# Every run must exit with status 0 (all self-checks passed). The script
# stops at the first failure and keeps that run's output in
# results/stress_failure.txt.

cd "$(dirname "$0")/.." || exit 2
. ./scripts/test_timeout.sh
ROUNDS=${1:-10}
case "$ROUNDS" in ""|*[!0-9]*) echo "expected positive round count"; exit 2;; esac
[ "$ROUNDS" -gt 0 ] || exit 2
PROG=./threadsync
[ -f "$PROG" ] || PROG=./threadsync.exe
[ -f "$PROG" ] || { echo "build the program first (make)"; exit 2; }
mkdir -p results

# generate a task script with many small tasks
SCRIPT=results/stress_tasks.txt
{
    echo "batch 500 mixed"
    echo "batch 300 sum"
    echo "batch 200 block"
    echo "wait 300000"
    echo "stats"
} > "$SCRIPT"

run() {
    if ! run_timed 360 "$@" < /dev/null > results/stress_last.txt 2>&1; then
        echo "FAILED: $*"
        cp results/stress_last.txt results/stress_failure.txt
        echo "output kept in results/stress_failure.txt"
        exit 1
    fi
}

i=1
while [ "$i" -le "$ROUNDS" ]; do
    printf 'round %d/%d ... ' "$i" "$ROUNDS"
    run $PROG run race --mode mutex --threads 16 --iterations 200000 --yield 0
    run $PROG run race --scenario inventory --mode atomic --threads 16 --iterations 20000
    run $PROG run mutex --mode trylock --threads 16 --iterations 200 --hold_us 50 --think_us 20
    run $PROG run prodcons --producers 8 --consumers 8 --buffer 4 --items 200000 \
        --produce_us 0 --consume_us 0 --sync semaphore
    run $PROG run rwlock --readers 16 --writers 4 --ops 200 --read_us 50 --write_us 80 --think_us 10
    run $PROG run deadlock --strategy detect --threads 5 --rounds 4 --hold_ms 10
    run $PROG run pool --workers 8 --queue 4 --tasks 5000 --scale 1 --nonblocking yes
    run $PROG tasks --workers 8 --queue 8 --io_limit 2 --script "$SCRIPT"
    if ! grep -q '^Final: 1000 submitted, 1000 completed, 0 failed, 0 cancelled' results/stress_last.txt; then
        cp results/stress_last.txt results/stress_failure.txt
        echo "incorrect task totals (see results/stress_failure.txt)"
        exit 1
    fi
    echo "ok"
    i=$((i + 1))
done
rm -f results/stress_last.txt
echo "all $ROUNDS rounds passed"
