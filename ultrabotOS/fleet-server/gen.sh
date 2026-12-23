#!/bin/sh
# Regenerates gen/ from the normative proto. Needs protoc, protoc-gen-go and protoc-gen-go-grpc on PATH.
set -eu
cd "$(dirname "$0")"
protoc -I ../communication/proto \
  --go_out=. --go_opt=module=ultrabotos/fleet-server \
  --go-grpc_out=. --go-grpc_opt=module=ultrabotos/fleet-server \
  ultrabotos/v1/fleet.proto
