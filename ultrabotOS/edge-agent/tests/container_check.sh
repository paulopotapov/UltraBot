#!/bin/bash
# Runs the root-only tests with exactly the capabilities the agent needs, then
# shows that the agent does not work with one capability less.
# usage: container_check.sh BUILD_DIR   (containers: ubt-agent-*)
set -u
build=$(cd "${1:?usage: container_check.sh BUILD_DIR}" && pwd) || exit 1
image=ubuntu:24.04
# Single files: root without DAC_OVERRIDE may not enter the build folder.
mounts=()
for file in tests/e2e_tests ubos-agent ubos-netfault ubos-stress process-supervisor/ubos-test-service; do
  mounts+=(-v "$build/$file:$build/$file:ro")
done
check() { # name, gtest filter, capabilities...
  local name=ubt-agent-$1 filter=$2 caps=()
  shift 2
  for cap in "$@"; do caps+=(--cap-add "$cap"); done
  # The host's /usr has the libraries that the programs were linked with.
  timeout 170 docker run --rm --init --name "$name" --cap-drop ALL "${caps[@]}" \
    --security-opt no-new-privileges --read-only --tmpfs /tmp:exec,mode=1777 \
    --memory 512m --pids-limit 256 -v /usr:/usr:ro "${mounts[@]}" \
    -e UBOS_CONTAINER_TEST=1 "$image" "$build/tests/e2e_tests" --gtest_filter="$filter"
}
logs=$(mktemp -d)
trap 'rm -rf "$logs"' EXIT
failed=0

check all 'Container.*' SETUID SETGID KILL NET_ADMIN > "$logs/all" 2>&1 || failed=1
grep -E '^\[ +(OK|FAILED|PASSED) +\]|Failure' "$logs/all"
[ $failed = 0 ] || cat "$logs/all"

# Without a lab network fault, NET_ADMIN is not needed.
check no-net 'Container.ServicesAreUnprivileged' SETUID SETGID KILL > "$logs/net" 2>&1
[ $? = 0 ] && echo "works without NET_ADMIN" || { echo "FAILED without NET_ADMIN"; cat "$logs/net"; failed=1; }

for missing in SETUID SETGID KILL; do
  caps=()
  for cap in SETUID SETGID KILL; do [ $cap = $missing ] || caps+=($cap); done
  if check "no-${missing,,}" 'Container.ServicesAreUnprivileged' "${caps[@]}" > "$logs/$missing" 2>&1; then
    echo "UNEXPECTED: works without $missing"; failed=1
  else
    echo "needs $missing: $(grep -hoE '"error":"[^"]*"|\[KILL[^]]*\]|cannot (join|start|signal)[^"]*|the agent did not stop' "$logs/$missing" | head -1)"
  fi
done
exit $failed
