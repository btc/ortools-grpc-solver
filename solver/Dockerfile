# syntax=docker/dockerfile:1.6

ARG ORTOOLS_TAG=9.15
ARG ORTOOLS_BUILD=9.15.6755
ARG UBUNTU_VERSION=22.04

FROM ubuntu:${UBUNTU_VERSION} AS builder
ARG ORTOOLS_TAG
ARG ORTOOLS_BUILD
ARG UBUNTU_VERSION

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential cmake curl ca-certificates pkg-config \
      git libssl-dev zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /opt
RUN curl -L -o ortools.tgz \
      "https://github.com/google/or-tools/releases/download/v${ORTOOLS_TAG}/or-tools_amd64_ubuntu-${UBUNTU_VERSION}_cpp_v${ORTOOLS_BUILD}.tar.gz" \
    && tar -xzf ortools.tgz \
    && mv or-tools_*/ or-tools \
    && rm ortools.tgz

ENV CMAKE_PREFIX_PATH=/opt/or-tools
ENV PATH="/opt/or-tools/bin:${PATH}"

WORKDIR /src
COPY pb /src/pb
COPY solver /src/solver
WORKDIR /src/solver
RUN cmake -B build -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build -j$(nproc)

FROM ubuntu:${UBUNTU_VERSION}
RUN apt-get update && apt-get install -y --no-install-recommends \
      libstdc++6 ca-certificates libssl3 zlib1g \
    && rm -rf /var/lib/apt/lists/*
COPY --from=builder /opt/or-tools/lib/ /usr/local/lib/
COPY --from=builder /src/solver/build/solver /app/solver
RUN ldconfig

ENV SOLVER_PORT=50051
EXPOSE 50051
ENTRYPOINT ["/app/solver"]
