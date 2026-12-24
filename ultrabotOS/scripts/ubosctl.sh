#!/usr/bin/env bash
# Runs ubosctl on the host. Builds it with Go when Go is installed, otherwise takes the static
# binary out of the server image, again whenever that image has changed.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
binary="$root/build/host/ubosctl"

stale() {
  [[ ! -x "$binary" ]] || [[ -n "$(find "$root/fleet-server" -name '*.go' -newer "$binary" -print -quit)" ]]
}

if command -v go >/dev/null; then
  if stale; then
    mkdir -p "$(dirname "$binary")"
    (
      flock 9
      if stale; then
        cd "$root/fleet-server"
        CGO_ENABLED=0 go build -p 2 -trimpath -o "$binary.new" ./cmd/ubosctl
        mv "$binary.new" "$binary"
      fi
    ) 9>"$binary.lock"
  fi
elif image="$(docker image inspect -f '{{.Id}}' ultrabotos-server:local 2>/dev/null || true)"
  [[ ! -x "$binary" || ( -n "$image" && "$image" != "$(cat "$binary.image" 2>/dev/null)" ) ]]; then
  mkdir -p "$(dirname "$binary")"
  container="$(docker create ultrabotos-server:local)"
  trap 'docker rm "$container" >/dev/null' EXIT
  docker cp -q "$container:/usr/local/bin/ubosctl" "$binary.new"
  mv "$binary.new" "$binary"
  echo "$image" >"$binary.image"
  docker rm "$container" >/dev/null
  trap - EXIT
fi
exec "$binary" "$@"
