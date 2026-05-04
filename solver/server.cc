#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include <algorithm>  // std::clamp in ReadInt
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <thread>

#include "grpcpp/grpcpp.h"
#include "grpcpp/health_check_service_interface.h"
#include "grpcpp/ext/proto_server_reflection_plugin.h"

#include "ortools/sat/cp_model.pb.h"
#include "ortools/sat/cp_model_solver.h"
#include "ortools/sat/sat_parameters.pb.h"
#include "ortools/util/time_limit.h"  // TimeLimit for RegisterSecondaryExternalBooleanAsLimit

#include "solver/v1/solver.grpc.pb.h"
#include "solver/v1/solver.pb.h"
#include "grpc/health/v1/health.grpc.pb.h"  // for HealthProbe (--health-check)

namespace operations_research::sat {

struct Config {
  int port;
  int grace_seconds;
  int headroom_seconds;
  int cancel_poll_ms;
  int max_recv_bytes;
  int max_send_bytes;
  int keepalive_time_ms;
  int keepalive_timeout_ms;
  bool enable_reflection;
};

Config LoadConfig();

namespace {

// File-scope flag set by the signal-handler thread when the drain window
// expires; per-RPC handlers wire it into CP-SAT's external Boolean limit.
std::atomic<bool> shutdown_requested{false};

// Parse helpers for LoadConfig. Both warn-and-default on bad input so a
// typo'd Helm value file doesn't crashloop replicas (see spec).

int ReadInt(const char* var, int default_value, int lo, int hi) {
  // Clamp the default itself — callers may pass a default that's outside
  // [lo, hi] when hi is dynamic (e.g., headroom's hi = grace_seconds, which
  // could be 0 with the static default of 5). Without this, an unset env
  // var slips past validation.
  const int default_clamped = std::clamp(default_value, lo, hi);
  const char* raw = std::getenv(var);
  if (!raw || !*raw) return default_clamped;
  char* end = nullptr;
  long parsed = std::strtol(raw, &end, 10);
  if (end == raw || *end != '\0') {
    std::cerr << "solver: " << var << "=" << raw
              << " unparseable, using default " << default_clamped << std::endl;
    return default_clamped;
  }
  if (parsed < lo) {
    std::cerr << "solver: " << var << "=" << parsed << " out of range ["
              << lo << "," << hi << "], using " << lo << std::endl;
    return lo;
  }
  if (parsed > hi) {
    std::cerr << "solver: " << var << "=" << parsed << " out of range ["
              << lo << "," << hi << "], using " << hi << std::endl;
    return hi;
  }
  return static_cast<int>(parsed);
}

bool ReadBool(const char* var, bool default_value) {
  const char* raw = std::getenv(var);
  if (!raw || !*raw) return default_value;
  std::string s(raw);
  if (s == "true" || s == "1" || s == "TRUE") return true;
  if (s == "false" || s == "0" || s == "FALSE") return false;
  std::cerr << "solver: " << var << "=" << raw
            << " unparseable, using default "
            << (default_value ? "true" : "false") << std::endl;
  return default_value;
}

int HealthProbe() {
  const char* port_env = std::getenv("SOLVER_PORT");
  const std::string port = port_env ? port_env : "50051";
  auto channel = grpc::CreateChannel("localhost:" + port,
                                      grpc::InsecureChannelCredentials());
  auto stub = grpc::health::v1::Health::NewStub(channel);
  grpc::ClientContext ctx;
  ctx.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(2));
  grpc::health::v1::HealthCheckRequest req;
  grpc::health::v1::HealthCheckResponse resp;
  auto status = stub->Check(&ctx, req, &resp);
  if (!status.ok()) return 1;
  return resp.status() == grpc::health::v1::HealthCheckResponse::SERVING ? 0 : 1;
}

void SignalHandlerLoop(grpc::Server* server, const Config& cfg) {
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGTERM);
  sigaddset(&set, SIGINT);
  // SIGPIPE is blocked process-wide via main()'s pthread_sigmask but we do
  // not act on it here.

  int sig = 0;
  sigwait(&set, &sig);  // blocks until first SIGTERM/SIGINT

  std::cerr << "solver: drain start grace=" << cfg.grace_seconds
            << "s headroom=" << cfg.headroom_seconds << "s" << std::endl;

  const auto drain = std::chrono::seconds(
      std::max<int>(0, cfg.grace_seconds - cfg.headroom_seconds));
  const auto grace = std::chrono::seconds(cfg.grace_seconds);

