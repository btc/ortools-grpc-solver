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

grpc::Status CpSatSolverServiceImpl::Solve(grpc::ServerContext* /*ctx*/,
                                            const solver::v1::SolveRequest* req,
                                            solver::v1::SolveResponse* resp) {
  CpModelProto model = req->model();
  SatParameters params = req->params();
  if (params.num_search_workers() < 1) params.set_num_search_workers(1);

  Model solver_model;
  solver_model.Add(NewSatParameters(params));
  CpSolverResponse response = SolveCpModel(model, &solver_model);

  *resp->mutable_response() = std::move(response);
  return grpc::Status::OK;
}

}  // namespace operations_research::sat

int main(int argc, char** argv) {
  using namespace operations_research::sat;

  // --health-check: probe the locally running server's gRPC health service
  // (used by the Dockerfile HEALTHCHECK and operator scripts). Exits 0 on
  // SERVING, 1 otherwise. Does NOT start a server.
  if (argc > 1 && std::string(argv[1]) == "--health-check") {
    return HealthProbe();
  }

  Config cfg = LoadConfig();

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

  server->Wait();  // signal handling added in Task 8
  return 0;
}
