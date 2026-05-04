#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
source "${SCRIPT_DIR}/lib.sh"

CONTAINER="solver-sig-$$"
PORT=$(random_port)
trap 'docker rm -f "$CONTAINER" >/dev/null 2>&1 || true' EXIT

# Default cfg: GRACE=30, HEADROOM=5 → drain=25.
docker run -d --name="$CONTAINER" -p "${PORT}:50051" "$IMAGE" >/dev/null
wait_for_health "$CONTAINER" "$PORT"

# Background a slow Solve. -max-time 60 sets a gRPC deadline well above the
# 30s grace so the deadline doesn't fire first.
grpcurl -plaintext -d @ -max-time 60 \
  "localhost:${PORT}" solver.v1.CpSatSolver/Solve \
  < "${SCRIPT_DIR}/fixtures/hard_model.json" \
  > /tmp/solve_stdout.$$ 2> /tmp/solve_stderr.$$ &
GRPCURL_PID=$!

# Wait until we observe the solve actually started, not just a fixed sleep.
# `solver: solve started` is emitted by the per-RPC handler at entry (added
# to the test contract — see Required log markers). 10s upper bound to fail
# fast on a misconfigured environment.
for _ in $(seq 1 100); do
  if docker logs "$CONTAINER" 2>&1 | grep -q "solver: solve started"; then
    break
  fi
  sleep 0.1
done
docker logs "$CONTAINER" 2>&1 | grep -q "solver: solve started" || {
  echo "FAIL: solve never started within 10s" >&2
  exit 1
}

# SIGTERM the container. --time 60 must exceed GRACE=30 by enough that
# docker doesn't SIGKILL before the staged shutdown completes.
# Same `set -e` capture pattern as the wait below: a non-zero docker stop
# exit (rare but possible — e.g., daemon timeout) must NOT abort the
# script before we get to the assertions.
DOCKER_EXIT=0
docker stop --time 60 "$CONTAINER" || DOCKER_EXIT=$?

# Wait for the backgrounded grpcurl. wait blocks until child exits;
# grpcurl will exit shortly after the server returns (or errors out).
# IMPORTANT: under `set -e`, `wait $PID` aborts the script if the child
# exited non-zero — but a non-zero grpcurl exit (DeadlineExceeded /
# Canceled) is one of our acceptable outcomes. Use `||` to capture the
# exit code without triggering `set -e`.
GRPCURL_EXIT=0
wait $GRPCURL_PID || GRPCURL_EXIT=$?

# Assertions:
# (i)  Container exited cleanly (docker stop returned 0).
test $DOCKER_EXIT -eq 0

# (ii) The in-flight RPC must NOT have died with a connection error —
#      that would indicate ungraceful shutdown. Acceptable outcomes:
#        - exit 0: server returned an incumbent (staged-shutdown ideal)
#        - non-zero with "DeadlineExceeded" or "Canceled" in stderr:
#          server returned a clean error code (e.g., CP-SAT was deep in
#          a propagation that didn't poll the external Boolean within
#          HEADROOM, so the grace deadline cancelled the RPC)
#      Permissive on the specific exit code because grpcurl's exit-code
#      mapping has changed across versions; we test the underlying
#      stderr message instead.
if [ $GRPCURL_EXIT -ne 0 ]; then
  # Permissive on spelling — gRPC implementations vary: "Canceled" (Go
  # convention, what grpcurl prints today), "CANCELLED" (canonical
  # grpc::StatusCode), "Cancelled" (some C++ printers). Same for
  # DeadlineExceeded variants.
  grep -qiE "deadline ?exceeded|cancell?ed" /tmp/solve_stderr.$$ || {
    echo "FAIL: ungraceful shutdown, exit=$GRPCURL_EXIT, stderr:" >&2
    cat /tmp/solve_stderr.$$ >&2
    exit 1
  }
fi

# (iii) Log markers present and in expected order.
#       "cancel signaled" only appears if the flipper fired — it MAY be
#       absent if all RPCs completed before the drain window expired.
LOGS=$(docker logs "$CONTAINER" 2>&1)
echo "$LOGS" | grep -q "solver: drain start"
echo "$LOGS" | grep -q "solver: shutdown complete"
# Order check: drain start must precede shutdown complete.
DRAIN_LINE=$(echo "$LOGS" | grep -n "solver: drain start" | head -1 | cut -d: -f1)
COMPLETE_LINE=$(echo "$LOGS" | grep -n "solver: shutdown complete" | head -1 | cut -d: -f1)
test "$DRAIN_LINE" -lt "$COMPLETE_LINE"

rm -f "/tmp/solve_stdout.$$" "/tmp/solve_stderr.$$"
echo "✔ 04_signals passed"