  // Interruptible cancel-flipper: 100ms poll loop on a stop atomic so it
  // exits within ~100ms of Shutdown() returning instead of hanging the
  // process for the full drain window when all RPCs finish early.
  // Captures `drain` by VALUE so the closure is independent of this
  // function's stack frame.
  std::atomic<bool> flipper_should_stop{false};
  std::thread flipper([drain, &flipper_should_stop]() {
    const auto poll = std::chrono::milliseconds(100);
    auto deadline = std::chrono::steady_clock::now() + drain;
    while (!flipper_should_stop.load() &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(poll);
    }
    if (!flipper_should_stop.load()) {
      std::cerr << "solver: cancel signaled" << std::endl;
      shutdown_requested.store(true);
    }
  });

  // Blocks until in-flight handlers return or grace deadline expires.
  // Stops accepting new RPCs immediately as a side effect.
  server->Shutdown(std::chrono::system_clock::now() + grace);

  // Shutdown returned: tell the flipper to stop sleeping. If it hasn't
  // already fired the cancel atomic, don't fire it now (no point — Shutdown
  // is already done). If it has fired, this is a no-op.
  flipper_should_stop.store(true);
  flipper.join();

  std::cerr << "solver: shutdown complete" << std::endl;
}

}  // namespace

Config LoadConfig() {
  Config cfg;
  cfg.port                  = ReadInt("SOLVER_PORT", 50051, 1, 65535);
  cfg.grace_seconds         = ReadInt("SOLVER_SHUTDOWN_GRACE_SECONDS", 30, 0, 600);
  // headroom's upper bound IS grace_seconds (per spec), so clamp directly
  // against it. Single warning if out-of-range, not the two-warning sequence
  // that would result from a `[0, 600]` first-pass + post-clamp.
  cfg.headroom_seconds      = ReadInt("SOLVER_SHUTDOWN_CANCEL_HEADROOM_SECONDS",
                                       5, 0, cfg.grace_seconds);
  cfg.cancel_poll_ms        = ReadInt("SOLVER_CANCEL_POLL_MS", 100, 10, 60000);
  cfg.max_recv_bytes        = ReadInt("SOLVER_MAX_RECV_BYTES",
                                       64 * 1024 * 1024,
                                       1 * 1024 * 1024,
                                       1024 * 1024 * 1024);
  cfg.max_send_bytes        = ReadInt("SOLVER_MAX_SEND_BYTES",
                                       64 * 1024 * 1024,
                                       1 * 1024 * 1024,
                                       1024 * 1024 * 1024);
  // Spec says keepalive upper bound is "∞"; we cap at 24 hours to keep
  // ReadInt's signature uniform. Practical operators won't set above 24h.
  cfg.keepalive_time_ms     = ReadInt("SOLVER_KEEPALIVE_TIME_MS",
                                       60000, 30000, 24 * 60 * 60 * 1000);
  cfg.keepalive_timeout_ms  = ReadInt("SOLVER_KEEPALIVE_TIMEOUT_MS",
                                       20000, 1000, 24 * 60 * 60 * 1000);
  cfg.enable_reflection     = ReadBool("SOLVER_ENABLE_REFLECTION", true);
  return cfg;
}

class CpSatSolverServiceImpl final : public solver::v1::CpSatSolver::Service {
 public:
  explicit CpSatSolverServiceImpl(const Config& cfg) : cfg_(cfg) {}

  grpc::Status Solve(grpc::ServerContext* ctx,
                     const solver::v1::SolveRequest* req,
                     solver::v1::SolveResponse* resp) override;

 private:
  Config cfg_;
};

