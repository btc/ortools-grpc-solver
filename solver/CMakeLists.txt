cmake_minimum_required(VERSION 3.18)
project(jnana_solver CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Turn off features we don't need to reduce build time.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# OR-Tools config pulls in matched Abseil / protobuf transitively.
find_package(ortools CONFIG REQUIRED)
find_package(Protobuf REQUIRED)
find_package(absl REQUIRED)
find_package(ZLIB REQUIRED)
find_package(OpenSSL REQUIRED)

# gRPC is not shipped with OR-Tools. Fetch and build it from source,
# reusing OR-Tools' protobuf/absl/zlib/openssl rather than the vendored copies.
include(FetchContent)

set(gRPC_PROTOBUF_PROVIDER  "package" CACHE STRING "" FORCE)
set(gRPC_ABSL_PROVIDER       "package" CACHE STRING "" FORCE)
set(gRPC_ZLIB_PROVIDER       "package" CACHE STRING "" FORCE)
set(gRPC_SSL_PROVIDER        "package" CACHE STRING "" FORCE)
set(gRPC_CARES_PROVIDER      "module"  CACHE STRING "" FORCE)
set(gRPC_RE2_PROVIDER        "module"  CACHE STRING "" FORCE)
set(gRPC_BUILD_TESTS                      OFF CACHE BOOL "" FORCE)
set(gRPC_BUILD_CODEGEN                    ON  CACHE BOOL "" FORCE)  # need grpc_cpp_plugin
set(gRPC_BUILD_GRPC_CPP_PLUGIN            ON  CACHE BOOL "" FORCE)
set(gRPC_BUILD_GRPC_CSHARP_PLUGIN         OFF CACHE BOOL "" FORCE)
set(gRPC_BUILD_GRPC_NODE_PLUGIN           OFF CACHE BOOL "" FORCE)
set(gRPC_BUILD_GRPC_OBJECTIVE_C_PLUGIN    OFF CACHE BOOL "" FORCE)
set(gRPC_BUILD_GRPC_PHP_PLUGIN            OFF CACHE BOOL "" FORCE)
set(gRPC_BUILD_GRPC_PYTHON_PLUGIN         OFF CACHE BOOL "" FORCE)
set(gRPC_BUILD_GRPC_RUBY_PLUGIN           OFF CACHE BOOL "" FORCE)
set(gRPC_INSTALL                          OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
  grpc
  GIT_REPOSITORY https://github.com/grpc/grpc.git
  GIT_TAG        v1.73.0
  GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(grpc)

# Protoc invocation: generate C++ stubs from our solver.proto (which lives at
# solver/v1/solver.proto after Task 1 fix).
set(PROTO_SRC_DIR ${CMAKE_SOURCE_DIR}/../pb)
set(PROTO_GEN_DIR ${CMAKE_SOURCE_DIR}/gen)
file(MAKE_DIRECTORY ${PROTO_GEN_DIR})
file(MAKE_DIRECTORY ${PROTO_GEN_DIR}/solver/v1)

add_custom_command(
  OUTPUT
    ${PROTO_GEN_DIR}/solver/v1/solver.pb.cc
    ${PROTO_GEN_DIR}/solver/v1/solver.pb.h
    ${PROTO_GEN_DIR}/solver/v1/solver.grpc.pb.cc
    ${PROTO_GEN_DIR}/solver/v1/solver.grpc.pb.h
  COMMAND protoc
    --proto_path=${PROTO_SRC_DIR}
    --cpp_out=${PROTO_GEN_DIR}
    --grpc_out=${PROTO_GEN_DIR}
    --plugin=protoc-gen-grpc=$<TARGET_FILE:grpc_cpp_plugin>
    solver/v1/solver.proto
  DEPENDS ${PROTO_SRC_DIR}/solver/v1/solver.proto grpc_cpp_plugin
)

add_executable(solver
  server.cc
  ${PROTO_GEN_DIR}/solver/v1/solver.pb.cc
  ${PROTO_GEN_DIR}/solver/v1/solver.grpc.pb.cc
)

target_include_directories(solver PRIVATE ${PROTO_GEN_DIR})
target_link_libraries(solver PRIVATE
  ortools::ortools
  grpc++
  grpc++_reflection
  protobuf::libprotobuf
)
