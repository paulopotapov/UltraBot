#!/usr/bin/env bash
# Builds the images, creates missing secrets and starts PostgreSQL, the fleet server and Prometheus.
#
#   scripts/up.sh [--no-build]
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
need docker jq curl openssl

build=yes
case "${1:-}" in "") ;; --no-build) build=no ;; *) die "usage: up.sh [--no-build]" ;; esac
[[ "$(id -u)" != 0 ]] || die "run this as a normal user: the server container takes your uid and must not be root"

if [[ "$build" == yes ]]; then
  say "building the server and device images"
  compose build server
  docker build -t ultrabotos-device:local -f "$root/infrastructure/docker/device.Dockerfile" "$root"
fi
"$root/security/setup.sh"
compose up -d --no-build postgres server prometheus
wait_for 90 "the fleet server" server_ready
login admin
say "ready: $server_url (user admin, password in $secrets/admin_password)"
