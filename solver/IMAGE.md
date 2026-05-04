# jnana-solver

A stateless gRPC service that wraps Google OR-Tools CP-SAT, exposing one RPC: `solver.v1.CpSatSolver/Solve`. The wire format is OR-Tools' own `CpModelProto` request and `CpSolverResponse` response — no domain-specific types cross the boundary, so any gRPC client speaking that proto can use this image.

Proto definition: <https://github.com/btc/jnana/blob/main/pb/solver/v1/solver.proto>

## Pulling the image

> **Registry**: TBD (placeholder until publishing decision is made — see the project README).

**Architecture:** `linux/amd64` only. OR-Tools' prebuilt binaries do not ship arm64 for Ubuntu 22.04, so the image is amd64-only. On Apple Silicon, run via Rosetta 2 (`docker run --platform=linux/amd64 ...`).

## Quickstart

```bash
docker run -p 50051:50051 <REGISTRY>/jnana-solver:<TAG>

# In another terminal:
grpcurl -plaintext -d '{"model":{},"params":{"num_search_workers":1}}' \
  localhost:50051 solver.v1.CpSatSolver/Solve
```

The empty-model request returns `OPTIMAL` immediately. Replace with a real `CpModelProto` payload.

## Configuration

All knobs are environment variables read once at startup. Out-of-range or unparseable values are clamped/defaulted with a stderr warning rather than aborting startup (so a typo'd Helm value doesn't crashloop replicas).

| Variable | Default | Range | Purpose |
|---|---|---|---|
| `SOLVER_PORT` | `50051` | 1–65535 | gRPC listen port |
| `SOLVER_SHUTDOWN_GRACE_SECONDS` | `30` | `[0, 600]` | Total time `Shutdown()` blocks. In-flight RPCs not done by then are cancelled (client sees `CANCELLED`). |
| `SOLVER_SHUTDOWN_CANCEL_HEADROOM_SECONDS` | `5` | `[0, GRACE]` | Last-N-seconds wrap-up window. CP-SAT external-Boolean cancel is fired this many seconds before the grace deadline so solves can return their best incumbent. Raise if you observe truncated solves on shutdown. |
| `SOLVER_CANCEL_POLL_MS` | `100` | `[10, 60000]` | Watcher-thread poll cadence. **Note:** also adds this much tail latency to every Solve's happy-path return. Tune below 100 ms only if you really need faster cancel response. |
| `SOLVER_MAX_RECV_BYTES` | `67108864` (64 MiB) | 1 MiB – 1 GiB | gRPC server max receive size. Default gRPC limit is 4 MiB, too small for non-trivial CP models. |
| `SOLVER_MAX_SEND_BYTES` | `67108864` (64 MiB) | 1 MiB – 1 GiB | gRPC server max send size. |
| `SOLVER_KEEPALIVE_TIME_MS` | `60000` (60 s) | ≥ 30000 | HTTP/2 PING interval to keep idle connections alive through Cloud Run's idle LB timeout. Lower bound 30 s prevents tripping client-side `MIN_RECV_PING_INTERVAL_WITHOUT_DATA_MS`. |
| `SOLVER_KEEPALIVE_TIMEOUT_MS` | `20000` (20 s) | ≥ 1000 | How long to wait for a PING ack before considering the connection dead. |
| `SOLVER_ENABLE_REFLECTION` | `true` | bool | When `false`, gRPC reflection is not registered, so peers cannot enumerate the proto schema. See **Security** below. |

## Health checks

The image always serves `grpc.health.v1.Health/Check`. Probe it:

```bash
grpcurl -plaintext localhost:50051 grpc.health.v1.Health/Check
# {"status": "SERVING"}
```

The image also includes a `--health-check` sub-mode used by the Dockerfile `HEALTHCHECK`:

```bash
# From inside the container:
/app/solver --health-check && echo healthy
```

### Kubernetes probes

Requires Kubernetes ≥ 1.27 (`grpc:` field is GA there; ≥ 1.24 with the `GRPCContainerProbe` feature gate enabled for beta). On older clusters use `exec` with the [grpc_health_probe binary](https://github.com/grpc-ecosystem/grpc-health-probe).

```yaml
spec:
  # Must exceed SOLVER_SHUTDOWN_GRACE_SECONDS (default 30) by ≥ 5 s
  # so kubelet's SIGKILL doesn't preempt the staged shutdown.
  terminationGracePeriodSeconds: 35
  containers:
  - name: solver
    image: <REGISTRY>/jnana-solver:<TAG>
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
  name: jnana-solver
spec:
  template:
    metadata:
      annotations:
        run.googleapis.com/execution-environment: gen2
        # Container shutdown grace; pair with SOLVER_SHUTDOWN_GRACE_SECONDS.
        run.googleapis.com/container-grace-period: "35s"
    spec:
      containers:
      - image: <REGISTRY>/jnana-solver:<TAG>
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

Image tag = OR-Tools version + service rev (e.g. `9.15.6755-r1`). Breaking changes documented in CHANGELOG.
