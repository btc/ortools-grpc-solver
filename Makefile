# ortools-grpc-solver — build + test targets.
#
# Default target runs the C++-only pipeline:
#   proto lint -> solver image build (if missing) -> bash test suite.

.DEFAULT_GOAL := test

SOLVER_IMAGE := ortools-grpc-solver
SOLVER_TAG_DEV := $(SOLVER_IMAGE):dev
SOLVER_TAG_TEST := $(SOLVER_IMAGE):test
BUILD_PLATFORM ?= linux/amd64

.PHONY: help test buf-lint \
        solver-image solver-image-if-missing solver-smoke solver-test solver-clean \
        publish regen-hard-model compose-up compose-down clean

help:
	@echo "Targets:"
	@echo "  (default) test         buf-lint + solver image (if missing) + bash test suite"
	@echo "  buf-lint               Lint proto files"
	@echo "  solver-image           Build the solver Docker image (:dev and :test) — always rebuilds"
	@echo "  solver-image-if-missing  Build only when $(SOLVER_TAG_TEST) is absent"
	@echo "  solver-smoke           Run the image briefly; confirm it prints 'solver: listening'"
	@echo "  solver-test            Run the solver bash test suite (01-05)"
	@echo "  solver-clean           Remove the solver image"
	@echo "  publish                Build amd64 and push to \$$(REGISTRY)/ortools-grpc-solver:\$$(TAG)"
	@echo "  regen-hard-model       Regenerate solver/test/fixtures/hard_model.json"
	@echo "  compose-up / compose-down  Start/stop the dev solver"
	@echo "  clean                  Remove generated build artifacts"
	@echo ""
	@echo "On Apple Silicon, solver-image builds under linux/amd64 via Rosetta."

test: buf-lint solver-image-if-missing solver-test
	@echo "✔ test suite passed"

buf-lint:
	cd pb && buf lint

solver-image:
	docker build --platform=$(BUILD_PLATFORM) -f solver/Dockerfile \
	  -t $(SOLVER_TAG_DEV) -t $(SOLVER_TAG_TEST) .

solver-image-if-missing:
	@if [ -z "$$(docker images -q $(SOLVER_TAG_TEST) 2>/dev/null)" ]; then \
	  echo "→ $(SOLVER_TAG_TEST) not found — building"; \
	  $(MAKE) solver-image; \
	else \
	  echo "✔ using existing $(SOLVER_TAG_TEST) (run 'make solver-image' to rebuild)"; \
	fi

solver-smoke: solver-image
	docker run --rm -d --name ortools-grpc-solver-smoke -p 50051:50051 $(SOLVER_TAG_DEV)
	@for i in $$(seq 1 20); do \
	  if docker logs ortools-grpc-solver-smoke 2>&1 | grep -q "solver: listening"; then \
	    docker logs ortools-grpc-solver-smoke; \
	    docker stop ortools-grpc-solver-smoke >/dev/null; \
	    echo "✔ solver smoke test passed"; \
	    exit 0; \
	  fi; \
	  sleep 1; \
	done; \
	docker logs ortools-grpc-solver-smoke; \
	docker stop ortools-grpc-solver-smoke >/dev/null; \
	echo "✘ solver never logged 'solver: listening' within 20s"; \
	exit 1

solver-test: solver-image-if-missing
	@echo "→ running solver bash test suite"
	@for t in solver/test/0[1-5]_*.sh; do \
	  echo "─── $$t ───"; \
	  "$$t" || { echo "✘ $$t failed"; exit 1; }; \
	done
	@echo "✔ solver-test passed"

solver-clean:
	-docker rmi $(SOLVER_TAG_DEV) $(SOLVER_TAG_TEST) 2>/dev/null

publish:
	@if [ -z "$(REGISTRY)" ] || [ -z "$(TAG)" ]; then echo "REGISTRY and TAG must be set. Usage: make publish REGISTRY=docker.io/youruser TAG=9.15.6755-r1"; exit 1; fi
	docker buildx build --platform=linux/amd64 --push \
	  -t $(REGISTRY)/ortools-grpc-solver:$(TAG) -f solver/Dockerfile .

# Pass --no-validate by default so iteration is fast (~1s instead of ~35s).
# To regenerate WITH validation: `make regen-hard-model VALIDATE=1`.
regen-hard-model:
	@echo "→ regenerating solver/test/fixtures/hard_model.json"
	@cd solver/test/fixtures && \
	  if [ ! -d .venv ]; then python3 -m venv .venv; fi && \
	  if ! .venv/bin/python -c 'import ortools' 2>/dev/null; then \
	    .venv/bin/pip install --quiet ortools protobuf; \
	  fi && \
	  if [ -n "$(VALIDATE)" ]; then \
	    .venv/bin/python gen_hard_model.py > hard_model.json; \
	  else \
	    .venv/bin/python gen_hard_model.py --no-validate > hard_model.json; \
	  fi
	@echo "✔ regenerated hard_model.json"

compose-up:
	docker compose up -d solver

compose-down:
	docker compose down

clean:
	rm -rf solver/gen solver/build
