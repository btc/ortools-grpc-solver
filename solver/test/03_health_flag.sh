#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
source "${SCRIPT_DIR}/lib.sh"

CONTAINER="solver-hp-$$"
PORT=$(random_port)
trap 'docker rm -f "$CONTAINER" >/dev/null 2>&1 || true' EXIT

docker run -d --name="$CONTAINER" -p "${PORT}:50051" "$IMAGE" >/dev/null
wait_for_health "$CONTAINER" "$PORT"

# /app/solver --health-check inside the running container should exit 0.
docker exec "$CONTAINER" /app/solver --health-check
echo "✔ 03_health_flag passed"
