# ortools-grpc-solver

A stateless gRPC service that wraps Google OR-Tools CP-SAT, exposing one RPC: `solver.v1.CpSatSolver/Solve`. The wire format is OR-Tools' own `CpModelProto` request and `CpSolverResponse` response — no domain-specific types cross the boundary, so any gRPC client speaking that proto can use this image.

Proto definition: <https://github.com/btc/ortools-grpc-solver/blob/main/pb/solver/v1/solver.proto>

> **New here?** Start with the [README](../README.md) — it covers the quickstart, the full environment-variable table, and the design rationale. This document is the operational deep-dive: registry/pull details, Kubernetes and Cloud Run probe manifests, lifecycle/signal behavior, security posture, and resource sizing.

## Pulling the image

> **Registry**: set your namespace at publish time — see the README's [Publishing](../README.md#publishing-maintainers) section.

**Architecture:** `linux/amd64` only. OR-Tools' prebuilt binaries do not ship arm64 for Ubuntu 22.04, so the image is amd64-only. On Apple Silicon, run via Rosetta 2 (`docker run --platform=linux/amd64 ...`).

## Configuration

All knobs are environment variables read once at startup; out-of-range values are clamped/defaulted with a stderr warning rather than aborting. The full table lives in the [README Configuration section](../README.md#configuration).

## Health checks

The image always serves `grpc.health.v1.Health/Check` and ships a `--health-check` sub-mode (used by the Dockerfile `HEALTHCHECK`). The production Kubernetes and Cloud Run probe manifests follow.

### Kubernetes probes

Requires Kubernetes ≥ 1.27 (`grpc:` field is GA there; ≥ 1.24 with the `GRPCContainerProbe` feature gate enabled for beta). On older clusters use `exec` with the [grpc_health_probe binary](https://github.com/grpc-ecosystem/grpc-health-probe).

```yaml
spec:
  # Must exceed SOLVER_SHUTDOWN_GRACE_SECONDS (default 30) by ≥ 5 s
  # so kubelet's SIGKILL doesn't preempt the staged shutdown.
  terminationGracePeriodSeconds: 35
  containers:
  - name: solver
    image: <REGISTRY>/ortools-grpc-solver:<TAG>
    ports:
    - name: grpc
      containerPort: 50051
    startupProbe:
      grpc: { port: 50051 }
      periodSeconds: 2
      failureThreshold: 15      # 30 s for OR-Tools libs to settle
    livenessProbe:
      grpc: { port: 50051 }
      periodSeconds: 10
      timeoutSeconds: 3
```

### Cloud Run probes (gen2)

Liveness probes require `--execution-environment=gen2`; gen1 supports startup probes only. The accurate manifest for `gcloud run services replace`:

```yaml
apiVersion: serving.knative.dev/v1
kind: Service
metadata:
  name: ortools-grpc-solver
spec:
  template:
    metadata:
      annotations:
        run.googleapis.com/execution-environment: gen2
        # Container shutdown grace; pair with SOLVER_SHUTDOWN_GRACE_SECONDS.
        run.googleapis.com/container-grace-period: "35s"
    spec:
      containers:
      - image: <REGISTRY>/ortools-grpc-solver:<TAG>
        ports:
        - name: h2c       # required so the LB speaks HTTP/2 cleartext
          containerPort: 50051
        startupProbe:
          grpc: { port: 50051 }
          periodSeconds: 2
          failureThreshold: 15
        livenessProbe:
          grpc: { port: 50051 }
          periodSeconds: 10
          timeoutSeconds: 3
```

Or set the grace period via the CLI: `gcloud beta run services update --shutdown-grace-period=35s` (the flag is in `gcloud beta` as of mid-2025; check `gcloud --help` for promotion to GA).

## Lifecycle and signals

On `SIGTERM`, the server stops accepting new RPCs immediately. In-flight solves run unsignalled for up to `GRACE - HEADROOM` seconds (the *drain window*), then continue running with their CP-SAT external-cancel signal set for up to `HEADROOM` more seconds, returning their best incumbent. Total shutdown completes within `GRACE` seconds; if all solves finish earlier, the process exits as soon as the last one returns (no held-open delay).

**Set your platform's grace period to `GRACE + 5` seconds** (the +5 is buffer for the platform's SIGKILL clock):
- Kubernetes: `terminationGracePeriodSeconds: 35`
- Cloud Run: `gcloud beta run services update --shutdown-grace-period=35s`
- Local Docker: `docker stop --time 35 <container>`

For faster local shutdown, `docker kill --signal=KILL <container>` is the documented escape hatch — the solver does not implement in-process signal escalation. Operators on K8s and Cloud Run get this automatically: the platform sends SIGKILL after the grace deadline expires.

**Client deadlines** are translated into CP-SAT's `max_time_in_seconds`, clamped at 1 hour for clock-skew safety. The solver will not exceed your deadline.

## Security

- Runs as **non-root UID 10001** (no shell, no home directory). Satisfies `runAsNonRoot: true` (K8s) and Cloud Run gen2 sandbox.
- **No TLS** — designed for private networks (intra-pod, intra-VPC, or behind a service mesh). If you must expose this publicly, terminate TLS at an envoy/ingress sidecar; do not modify the solver to do its own TLS.
- **No authentication on the RPC** — host accordingly.
- **gRPC reflection is enabled by default** for operator convenience (`grpcurl list`, `grpcurl describe`). If the solver is ever accessible outside a private network, set `SOLVER_ENABLE_REFLECTION=false` so peers cannot enumerate the proto schema. This is the lowest-cost recon vector and the one in-process hardening lever; pair it with TLS termination at envoy/ingress when fronting the solver publicly.

## Resource sizing

- A CP-SAT solve uses up to `params.num_search_workers` cores. The client owns this knob; size CPU requests/limits to match expected concurrency × workers-per-solve.
- Recommended starting point: `requests: 2 CPU / 1 Gi`, `limits: 4 CPU / 2 Gi`. Memory typically stays under 1 GiB for current problem sizes; OR-Tools' peak scales with `num_search_workers × model_size`.

## Versioning

Image tag = OR-Tools version + service rev (e.g. `9.15.6755-r1`). Breaking changes documented in the GitHub release notes.
