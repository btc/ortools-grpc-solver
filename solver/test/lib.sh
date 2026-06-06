#!/usr/bin/env bash
# solver/test/lib.sh — sourced by 0[1-5]_*.sh.
#
# Conventions:
#  - Each test script does `source "$(dirname "$0")/lib.sh"` near the top.
#  - $IMAGE is the image tag tests use; defaults to ortools-grpc-solver:dev.

IMAGE="${SOLVER_IMAGE:-ortools-grpc-solver:dev}"

# Wait until grpc.health.v1.Health/Check on a container's published port
# returns SERVING. Args: $1 = container name, $2 = published host port.
# Times out after 30 seconds.
#
# grpcurl's default output format is "text" (not JSON), so the body line
# looks like `status: SERVING` (no quotes, no JSON-style colon-space).
# Match the unadorned "SERVING" token so this works regardless of
# grpcurl version / output format selection.
wait_for_health() {
  local container="$1"
  local port="$2"
  for i in $(seq 1 60); do
    if grpcurl -plaintext -max-time 1 \
         "localhost:${port}" grpc.health.v1.Health/Check 2>/dev/null \
         | grep -q "SERVING"; then
      return 0
    fi
    sleep 0.5
  done
  # 60 attempts × (sleep 0.5 + grpcurl up to 1s timeout) ≈ 30–90 s real wall.
  echo "FAIL: ${container} health probe never returned SERVING in 60 attempts (~30-90s)" >&2
  docker logs "${container}" >&2 || true
  return 1
}

# Portable millisecond timestamp (BSD `date` on macOS doesn't support %N).
# Used by 05_deadline.sh.
now_ms() {
  python3 -c 'import time; print(int(time.time()*1000))'
}

# Pick a random free local port for the test to publish on.
random_port() {
  # Fallback chain: shuf -> awk randomizer.
  if command -v shuf >/dev/null; then
    shuf -i 50100-50999 -n 1
  else
    awk 'BEGIN{srand(); print 50100 + int(rand()*900)}'
  fi
}
