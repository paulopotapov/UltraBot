#!/usr/bin/env bash
# Runs the tests of the packages in ros2/ws. Extra arguments go to colcon test.
# The style linters of agv-platform are left out: they judge upstream formatting, not behaviour.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
: "${ROS_DISTRO:?source ROS 2 first}"
base="$here/ws/$ROS_DISTRO"
# shellcheck source=/dev/null
set +u; source "$base/install/local_setup.bash"; set -u
# Not the domain that a robot or a simulation on this machine is likely to use
export ROS_DOMAIN_ID="${ROS_DOMAIN_ID:-$((RANDOM % 90 + 10))}"
export ROS_AUTOMATIC_DISCOVERY_RANGE=LOCALHOST ROS_LOCALHOST_ONLY=1
# On Humble, Cyclone DDS finds only ten processes on one computer when it stays on that computer
[ "$ROS_DISTRO" != humble ] ||
  export CYCLONEDDS_URI="${CYCLONEDDS_URI:-<Discovery><MaxAutoParticipantIndex>50</MaxAutoParticipantIndex></Discovery>}"
cd "$here/ws"
find "$base/build" -path '*/test_results/*' -name '*.xml' -delete
colcon --log-base "$base/log" test --base-paths src --build-base "$base/build" --install-base "$base/install" \
  --event-handlers console_cohesion- --executor sequential --ctest-args -LE linter "$@" || true
python3 "$here/scripts/check_results.py" "$base/build" "$base/test-report.md"
