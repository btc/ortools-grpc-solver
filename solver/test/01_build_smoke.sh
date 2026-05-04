#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
source "${SCRIPT_DIR}/lib.sh"

CONTAINER="solver-smoke-$$"
PORT=$(random_port)
trap 'docker rm -f "$CONTAINER" >/dev/null 2>&1 || true' EXIT

# 1. Image must exist (built by an earlier `make solver-image`).
docker image inspect "$IMAGE" >/dev/null

# 2. Container starts and listens.
docker run -d --name="$CONTAINER" -p "${PORT}:50051" "$IMAGE" >/dev/null
wait_for_health "$CONTAINER" "$PORT"

# 3. The startup log marker is present.
docker logs "$CONTAINER" 2>&1 | grep -q "solver: listening on 0.0.0.0:50051"

echo "✔ 01_build_smoke passed"
