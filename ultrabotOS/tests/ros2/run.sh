#!/usr/bin/env bash
# Optional and separate from the fleet: do the upstream ROS 2 nodes build and start on Jazzy?
# Exit codes: 0 a node started, 3 upstream does not build (a finding, not a fault of this check).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
image=ultrabotos-ros2-check:local

if [[ ! -e "$repo/agv-platform/Navigation/CMakeLists.txt" ]]; then
  echo "agv-platform is not checked out: run git submodule update --init agv-platform" >&2
  exit 1
fi

docker build -q -t "$image" "$here"
code=0
docker run --rm --name "ubt-infra-ros2-$$" --network none --cap-drop ALL \
  --security-opt no-new-privileges --memory 3g --cpus 2 --pids-limit 512 \
  -v "$repo/agv-platform:/agv-platform:ro" "$image" || code=$?
if [[ -n "$(git -C "$repo/agv-platform" status --porcelain)" ]]; then
  echo "agv-platform is modified" >&2
  exit 1
fi
echo "agv-platform is unmodified at $(git -C "$repo/agv-platform" rev-parse --short HEAD)"
exit "$code"
