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
  local name=ubt-agent-$1-$$ filter=$2 caps=() code
  shift 2
  for cap in "$@"; do caps+=(--cap-add "$cap"); done
  # The libraries that the programs were linked with. Not all of /usr: that would
  # hide the place where Docker puts its init program.
  timeout 170 docker run --rm --init --name "$name" --cap-drop ALL "${caps[@]}" \
    --security-opt no-new-privileges --read-only --tmpfs /tmp:exec,mode=1777 \
    --memory 512m --pids-limit 256 -v /usr/lib/x86_64-linux-gnu:/usr/lib/x86_64-linux-gnu:ro "${mounts[@]}" \
    -e UBOS_CONTAINER_TEST=1 "$image" "$build/tests/e2e_tests" --gtest_filter="$filter"
  code=$?
  # `timeout` ends the client only, not the container.
  [ $code = 124 ] && docker rm -f "$name"
  return $code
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

# A failure proves something only if the test itself ran and failed for the
# reason that belongs to the capability. Docker problems and timeouts do not.
needs() { # capability, expected reason, the other capabilities...
  local missing=$1 reason=$2 log=$logs/$1 code
  shift 2
  check "no-${missing,,}" 'Container.ServicesAreUnprivileged' "$@" > "$log" 2>&1
  code=$?
  if [ $code = 1 ] && grep -q '^\[  FAILED  \] Container.ServicesAreUnprivileged' "$log" &&
      grep -qE "$reason" "$log"; then
    echo "needs $missing: $(grep -oE "$reason" "$log" | head -1)"
  else
    echo "FAILED to show that $missing is needed (exit code $code, expected: $reason)"
    cat "$log"
    failed=1
  fi
}
needs SETUID 'cannot start [^"]*: Operation not permitted' SETGID KILL
needs SETGID 'cannot join the service group [^"]*: Operation not permitted' SETUID KILL
needs KILL 'the agent did not stop' SETUID SETGID
exit $failed
