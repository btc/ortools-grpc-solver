#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
source "${SCRIPT_DIR}/lib.sh"

CONTAINER="solver-dl-$$"
PORT=$(random_port)
trap 'docker rm -f "$CONTAINER" >/dev/null 2>&1 || true' EXIT

docker run -d --name="$CONTAINER" -p "${PORT}:50051" "$IMAGE" >/dev/null
wait_for_health "$CONTAINER" "$PORT"

# Send a hard-model Solve with a 0.5s gRPC deadline. The server must
# translate this into max_time_in_seconds and either return a non-optimal
# response within ~0.7s or return DEADLINE_EXCEEDED.
T0=$(now_ms)        # portable; see lib.sh — BSD date doesn't support %N
GRPC_EXIT=0
grpcurl -plaintext -max-time 0.5 -d @ \
  "localhost:${PORT}" solver.v1.CpSatSolver/Solve \
  < "${SCRIPT_DIR}/fixtures/hard_model.json" \
  > /tmp/dl_stdout.$$ 2> /tmp/dl_stderr.$$ \
  || GRPC_EXIT=$?
T1=$(now_ms)
ELAPSED_MS=$((T1 - T0))

# (i) wall-clock ≤ 1500ms. The 0.5s gRPC deadline is the load-bearing
#     check; we just want to catch the "client gave up but server is still
#     running 30s later" failure mode. Generous budget for slow CI hosts
#     (cold Docker, multi-MB JSON parse, dynamic loader for OR-Tools).
test "$ELAPSED_MS" -le 1500 \
  || { echo "FAIL: elapsed ${ELAPSED_MS}ms, want ≤ 1500ms" >&2; exit 1; }

# (ii) Either OK (with a non-optimal incumbent) or DEADLINE_EXCEEDED.
#      The point is to prove the server respected the deadline, not just
#      that grpcurl gave up locally — that's verified by (iii).
if [ "$GRPC_EXIT" -ne 0 ]; then
  grep -qiE "deadline ?exceeded|cancell?ed" /tmp/dl_stderr.$$ || {
    echo "FAIL: unexpected error, exit=$GRPC_EXIT, stderr:" >&2
    cat /tmp/dl_stderr.$$ >&2
    exit 1
  }
fi

# (iii) The server MUST log 'deadline set to <n>s' — proves the deadline
#       header arrived, not just that grpcurl killed the local process.
docker logs "$CONTAINER" 2>&1 | grep -q "solver: deadline set to" \
  || { echo "FAIL: server did not log deadline propagation" >&2;
       docker logs "$CONTAINER" >&2; exit 1; }

rm -f /tmp/dl_stdout.$$ /tmp/dl_stderr.$$
echo "✔ 05_deadline passed (elapsed=${ELAPSED_MS}ms)"
