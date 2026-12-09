CC = cc
CURSES_LIBS = -lcurses
RT_LIBS = -lrt
BASE = -std=c11 -Wall -Wextra -Wpedantic -pthread -D_POSIX_C_SOURCE=200809L -D_NETBSD_SOURCE -Iinclude $(CPPFLAGS) $(CFLAGS) $(EXTRA_CFLAGS)
LIBS = $(LDFLAGS) $(RT_LIBS) -lm -pthread $(LDLIBS)
SRC = src/application/task_manager.c \
    src/application/task_shell.c \
    src/benchmark/benchmark.c \
    src/core/logger.c \
    src/core/modules.c \
    src/core/options.c \
    src/core/report.c \
    src/core/runtime.c \
    src/demos/parallel_compute.c \
    src/demos/race_condition.c \
    src/demos/race_unsafe.c \
    src/demos/thread_manager.c \
    src/monitor/monitor.c \
    src/monitor/sysinfo.c \
    src/synchronization/condition_demo.c \
    src/synchronization/deadlock.c \
    src/synchronization/lock_order.c \
    src/synchronization/mutex_demo.c \
    src/synchronization/producer_consumer.c \
    src/synchronization/reader_writer.c \
    src/synchronization/semaphore_demo.c \
    src/synchronization/sync_utils.c \
    src/thread_pool/pool_demo.c \
    src/thread_pool/task_queue.c \
    src/thread_pool/thread_pool.c \
    src/ui/cli.c \
    src/ui/tui.c \
    src/utils/circular_queue.c \
    src/utils/platform.c \
    src/utils/strutil.c \
    src/utils/workloads.c
HEADERS = include/benchmark.h \
    include/circular_queue.h \
    include/cli.h \
    include/common.h \
    include/condition_demo.h \
    include/config.h \
    include/deadlock.h \
    include/lock_order.h \
    include/logger.h \
    include/modules.h \
    include/monitor.h \
    include/mutex_demo.h \
    include/options.h \
    include/parallel_compute.h \
    include/platform.h \
    include/pool_demo.h \
    include/producer_consumer.h \
    include/race_condition.h \
    include/reader_writer.h \
    include/report.h \
    include/runtime.h \
    include/semaphore_demo.h \
    include/sync_utils.h \
    include/sysinfo.h \
    include/task_manager.h \
    include/task_queue.h \
    include/task_shell.h \
    include/thread_manager.h \
    include/thread_pool.h \
    include/tui.h \
    include/workloads.h
TESTS = tests/test_application \
    tests/test_synchronization \
    tests/test_task_queue \
    tests/test_thread_manager \
    tests/test_thread_pool

OBJ = $(SRC:.c=.o)
all: threadsync

# Keep artifacts from a different compiler or flag set out of incremental builds.
.build-options: FORCE
	@echo "$(CC) $(BASE) $(LIBS) $(CURSES_LIBS)" > .build-options.tmp
	@sh -c 'if cmp -s .build-options.tmp .build-options; then rm -f .build-options.tmp; else mv .build-options.tmp .build-options; fi'
FORCE:

.c.o:
	$(CC) $(BASE) -O2 -c $< -o $@

$(OBJ) src/main.o: $(HEADERS) .build-options Makefile

threadsync: $(OBJ) src/main.o
	$(CC) -o $@ $(OBJ) src/main.o $(CURSES_LIBS) $(LIBS)

run: threadsync
	./threadsync

cli: threadsync-cli
threadsync-cli: $(SRC) src/main.c $(HEADERS) .build-options Makefile
	$(CC) $(BASE) -O2 -DTS_NO_CURSES -o $@ $(SRC) src/main.c $(LIBS)

debug: threadsync-debug
threadsync-debug: $(SRC) src/main.c $(HEADERS) .build-options Makefile
	$(CC) $(BASE) -O0 -g -DTS_DEBUG_BUILD -o $@ $(SRC) src/main.c $(CURSES_LIBS) $(LIBS)

FAULT_OBJ = tests/fault_deadlock.o tests/fault_pool.o tests/fault_compute.o
TEST_LIB = tests/libthreadsync.a
tests: $(TESTS) tests/test_creation_failures

$(TEST_LIB): $(OBJ)
	$(AR) rcs $@ $(OBJ)

$(FAULT_OBJ): .build-options Makefile
FAULT_FLAGS = -include tests/fail_create.h
tests/fault_deadlock.o: src/synchronization/deadlock.c $(HEADERS) tests/fail_create.h
	$(CC) $(BASE) $(FAULT_FLAGS) -c src/synchronization/deadlock.c -o $@
tests/fault_pool.o: src/thread_pool/thread_pool.c $(HEADERS) tests/fail_create.h
	$(CC) $(BASE) $(FAULT_FLAGS) -c src/thread_pool/thread_pool.c -o $@
tests/fault_compute.o: src/demos/parallel_compute.c $(HEADERS) tests/fail_create.h
	$(CC) $(BASE) $(FAULT_FLAGS) -c src/demos/parallel_compute.c -o $@
tests/test_creation_failures: tests/test_creation_failures.c tests/test_framework.h $(FAULT_OBJ) $(TEST_LIB)
	$(CC) $(BASE) -o $@ $@.c $(FAULT_OBJ) $(TEST_LIB) $(CURSES_LIBS) $(LIBS)

$(TESTS): $(OBJ) $(HEADERS) tests/test_framework.h
	$(CC) $(BASE) -O2 -o $@ $@.c $(OBJ) $(CURSES_LIBS) $(LIBS)
tests/test_application: tests/test_application.c
tests/test_synchronization: tests/test_synchronization.c
tests/test_task_queue: tests/test_task_queue.c
tests/test_thread_manager: tests/test_thread_manager.c
tests/test_thread_pool: tests/test_thread_pool.c

test: all tests
	sh scripts/run_tests.sh
benchmark: all
	./threadsync benchmark --quick
clean:
	rm -f .build-options .build-options.tmp $(OBJ) $(FAULT_OBJ) $(TEST_LIB) tests/test_creation_failures src/main.o threadsync threadsync-cli threadsync-debug $(TESTS)
	rm -f threadsync.exe threadsync-cli.exe threadsync-debug.exe tests/test_*.exe
distclean: clean
	rm -f logs/threadsync.log* results/*.csv results/stress_*.txt results/report_*.txt tests/test_results.log
help:
	@echo "all run cli debug tests test benchmark clean distclean help"
	@echo "CC=$(CC) CURSES_LIBS=$(CURSES_LIBS) RT_LIBS=$(RT_LIBS)"
.PHONY: FORCE all run cli debug tests test benchmark clean distclean help
