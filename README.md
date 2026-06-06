# ortools-grpc-solver

A stateless gRPC service that wraps Google OR-Tools **CP-SAT** in a single RPC. The wire format is OR-Tools' own `CpModelProto` / `CpSolverResponse` — no domain-specific types cross the boundary, so **any gRPC client speaking that proto can use this image**.

- **One RPC:** `solver.v1.CpSatSolver/Solve` (proto: [`pb/solver/v1/solver.proto`](pb/solver/v1/solver.proto))
- **Built-in health check:** `grpc.health.v1.Health/Check`
- **Stateless:** request in, solution out; no disk, no session state.

> **Architecture: `linux/amd64` only.** OR-Tools ships no arm64 binaries for Ubuntu 22.04, so the image is amd64-only. On Apple Silicon, run it via Rosetta 2 (`docker run --platform=linux/amd64 …`).

## Quickstart

```bash
docker run --platform=linux/amd64 -p 50051:50051 <REGISTRY>/ortools-grpc-solver:<TAG>

# In another terminal — the empty model returns OPTIMAL immediately:
grpcurl -plaintext -d '{"model":{},"params":{"num_search_workers":1}}' \
  localhost:50051 solver.v1.CpSatSolver/Solve
```

Replace the empty `model` with a real `CpModelProto` payload to solve an actual problem.

## Configuration

All knobs are environment variables, read once at startup. Out-of-range or unparseable values are clamped/defaulted with a stderr warning rather than aborting startup (so a typo'd Helm value doesn't crashloop replicas).

| Variable | Default | Range | Purpose |
|---|---|---|---|
| `SOLVER_PORT` | `50051` | 1–65535 | gRPC listen port |
| `SOLVER_SHUTDOWN_GRACE_SECONDS` | `30` | `[0, 600]` | Total time `Shutdown()` blocks. In-flight RPCs not done by then are cancelled (client sees `CANCELLED`). |
| `SOLVER_SHUTDOWN_CANCEL_HEADROOM_SECONDS` | `5` | `[0, GRACE]` | Last-N-seconds wrap-up window. CP-SAT external-Boolean cancel fires this many seconds before the grace deadline so solves can return their best incumbent. |
| `SOLVER_CANCEL_POLL_MS` | `100` | `[10, 60000]` | Watcher-thread poll cadence. Also adds this much tail latency to every Solve's happy-path return. |
| `SOLVER_MAX_RECV_BYTES` | `67108864` (64 MiB) | 1 MiB – 1 GiB | gRPC server max receive size (default gRPC limit of 4 MiB is too small for non-trivial models). |
| `SOLVER_MAX_SEND_BYTES` | `67108864` (64 MiB) | 1 MiB – 1 GiB | gRPC server max send size. |
| `SOLVER_KEEPALIVE_TIME_MS` | `60000` (60 s) | ≥ 30000 | HTTP/2 PING interval to keep idle connections alive through Cloud Run's idle LB timeout. |
| `SOLVER_KEEPALIVE_TIMEOUT_MS` | `20000` (20 s) | ≥ 1000 | How long to wait for a PING ack before considering the connection dead. |
| `SOLVER_ENABLE_REFLECTION` | `true` | bool | When `false`, gRPC reflection is not registered, so peers cannot enumerate the proto schema. |

## Health checks

The image always serves the standard gRPC health service:

```bash
grpcurl -plaintext localhost:50051 grpc.health.v1.Health/Check
# status: SERVING
```

It also ships a `--health-check` sub-mode (used by the Dockerfile `HEALTHCHECK`):

```bash
/app/solver --health-check && echo healthy
```

For Kubernetes and Cloud Run probe manifests, see [`solver/IMAGE.md`](solver/IMAGE.md#health-checks).

## Design notes

- **Stateless, single RPC.** No session state; each `Solve` is independent.
- **OR-Tools-native wire format.** Request/response are OR-Tools' own `CpModelProto` / `CpSolverResponse`, so no domain types leak across the seam and any conforming gRPC client works.
- **gRPC built from source.** OR-Tools' prebuilt release doesn't bundle gRPC, so `CMakeLists.txt` fetches gRPC via CMake `FetchContent` at a version matched to OR-Tools' bundled protobuf, reusing OR-Tools' protobuf/abseil/zlib/openssl rather than vendoring duplicates.
- **amd64-only** (see above).
- **No TLS, no auth.** Designed for private networks; front it with an envoy/ingress sidecar for TLS if exposed publicly.
- **Staged graceful shutdown.** On `SIGTERM`, stops accepting new RPCs, drains in-flight solves, then fires CP-SAT's external cancel in the final headroom window so solves return their best incumbent. See [`solver/IMAGE.md`](solver/IMAGE.md#lifecycle-and-signals).
- **Non-root.** Runs as UID 10001 (no shell, no home directory).
- **Client deadlines** are translated to CP-SAT's `max_time_in_seconds` (clamped at 1 hour).
- **gRPC reflection on by default** for operator convenience; disable with `SOLVER_ENABLE_REFLECTION=false`.

## Build from source

See [`solver/README.md`](solver/README.md). In short:

```bash
make solver-image     # builds ortools-grpc-solver:dev and :test (amd64; ~30–45 min cold on Apple Silicon)
make solver-test      # runs the bash test suite (01–05) against the image
```

## Operating in production

See [`solver/IMAGE.md`](solver/IMAGE.md) — Kubernetes / Cloud Run manifests, lifecycle & signal behavior, security posture, and resource sizing.

## Publishing (maintainers)

The image is `linux/amd64` only, so publishing uses `docker buildx` with `--push`:

```bash
docker login <REGISTRY>
make publish REGISTRY=docker.io/youruser TAG=9.15.6755-r1
```

`make publish` requires a `docker buildx` builder with push capability (Docker Desktop's default builder, or `docker buildx create --use` on a bare host). Tag convention: `<ortools-build>-r<rev>` (e.g. `9.15.6755-r1`). Docker Hub renders this README as the image's overview page.

> CI is intentionally not included in this repo. Publish manually, or wire up your own workflow.

## License

Licensed under the Apache License 2.0 — see [`LICENSE`](LICENSE). Copyright 2026 Brian Tiger Chow.

The vendored OR-Tools protos under [`pb/ortools/`](pb/ortools/) are Google's, under their own Apache-2.0 license ([`pb/ortools/LICENSE`](pb/ortools/LICENSE)).
