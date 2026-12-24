#!/usr/bin/env bash
# Runs inside the container. Tries to build command_arbitrator_node and safety_supervisor_node from
# the read-only submodule at /agv-platform and, if one builds, observes that it starts. A node is
# never activated, so nothing is published on cmd_vel.
#
# Exit codes: 0 a node started, 3 upstream does not build, 1 anything else.
set -eo pipefail
# The ROS setup file reads unset variables.
# shellcheck source=/dev/null
source /opt/ros/jazzy/setup.bash
set -u

src=/agv-platform/Navigation
out=/home/check
nodes=(command_arbitrator_node safety_supervisor_node)
declare -A binary=()

# Never fails: a log without a known message, or a longer one than shown, must not end the check.
errors() { grep -E 'error:|CMake Error|undefined reference|No rule' -A2 "$1" | grep -vE '^--$|^$' | head -"${2:-9}" || true; }

try_build() { # label, source folder, extra cmake arguments
  local label="$1" folder="$2" node
  shift 2
  if ! cmake -S "$folder" -B "$out/$label" "$@" >"$out/$label.log" 2>&1; then
    echo "RESULT ${label}_configure=failed"
    errors "$out/$label.log"
    return
  fi
  echo "RESULT ${label}_configure=ok"
  for node in "${nodes[@]}"; do
    if cmake --build "$out/$label" --target "$node" -j2 >"$out/$label-$node.log" 2>&1; then
      echo "RESULT ${label}_build_$node=ok"
      binary[$node]="${binary[$node]:-$out/$label/$node}"
    else
      echo "RESULT ${label}_build_$node=failed"
      errors "$out/$label-$node.log" 6
    fi
  done
}

echo "== 1. upstream CMakeLists.txt, unmodified"
try_build upstream "$src" -DBUILD_TESTING=OFF
echo "== 2. upstream source files, unmodified, with every dependency linked by our own CMakeLists.txt"
try_build sources /wrapper -DNAVIGATION_DIR="$src"

if [[ -z "${binary[command_arbitrator_node]:-}" ]]; then
  echo "RESULT node_started=not_possible"
  echo "command_arbitrator_node of the unmodified agv-platform does not build on ROS 2 Jazzy."
  exit 3
fi

echo "== 3. start command_arbitrator_node without autostart and observe"
export ROS_AUTOMATIC_DISCOVERY_RANGE=LOCALHOST
"${binary[command_arbitrator_node]}" --no-autostart >"$out/node.log" 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
seen=""
for _ in $(seq 1 20); do
  kill -0 "$pid" 2>/dev/null || break
  if ros2 node list 2>/dev/null | grep -qx /command_arbitrator; then seen=yes; break; fi
  sleep 1
done
if [[ -z "$seen" ]]; then
  echo "RESULT node_started=no"
  cat "$out/node.log"
  exit 1
fi
echo "RESULT node_started=yes"
ros2 lifecycle set /command_arbitrator configure
echo "RESULT state_after_configure=$(ros2 lifecycle get /command_arbitrator)"
ros2 node info /command_arbitrator | sed -n '1,25p'
kill -INT "$pid"
wait "$pid" && code=0 || code=$?
trap - EXIT
echo "RESULT exit_code=$code"
cat "$out/node.log"
