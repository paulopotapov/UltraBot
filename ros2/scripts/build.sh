#!/usr/bin/env bash
# Builds everything in ros2/ws. ROS 2 must be sourced. Extra arguments go to colcon build.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
: "${ROS_DISTRO:?source ROS 2 first}"
ws="$here/ws"
"$here/scripts/prepare.sh"

base="$ws/$ROS_DISTRO"
soem="$base/soem"
if [[ ! -e "$soem/lib/libsoem.a" ]]; then
  # SOEM 1.4.0 is from 2019: it asks for an old CMake and treats new compiler warnings as errors.
  cmake -S "$ws/deps/soem" -B "$base/soem-build" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_TESTS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_INSTALL_PREFIX="$soem" \
    -DCMAKE_PROJECT_INCLUDE="$here/scripts/soem.cmake" >"$base-soem.log" 2>&1 \
    && cmake --build "$base/soem-build" --target install -j2 >>"$base-soem.log" 2>&1 \
    || { cat "$base-soem.log"; exit 1; }
fi

cd "$ws"
colcon --log-base "$base/log" build --base-paths src --build-base "$base/build" --install-base "$base/install" \
  --event-handlers console_cohesion- --cmake-args -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_PREFIX_PATH="$soem" "$@"
