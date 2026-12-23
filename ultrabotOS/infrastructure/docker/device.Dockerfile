# Build context: ultrabotOS/ (see device.Dockerfile.dockerignore).
FROM ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09 AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      cmake ninja-build g++ pkg-config libgrpc++-dev protobuf-compiler-grpc libprotobuf-dev protobuf-compiler \
      libsqlite3-dev libssl-dev libarchive-dev nlohmann-json3-dev \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY communication/ communication/
COPY process-supervisor/ process-supervisor/
COPY edge-agent/ edge-agent/
RUN cmake -S edge-agent -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DUBOS_BUILD_TESTS=OFF \
 && cmake --build /build -j2 --target ubos-agent ubos-netfault ubos-stress \
 && install -D -s -t /out /build/ubos-agent /build/ubos-netfault /build/ubos-stress

FROM ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      libgrpc++1.51t64 libprotobuf32t64 libsqlite3-0 libssl3t64 libarchive13t64 \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --uid 990 --user-group --no-create-home --shell /usr/sbin/nologin ubos-svc \
 && install -d -m 0755 /etc/ultrabotos /var/lib/ultrabotos /run/ultrabotos
COPY --from=build /out/ /usr/local/bin/
VOLUME /var/lib/ultrabotos
# The agent starts as root only to run the services as ubos-svc. scripts/fleet.sh drops every
# capability except the few that this and the lab's own network faults need.
# gRPC's own resolver gives up when Docker's DNS answers the IPv6 question for an IPv4-only name with
# SERVFAIL, which it does on an internal network. The C library's resolver copes.
ENV GRPC_DNS_RESOLVER=native
HEALTHCHECK --interval=30s --timeout=5s --start-period=20s --retries=3 \
  CMD ["/usr/local/bin/ubos-agent", "status"]
ENTRYPOINT ["/usr/local/bin/ubos-agent"]
