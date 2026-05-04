#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
source "${SCRIPT_DIR}/lib.sh"

# (i) Non-root USER baked into the image.
USER_FIELD=$(docker inspect --format='{{.Config.User}}' "$IMAGE")
test "$USER_FIELD" = "solver" \
  || { echo "FAIL: USER='$USER_FIELD', expected 'solver'" >&2; exit 1; }

# (ii) HEALTHCHECK declared on the image.
HEALTHCHECK_JSON=$(docker inspect --format='{{json .Config.Healthcheck}}' "$IMAGE")
test "$HEALTHCHECK_JSON" != "null" \
  || { echo "FAIL: no HEALTHCHECK on image" >&2; exit 1; }

# (iii) Dockerfile FROM lines are pinned by digest. Two stages → two pins.
DOCKERFILE="$(cd "${SCRIPT_DIR}/.." && pwd)/Dockerfile"
PIN_COUNT=$(grep -cE '^FROM ubuntu@sha256:' "$DOCKERFILE")
test "$PIN_COUNT" -eq 2 \
  || { echo "FAIL: expected 2 'FROM ubuntu@sha256:' lines, found $PIN_COUNT" >&2; exit 1; }

echo "✔ 02_hardening passed"
