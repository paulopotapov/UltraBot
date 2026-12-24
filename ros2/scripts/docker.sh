#!/usr/bin/env bash
# Runs a command in the pinned environment. The first run downloads about 2 GB.
#   scripts/docker.sh jazzy scripts/build.sh
#   scripts/docker.sh humble scripts/test.sh
set -euo pipefail
distro="${1:?jazzy or humble}"; shift
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
image="ultrabot-ros2:$distro"
docker build -q ${EXTRA_CA:+--secret "id=ca,src=$EXTRA_CA"} --build-arg "ROS_DISTRO=$distro" -t "$image" "$repo/ros2/env" >/dev/null
exec docker run --rm --shm-size 1g -v "$repo:$repo" -w "$repo/ros2" -e ROS_DOMAIN_ID -e GITHUB_ACTIONS "$image" "$@"