grpc::Status CpSatSolverServiceImpl::Solve(grpc::ServerContext* ctx,
                                            const solver::v1::SolveRequest* req,
                                            solver::v1::SolveResponse* resp) {
  CpModelProto model = req->model();
  SatParameters params = req->params();
  if (params.num_search_workers() < 1) params.set_num_search_workers(1);

  // ── Deadline translation (primary safety belt) ────────────────────────
  // gRPC's deadline is system_clock-based, so we use system_clock here too.
  // Clamp the upper bound at 1 hour to defend against NTP step-back making
  // `remaining` look enormous.
  if (ctx->deadline() != std::chrono::system_clock::time_point::max()) {
    auto remaining = ctx->deadline() - std::chrono::system_clock::now();
    double secs = std::chrono::duration<double>(remaining).count();
    if (secs <= 0) {
      return grpc::Status(grpc::StatusCode::DEADLINE_EXCEEDED,
                          "deadline already past");
    }
    secs = std::min(secs, 3600.0);  // clock-skew defense
    if (!params.has_max_time_in_seconds() || params.max_time_in_seconds() > secs) {
      params.set_max_time_in_seconds(secs);
    }
    std::cerr << "solver: deadline set to " << secs << "s" << std::endl;
  }

  std::cerr << "solver: solve started" << std::endl;

  Model solver_model;
  solver_model.Add(NewSatParameters(params));

  // ── Cancel atomic (opportunistic faster-shutdown path) ────────────────
  // INVARIANT: `cancel` and `watcher_done` are stack-locals; the watcher
  // thread captures them by reference. SolveCpModel is synchronous,
  // watcher.join() happens before this function returns, and gRPC does not
  // destroy `ctx` until after this function returns. `cancel` is written
  // only by the watcher (and read by CP-SAT during SolveCpModel);
  // watcher.join() is the synchronization point that ensures the watcher's
  // last write to `cancel` happens-before this function's stack frame is
  // released — `cancel` is never accessed after join. DO NOT change to an
  // async/streaming CP-SAT API without revisiting these lifetimes.
  std::atomic<bool> cancel{false};
  solver_model.GetOrCreate<TimeLimit>()
      ->RegisterSecondaryExternalBooleanAsLimit(&cancel);

  std::atomic<bool> watcher_done{false};
  const int poll_ms = cfg_.cancel_poll_ms;
  std::thread watcher([ctx, &cancel, &watcher_done, poll_ms]() {
    while (!watcher_done.load(std::memory_order_acquire)) {
      if (ctx->IsCancelled() || shutdown_requested.load()) {
        cancel.store(true);
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(poll_ms));
    }
  });

  CpSolverResponse response = SolveCpModel(model, &solver_model);

  watcher_done.store(true, std::memory_order_release);
  watcher.join();

  *resp->mutable_response() = std::move(response);
  if (ctx->IsCancelled()) return grpc::Status::CANCELLED;
  return grpc::Status::OK;
}

}  // namespace operations_research::sat

int main(int argc, char** argv) {
  using namespace operations_research::sat;

  // 0. Health-probe sub-mode (does not start a server).
  if (argc > 1 && std::string(argv[1]) == "--health-check") {
    return HealthProbe();
  }

  // 1. Block signals on the main thread BEFORE creating any other thread.
  //    gRPC worker threads spawned by BuildAndStart() inherit this mask, so
  //    only the dedicated signal-handler thread (which sigwaits on the same
  //    set) can ever receive SIGTERM/SIGINT. SIGPIPE is also blocked because
  //    broken HTTP/2 connections must not kill the process.
  sigset_t blocked;
  sigemptyset(&blocked);
  sigaddset(&blocked, SIGTERM);
  sigaddset(&blocked, SIGINT);
  sigaddset(&blocked, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &blocked, nullptr);

  // 2. Read env vars into a Config (warn-and-default on bad input).
  Config cfg = LoadConfig();

  // 3. Build + start the gRPC server. Worker threads are spawned here and
  //    inherit the blocked mask from step 1.
  CpSatSolverServiceImpl service(cfg);
  grpc::ServerBuilder builder;
  builder.AddListeningPort("0.0.0.0:" + std::to_string(cfg.port),
                            grpc::InsecureServerCredentials());
  builder.SetMaxReceiveMessageSize(cfg.max_recv_bytes);
  builder.SetMaxSendMessageSize(cfg.max_send_bytes);
  builder.AddChannelArgument(GRPC_ARG_KEEPALIVE_TIME_MS, cfg.keepalive_time_ms);
  builder.AddChannelArgument(GRPC_ARG_KEEPALIVE_TIMEOUT_MS, cfg.keepalive_timeout_ms);
  builder.RegisterService(&service);
  grpc::EnableDefaultHealthCheckService(true);
  if (cfg.enable_reflection) {
    grpc::reflection::InitProtoReflectionServerBuilderPlugin();
  }

  std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
  if (!server) {
    std::cerr << "solver: BuildAndStart failed (port in use? bad address?)"
              << std::endl;
    return 1;
  }
  std::cerr << "solver: listening on 0.0.0.0:" << cfg.port << std::endl;

  // 4. Spawn the signal-handler thread.
  std::thread sig_thread(SignalHandlerLoop, server.get(), cfg);

  // 5. Wait() returns once Shutdown() (called from sig_thread) completes.
  //    Joining sig_thread guarantees its final log line and stack frame
  //    are gone before server's unique_ptr destructs.
  server->Wait();
  sig_thread.join();
  return 0;
}
