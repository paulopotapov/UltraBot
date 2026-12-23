#!/usr/bin/env bash
# Runs vet and all tests with the race detector against a throwaway PostgreSQL.
#   ./test.sh [go test arguments]      UBOS_TEST_DB_URL uses an existing server instead of a container
set -euo pipefail
cd "$(dirname "$0")"
export GOFLAGS="${GOFLAGS:--p=2}"
if [[ -z "${UBOS_TEST_DB_URL:-}" ]]; then
  name=ubt-server-pg
  if [[ -z "$(docker ps -q -f "name=^$name$")" ]]; then
    docker rm -f "$name" >/dev/null 2>&1 || true
    docker run -d --name "$name" --tmpfs /var/lib/postgresql/data -p 127.0.0.1:55432:5432 -e POSTGRES_PASSWORD=ubt-test \
      -e POSTGRES_DB=ubt postgres:16-alpine -c fsync=off -c max_connections=300 >/dev/null
  fi
  until docker exec "$name" pg_isready -q -h 127.0.0.1 -U postgres; do sleep 0.3; done
  export UBOS_TEST_DB_URL="postgres://postgres:ubt-test@127.0.0.1:55432/ubt?sslmode=disable"
fi
[[ -z "$(gofmt -l cmd internal)" ]] || { echo "gofmt is needed" >&2; exit 1; }
go vet ./...
go test -race -parallel 4 -timeout 5m "$@" ./...
