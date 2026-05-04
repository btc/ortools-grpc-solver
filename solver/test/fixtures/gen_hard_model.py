#!/usr/bin/env python3
"""Generate a SolveRequest JSON for solver/test/04_signals.sh and 05_deadline.sh.

The model is a NUM_NODES-node random-graph 3-coloring instance tuned near
the 3-coloring phase transition (~p=4.7/n) so CP-SAT cannot solve it within
~30s with num_search_workers=1, presolve OFF, and FIXED_SEARCH branching.
Far above the phase-transition density the graph becomes trivially
infeasible (CP-SAT proves UNSAT in <1s); near it the instance is
feasible-but-hard. Validates hardness at generation time unless
--no-validate is passed.

IMPORTANT: cp_model.CpModel.Proto() returns a pybind11 wrapper object in
OR-Tools 9.15, NOT a google.protobuf.Message subclass. We must serialize
it (binary or text) and re-parse into a real `cp_model_pb2.CpModelProto`
before json_format can touch it. This roundtrip is the only reliable way
to get a JSON-serializable representation in OR-Tools 9.15+.

Usage:
    python3 gen_hard_model.py [--no-validate] > hard_model.json

Requires (the --no-validate runtime is ~1s; full validate is ~35s):
    pip install ortools protobuf
"""

import json
import random
import sys
import time

from google.protobuf import json_format
from google.protobuf import text_format
from ortools.sat.python import cp_model
from ortools.sat import cp_model_pb2
from ortools.sat import sat_parameters_pb2

NUM_NODES = 300
EDGE_PROB = 0.015
NUM_COLORS = 3
SEED = 0xC0FFEE


def build_model() -> cp_model.CpModel:
    rng = random.Random(SEED)
    model = cp_model.CpModel()
    color = [model.NewIntVar(0, NUM_COLORS - 1, f"c{i}") for i in range(NUM_NODES)]
    edges = 0
    for i in range(NUM_NODES):
        for j in range(i + 1, NUM_NODES):
            if rng.random() < EDGE_PROB:
                model.Add(color[i] != color[j])
                edges += 1
    print(f"# generated {NUM_NODES} nodes, {edges} edges, {NUM_COLORS} colors", file=sys.stderr)
    return model


def model_to_pb2(model: cp_model.CpModel) -> cp_model_pb2.CpModelProto:
    """Convert the pybind11 CpModelProto wrapper to a Python-protobuf CpModelProto.

    Roundtrip via text serialization. cp_model.CpModel.Proto() returns a C++
    extension type that doesn't have the protobuf Python API; in OR-Tools 9.15
    SerializeToString() is unavailable on the pybind11 wrapper, but str() emits
    the text-proto representation which google.protobuf.text_format can parse.
    This roundtrip is the only reliable way to get a JSON-serializable
    representation in OR-Tools 9.15+.
    """
    pb = cp_model_pb2.CpModelProto()
    text_format.Parse(str(model.Proto()), pb)
    return pb


def validate_hardness(model: cp_model.CpModel, min_seconds: float = 30.0) -> None:
    """Solve once with the same params the test will use; assert wall-clock >= min_seconds."""
    solver = cp_model.CpSolver()
    # OR-Tools 9.15: solver.parameters is a pybind11 SatParameters object, not a protobuf.
    # Setting search_branching via the sat_parameters_pb2 int literal is rejected by the
    # pybind11 binding. parse_text_format is the portable way to set enum fields.
    solver.parameters.parse_text_format(
        f"cp_model_presolve: false "
        f"search_branching: FIXED_SEARCH "
        f"num_search_workers: 1 "
        f"max_time_in_seconds: {min_seconds + 5.0}"
    )

    t0 = time.monotonic()
    solver.Solve(model)
    elapsed = time.monotonic() - t0
    print(f"# validation solve elapsed={elapsed:.1f}s", file=sys.stderr)
    if elapsed < min_seconds:
        sys.exit(
            f"FAIL: hard model only took {elapsed:.1f}s, want >= {min_seconds}s. "
            f"OR-Tools may have improved presolve; raise NUM_NODES or EDGE_PROB."
        )


def emit_solve_request_json(model: cp_model.CpModel) -> None:
    """Emit a SolveRequest JSON suitable for `grpcurl -d @ ... Solve`.

    The wire shape matches solver.v1.SolveRequest:
        { "model": <CpModelProto>, "params": <SatParameters> }
    """
    params = sat_parameters_pb2.SatParameters()
    params.cp_model_presolve = False
    params.search_branching = sat_parameters_pb2.SatParameters.FIXED_SEARCH
    params.num_search_workers = 1
    # NO max_time_in_seconds here — the test sets it via grpcurl deadline
    # for test 05, and test 04 wants the solve to run as long as possible.

    model_pb = model_to_pb2(model)
    req = {
        "model": json_format.MessageToDict(model_pb, preserving_proto_field_name=True),
        "params": json_format.MessageToDict(params, preserving_proto_field_name=True),
    }
    json.dump(req, sys.stdout, indent=2)
    sys.stdout.write("\n")


if __name__ == "__main__":
    m = build_model()
    if "--no-validate" not in sys.argv:
        validate_hardness(m)
    emit_solve_request_json(m)
