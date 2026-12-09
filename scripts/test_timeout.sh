# Shared by both test runners. Each command has a hard deadline.
run_timed() {
    limit=$1
    shift
    if command -v timeout >/dev/null 2>&1; then
        timeout -s KILL "$limit" "$@"
        return $?
    fi
    "$@" < /dev/null &
    child=$!
    (
        # Short sleeps bound the lifetime of the last sleep after teardown.
        remaining=$limit
        while [ "$remaining" -gt 0 ]; do
            sleep 1
            remaining=$((remaining - 1))
        done
        kill -KILL "$child" 2>/dev/null
    ) &
    timer=$!
    wait "$child"
    result=$?
    kill "$timer" 2>/dev/null
    wait "$timer" 2>/dev/null
    return "$result"
}
