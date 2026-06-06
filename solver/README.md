# C++ gRPC solver service

Wraps OR-Tools CP-SAT in a single stateless RPC. Wire format is OR-Tools' own `CpModelProto`/`CpSolverResponse`; no domain types cross this boundary.

> **Operating the published image?** See [`IMAGE.md`](IMAGE.md) — K8s/Cloud Run probe manifests, lifecycle/signal behavior, security posture, and resource sizing. The environment-variable reference and design overview live in the [top-level README](../README.md). This README focuses on building and contributing.

## Build

```bash
git clone https://github.com/btc/ortools-grpc-solver.git
cd ortools-grpc-solver
make solver-image
# or directly:
docker build --platform=linux/amd64 -f solver/Dockerfile -t ortools-grpc-solver:dev .
```

First build: 30–45 min on Apple Silicon (compiles gRPC from source under Rosetta, links OR-Tools). Cached rebuilds take under a minute.

## Smoke test

```bash
make solver-smoke
# or manually:
docker run --rm -d --name solver-test -p 50051:50051 ortools-grpc-solver:dev
grpcurl -plaintext -d '{"model": {}, "params": {"random_seed": 0, "num_search_workers": 1}}' \
  localhost:50051 solver.v1.CpSatSolver/Solve
docker stop solver-test
```

## Version alignment

The Ubuntu base and OR-Tools release must match. See `ORTOOLS_TAG`, `ORTOOLS_BUILD`, and `UBUNTU_VERSION` build args in `Dockerfile`. OR-Tools asset filenames use the full build suffix (e.g. `v9.15.6755`) while the GitHub release tag uses the short form (e.g. `v9.15`) — the split ARGs handle this asymmetry.

gRPC is not shipped with OR-Tools' prebuilt binary release, so `CMakeLists.txt` pulls gRPC via CMake `FetchContent` at a version matched to OR-Tools' bundled protobuf (v33.1.0). The `gRPC_*_PROVIDER = "package"` flags make gRPC reuse OR-Tools' bundled protobuf/absl/zlib/openssl instead of vendoring its own copies.
