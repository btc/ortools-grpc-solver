#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include "grpcpp/grpcpp.h"
#include "grpcpp/health_check_service_interface.h"
#include "grpcpp/ext/proto_server_reflection_plugin.h"

#include "ortools/sat/cp_model.pb.h"
#include "ortools/sat/cp_model_solver.h"
#include "ortools/sat/sat_parameters.pb.h"

#include "solver/v1/solver.grpc.pb.h"
#include "solver/v1/solver.pb.h"

namespace operations_research::sat {

class CpSatSolverServiceImpl final : public solver::v1::CpSatSolver::Service {
 public:
  grpc::Status Solve(grpc::ServerContext* /*ctx*/,
                     const solver::v1::SolveRequest* req,
                     solver::v1::SolveResponse* resp) override {
    CpModelProto model = req->model();
    SatParameters params = req->params();

    // Defense in depth: Go owns these, mirror here.
    if (params.num_search_workers() < 1) {
      params.set_num_search_workers(1);
    }

    Model solver_model;
    solver_model.Add(NewSatParameters(params));
    CpSolverResponse response = SolveCpModel(model, &solver_model);

    *resp->mutable_response() = std::move(response);
    return grpc::Status::OK;
  }
};

}  // namespace operations_research::sat

int main() {
  const char* port_env = std::getenv("SOLVER_PORT");
  const std::string port = port_env ? port_env : "50051";
  const std::string addr = "0.0.0.0:" + port;

  grpc::EnableDefaultHealthCheckService(true);
  grpc::reflection::InitProtoReflectionServerBuilderPlugin();

  operations_research::sat::CpSatSolverServiceImpl service;
  grpc::ServerBuilder builder;
  builder.AddListeningPort(addr, grpc::InsecureServerCredentials());
  builder.RegisterService(&service);

  std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
  std::cout << "solver listening on " << addr << std::endl;
  server->Wait();
  return 0;
}
