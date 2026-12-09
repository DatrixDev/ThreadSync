#!/bin/sh
#
# check_netbsd_env.sh - verify that a NetBSD machine has everything needed to
# build and run ThreadSync, by compiling and running a tiny probe program
# that uses exactly the facilities the project uses.
#
#   sh scripts/check_netbsd_env.sh
#
# Nothing is installed or modified; the probe is built in a temporary
# directory that is removed afterwards.

cd "$(dirname "$0")/.." || exit 2
OK=0
BAD=0
pass() { echo "  [PASS] $*"; OK=$((OK + 1)); }
fail() { echo "  [FAIL] $*"; BAD=$((BAD + 1)); }
warn() { echo "  [WARN] $*"; }

CC=${CC:-gcc}

echo "ThreadSync environment check"
echo "== System"
OS=$(uname -s 2>/dev/null)
echo "  uname: $(uname -srm 2>/dev/null)"
if [ "$OS" = "NetBSD" ]; then
    pass "running on NetBSD $(uname -r)"
    case "$(uname -r)" in
        10.*) pass "NetBSD 10.x (project target: 10.1)" ;;
        *)    warn "project target is NetBSD 10.1, this is $(uname -r)" ;;
    esac
    NCPU=$(sysctl -n hw.ncpuonline 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null)
    echo "  online CPUs: ${NCPU:-unknown}"
else
    warn "this is $OS, not NetBSD: results below say nothing about NetBSD"
fi

echo "== Tools"
if command -v "$CC" >/dev/null 2>&1; then
    pass "compiler: $($CC --version 2>/dev/null | head -n 1)"
else
    fail "compiler '$CC' not found (set CC=...)"
fi
if command -v make >/dev/null 2>&1; then
    pass "make found: $(command -v make)"
else
    fail "make not found"
fi
[ -f /usr/include/curses.h ] && pass "/usr/include/curses.h present" \
                             || warn "/usr/include/curses.h not found (TUI needs curses; 'make cli' does not)"

echo "== Probe program (pthread, semaphore, rwlock, timed waits, clock, curses)"
TMP=$(mktemp -d) || exit 2
cat > "$TMP/probe.c" <<'EOF'
#include <curses.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static atomic_int counter;

static void *worker(void *arg)
{
    (void)arg;
    for (int i = 0; i < 100000; i++)
        atomic_fetch_add(&counter, 1);
    return NULL;
}

int main(void)
{
    int bad = 0;
    pthread_t t[4];
    int created = 0;
    while (created < 4 && pthread_create(&t[created], NULL, worker, NULL) == 0)
        created++;
    for (int i = 0; i < created; i++)
        pthread_join(t[i], NULL);
    printf("threads+atomics: %d (expect 400000)\n", atomic_load(&counter));
    if (atomic_load(&counter) != 400000) bad++;

    sem_t s;
    if (sem_init(&s, 0, 1) != 0) { perror("sem_init"); bad++; }
    else {
        int acquired;
        do { acquired = sem_wait(&s); } while (acquired < 0 && errno == EINTR);
        int empty = acquired == 0 && sem_trywait(&s) == -1 && errno == EAGAIN;
        printf("sem_trywait on 0: %s\n", empty ? "EAGAIN ok" : "unexpected");
        if (!empty || sem_post(&s) != 0) bad++;
        if (sem_destroy(&s) != 0) bad++;
    }

    pthread_condattr_t ca;
    pthread_cond_t cv;
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_condattr_init(&ca);
    int mono = pthread_condattr_setclock(&ca, CLOCK_MONOTONIC) == 0;
    pthread_cond_init(&cv, &ca);
    struct timespec ts;
    clock_gettime(mono ? CLOCK_MONOTONIC : CLOCK_REALTIME, &ts);
    ts.tv_nsec += 20000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&m);
    int rc = pthread_cond_timedwait(&cv, &m, &ts);
    pthread_mutex_unlock(&m);
    printf("condattr_setclock(MONOTONIC): %s, timedwait: %s\n", mono ? "yes" : "no",
           rc == ETIMEDOUT ? "ETIMEDOUT ok" : "unexpected");
    if (rc != ETIMEDOUT) bad++;

    pthread_cond_destroy(&cv);
    pthread_condattr_destroy(&ca);
    pthread_mutex_destroy(&m);

    pthread_rwlock_t rw;
    pthread_rwlock_init(&rw, NULL);
    pthread_rwlock_rdlock(&rw);
    rc = pthread_rwlock_trywrlock(&rw);
    printf("rwlock trywrlock while read-locked: %s\n", rc == EBUSY ? "EBUSY ok" : "unexpected");
    if (rc != EBUSY) bad++;
    pthread_rwlock_unlock(&rw);
    pthread_rwlock_destroy(&rw);

    /* curses: create a screen on /dev/null with the "dumb" terminal */
    FILE *null_out = fopen("/dev/null", "w");
    SCREEN *scr = null_out ? newterm("dumb", null_out, stdin) : NULL;
    printf("curses newterm(\"dumb\"): %s\n", scr ? "ok" : "failed (terminfo?)");
    if (scr) { endwin(); delscreen(scr); }
    else bad++;
    if (null_out) fclose(null_out);
    return bad == 0 ? 0 : 1;
}
EOF
if $CC -std=c11 -Wall -pthread -D_POSIX_C_SOURCE=200809L -D_NETBSD_SOURCE \
       -o "$TMP/probe" "$TMP/probe.c" -lcurses -lrt > "$TMP/build.log" 2>&1; then
    pass "probe compiled and linked with -pthread -lcurses -lrt"
    if "$TMP/probe" > "$TMP/run.log" 2>&1; then
        sed 's/^/        /' "$TMP/run.log"
        pass "probe ran correctly"
    else
        sed 's/^/        /' "$TMP/run.log"
        fail "probe reported a problem"
    fi
else
    sed 's/^/        /' "$TMP/build.log"
    fail "probe did not build (see messages above)"
fi
rm -rf "$TMP"

echo
echo "Result: $OK passed, $BAD failed"
[ "$BAD" -eq 0 ]
