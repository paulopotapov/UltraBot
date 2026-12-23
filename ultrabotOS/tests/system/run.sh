#!/usr/bin/env bash
# System tests of the failure scenarios against the running lab (scripts/up.sh first). Real
# containers, real network cuts, real SIGKILLs. Cases on different devices run side by side; the two
# that take the server away run alone at the end.
#
#   tests/system/run.sh [CASE...]             default: all cases
# Cases and conditions are called by name, which shellcheck cannot see.
# shellcheck disable=SC2317
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/../../scripts/lib.sh"
need docker jq curl openssl

parallel_cases=(disconnect_during_deployment restart_during_installation invalid_signature corrupted_package
  failing_health_checks network_interruption repeated_crashes unregistered_device)
serial_cases=(server_killed_during_rollout persistence_after_full_restart)
# Large enough that an action during download or installation is not a matter of luck.
padded=1.0.99
test_container=ubt-infra-device
logs="$(mktemp -d)"

cleanup() {
  docker ps -aq --filter "name=^${test_container}" | xargs -r docker rm --force --volumes >/dev/null
  docker volume ls -q --filter "name=^${test_container}" | xargs -r docker volume rm >/dev/null
  rm -rf "${logs:?}"
}
trap cleanup EXIT

fail() { echo "assertion failed: $*" >&2; exit 1; }
expect() { # DESCRIPTION ACTUAL EXPECTED
  [[ "$2" == "$3" ]] || fail "$1: expected '$3', got '$2'"
  echo "ok: $1 = $3"
}
target() { ctl_json deployment show "$1" | jq -r --arg d "$2" '.targets[] | select(.device_id == $d) | .state'; }
target_in() { [[ "$(target "$1" "$2")" =~ ^($3)$ ]]; }
status_is() { [[ "$(device_field "$1" .status)" == "$2" ]]; }
healthy_on() { [[ "$(device_field "$1" '"\(.status) \(.health) \(.current_version)"')" == "online healthy $2" ]]; }
link_version() { docker exec "$1" readlink /var/lib/ultrabotos/current | sed 's#.*/##'; }
event_count() { # DEVICE KIND SINCE
  ctl_json events --device "$1" --kind "$2" --limit 500 | jq --arg s "$3" '[.items[] | select(.received_at >= $s)] | length'
}
event_seen() { (($(event_count "$@") > 0)); }
utc() { date -u +%FT%T.%3NZ; }
single() { start_deployment "$1" "--strategy rolling --concurrency 1 --soak 0s --health-timeout ${3:-20s}" "$2"; } # VERSION DEVICE [HEALTH_TIMEOUT]
settle() { # DEVICE VERSION: the known starting point of a case
  local id
  wait_for 90 "$1 online" status_is "$1" online
  if [[ "$(device_field "$1" .current_version)" != "$2" ]]; then
    id="$(single "$2" "$1")"
    wait_for 120 "$1 on $2" deployment_ended "$id"
  fi
  wait_for 60 "$1 healthy on $2" healthy_on "$1" "$2"
}
upload_status() { # FOLDER: prints the HTTP status and the error code
  local code answer
  answer="$(mktemp -p "$logs")"
  code="$(curl -sS --max-time 60 --cacert "$secrets/dev-ca.crt" -o "$answer" -w '%{http_code}' \
    -H @<(printf 'Authorization: Bearer %s\n' "$(<"$secrets/admin.token")") \
    -F "manifest=<$1/manifest.json" -F "signature=<$1/manifest.sig" -F "artifact=@$1/artifact.tar.gz" \
    "$server_url/api/v1/releases")"
  echo "$code $(jq -r '.error.code // "accepted"' "$answer")"
}

case_disconnect_during_deployment() {
  local device=ubot-001 id phase
  settle "$device" 1.0.0
  id="$(single "$padded" "$device")"
  wait_for 30 "deployment under way" target_in "$id" "$device" "verifying|downloading|installing|switching|health_check"
  docker network disconnect ubos-net "$device"
  phase="$(target "$id" "$device")"
  echo "network cut while the target was: $phase"
  [[ "$phase" != succeeded ]] || fail "the deployment had already finished"
  wait_for 20 "the server to notice" status_is "$device" offline
  docker network connect --alias "$device" ubos-net "$device"
  wait_for 120 "the deployment to end" deployment_ended "$id"
  expect "deployment after the reconnection" "$(deployment_state "$id")" succeeded
  wait_for 30 "healthy" healthy_on "$device" "$padded"
  expect "version on the device" "$(link_version "$device")" "$padded"
  settle "$device" 1.0.0
}

case_restart_during_installation() {
  local device=ubot-002 id phase
  settle "$device" 1.0.0
  id="$(single "$padded" "$device")"
  wait_for 30 "installation under way" target_in "$id" "$device" "downloading|installing"
  docker kill --signal KILL "$device" >/dev/null
  phase="$(target "$id" "$device")"
  echo "container killed while the target was: $phase"
  [[ "$phase" != succeeded ]] || fail "the deployment had already finished"
  sleep 2
  docker start "$device" >/dev/null
  wait_for 120 "the deployment to end" deployment_ended "$id"
  expect "deployment after the restart" "$(deployment_state "$id")" succeeded
  wait_for 30 "healthy" healthy_on "$device" "$padded"
  expect "version on the device" "$(link_version "$device")" "$padded"
  expect "nothing left in staging" "$(docker exec "$device" ls -A /var/lib/ultrabotos/staging)" ""
  settle "$device" 1.0.0
}

case_invalid_signature() {
  local work="$logs/signature" device="$test_container-foreign-key" id
  mkdir -p "$work/other" "$work/tampered" "$work/keys"
  # A valid release, signed by a key that nobody trusts.
  "$root/scripts/ubosctl.sh" keygen --out "$work/keys" >/dev/null
  jq '.version = "7.0.0"' "$root/build/releases/1.0.0.in.json" >"$work/in.json"
  "$root/scripts/ubosctl.sh" pack --dir "$root/build/simulator/releases/1.0.0" --manifest-in "$work/in.json" \
    --key "$work/keys/signing.key" --out "$work/other" >/dev/null
  expect "upload signed by a foreign key" "$(upload_status "$work/other")" "422 signature_invalid"
  # One changed byte in a genuine manifest.
  cp "$root/build/releases/1.0.0/"* "$work/tampered/"
  sed -i 's/"version":"1.0.0"/"version":"1.0.7"/' "$work/tampered/manifest.json"
  expect "upload with a changed manifest" "$(upload_status "$work/tampered")" "422 signature_invalid"
  # The device decides for itself: this one trusts only the foreign key, so it must refuse what the server accepts.
  mkdir -p "$work/trusted"
  chmod 0755 "$logs" "$work" "$work/trusted"
  install -m 0644 "$work/keys/"*.pub "$work/trusted/"
  start_test_device "$device" "$work/trusted" valid
  wait_for 60 "$device online" status_is "$device" online
  id="$(single 1.0.0 "$device")"
  wait_for 60 "the deployment to end" deployment_ended "$id"
  expect "target on a device that does not trust the key" "$(target "$id" "$device")" rejected
  echo "message: $(ctl_json deployment show "$id" | jq -r '.targets[0].message')"
  expect "version on that device" "$(device_field "$device" '.current_version // "none" | if . == "" then "none" else . end')" none
  ctl device revoke "$device" >/dev/null
  wait_for 15 "the revoked device to be disconnected" status_is "$device" offline
  echo "ok: revoking the device ended its connection"
  release_available 1.0.0
}

start_test_device() { # ID TRUSTED_KEYS_DIR valid|invalid
  local id="$1" trusted="$2" token
  if [[ "$3" == valid ]]; then
    token="$(ctl token create --device "$id" --ttl 10m)"
  else
    token="$(openssl rand -hex 32)"
  fi
  mkdir -p "$logs/$id"
  jq --arg id "$id" '.device_id = $id' "$generated/devices/ubot-001/agent.json" >"$logs/$id/agent.json"
  printf '%s' "$token" >"$logs/$id/token"
  chmod 0755 "$logs" "$logs/$id"
  chmod 0644 "$logs/$id/agent.json"
  chmod 0640 "$logs/$id/token"
  docker run -d --name "$id" --hostname "$id" --network ubos-net --read-only --cap-drop ALL \
    --cap-add KILL --cap-add NET_ADMIN --cap-add SETGID --cap-add SETUID \
    --security-opt no-new-privileges --group-add "$(id -g)" --memory 512m --cpus 1 --pids-limit 128 \
    --tmpfs /run/ultrabotos:size=16m,mode=0755 --tmpfs /tmp:size=16m,mode=1777 -v "$id-state:/var/lib/ultrabotos" \
    -v "$logs/$id/agent.json:/etc/ultrabotos/agent.json:ro" -v "$logs/$id/token:/etc/ultrabotos/enrollment-token:ro" \
    -v "$secrets/dev-ca.crt:/etc/ultrabotos/ca.crt:ro" -v "$trusted:/etc/ultrabotos/trusted-keys:ro" \
    ultrabotos-device:local >/dev/null
}

case_corrupted_package() {
  local work="$logs/corrupted" device=ubot-003 id before
  mkdir -p "$work"
  cp "$root/build/releases/1.1.0/"* "$work/"
  printf '\x00\xff\x00\xff' | dd of="$work/artifact.tar.gz" bs=1 seek=4096 conv=notrunc status=none
  expect "upload of a changed artifact" "$(upload_status "$work")" "422 checksum_mismatch"
  settle "$device" 1.0.0
  before="$(link_version "$device")"
  id="$(ctl_json experiment run corrupted_artifact --device "$device" --duration 60s | jq -er .id)"
  wait_for 120 "the experiment to end" experiment_ended "$id"
  echo "outcome: $(ctl_json experiment show "$id" | jq -r .outcome)"
  expect "bytes changed during the download" "$(ctl_json experiment show "$id" | jq -r .state)" passed
  expect "version on the device" "$(link_version "$device")" "$before"
}
# An unreachable server gives an empty state, which must not count as the end.
experiment_ended() { [[ "$(ctl_json experiment show "$1" | jq -r .state)" =~ ^(passed|failed|aborted)$ ]]; }

case_failing_health_checks() {
  local device=ubot-004 id
  release_available 1.2.0
  settle "$device" 1.0.0
  id="$(single 1.2.0 "$device" 10s)"
  wait_for 90 "the deployment to end" deployment_ended "$id"
  expect "deployment" "$(deployment_state "$id")" rolled_back
  expect "target" "$(target "$id" "$device")" rolled_back
  wait_for 30 "healthy on the previous version" healthy_on "$device" 1.0.0
  expect "version on the device" "$(link_version "$device")" 1.0.0
  expect "release" "$(ctl_json release show 1.2.0 | jq -r .status)" quarantined
}

case_network_interruption() {
  local device=ubot-005 since before after
  settle "$device" 1.0.0
  since="$(utc)"
  before="$(device_field "$device" '[.services[] | {name, pid}] | tojson')"
  docker network disconnect ubos-net "$device"
  wait_for 20 "offline" status_is "$device" offline
  sleep 5
  docker network connect --alias "$device" ubos-net "$device"
  wait_for 30 "online again" healthy_on "$device" 1.0.0
  after="$(device_field "$device" '[.services[] | {name, pid}] | tojson')"
  expect "service processes, not restarted by the loss" "$after" "$before"
  wait_for 15 "agent.reconnected" event_seen "$device" agent.reconnected "$since"
  echo "ok: the agent reported its reconnection"
}

motion_is() { [[ "$(device_field "$1" '.services[] | select(.name == "motion-mock") | .state')" == "$2" ]]; }
case_repeated_crashes() {
  local device=ubot-006 since i pid state
  settle "$device" 1.0.0
  # A clean start gives the service its full restart budget.
  ctl service restart "$device" motion-mock --wait >/dev/null
  wait_for 15 "motion-mock healthy" motion_is "$device" healthy
  since="$(utc)"
  for ((i = 0; i < 12; i++)); do
    state="$(device_field "$device" '.services[] | select(.name == "motion-mock") | .state')"
    if [[ "$state" == failed ]]; then break; fi
    pid="$(docker exec "$device" pidof motion-mock || true)"
    if [[ -n "$pid" ]]; then docker exec "$device" kill -9 "$pid" || true; fi
    sleep 3
  done
  wait_for 40 "motion-mock FAILED" motion_is "$device" failed
  echo "ok: restarts stopped after $(event_count "$device" service.exited "$since") crashes"
  wait_for 10 "service.failed" event_seen "$device" service.failed "$since"
  expect "health with a failed service that is not critical" "$(device_field "$device" .health)" degraded
  expect "operator's restart command" "$(ctl_json service restart "$device" motion-mock --wait | jq -r '.state // .command.state')" succeeded
  wait_for 30 "motion-mock healthy after the operator's restart" motion_is "$device" healthy
  wait_for 15 "$device healthy" healthy_on "$device" 1.0.0
}

case_unregistered_device() {
  local device="$test_container-unknown" since audit answer
  since="$(utc)"
  start_test_device "$device" "$secrets/trusted-keys" invalid
  audit_refusal() {
    audit="$(api GET '/audit?limit=200' | jq -c --arg d "$device" --arg s "$since" \
      '[.items[] | select(.at >= $s and (.target | tostring | contains($d)) and (.outcome == "refused" or .outcome == "denied"))][0] // empty')"
    [[ -n "$audit" ]]
  }
  wait_for 40 "the refusal in the audit log" audit_refusal
  audit_refusal
  echo "ok: refused, $(jq -r '"\(.action) \(.outcome)"' <<<"$audit")"
  expect "device record" "$(ctl_json devices | jq -r --arg d "$device" '[.items[] | select(.id == $d and .status != "never")] | length')" 0
  expect "identity on the device" "$(docker exec "$device" sh -c 'ls /var/lib/ultrabotos/identity/*.crt /var/lib/ultrabotos/identity/*cert* 2>/dev/null | wc -l')" 0
  # Without a client certificate the fleet port ends the TLS session.
  answer="$(docker run --rm --name "$test_container-tls-$$" --network ubos-net -v "$secrets/dev-ca.crt:/ca.crt:ro" \
    --entrypoint sh ultrabotos-tls-probe:local -c \
    'sleep 1 | openssl s_client -connect server:7444 -servername server -CAfile /ca.crt -alpn h2 -tls1_3 2>&1' || true)"
  grep -q 'certificate required' <<<"$answer" || fail "no 'certificate required' alert from :7444"
  echo "ok: :7444 refuses a client without a certificate"
}

case_server_killed_during_rollout() {
  local id pid container restarts devices=(ubot-001 ubot-002 ubot-003 ubot-004)
  for device in "${devices[@]}"; do settle "$device" 1.0.0; done
  id="$(start_deployment 1.1.0 "--strategy canary --canary 1 --concurrency 1 --soak 3s --health-timeout 20s" "${devices[@]}")"
  second_wave() { [[ "$(ctl_json deployment show "$id" | jq '[.targets[] | select(.state == "succeeded")] | length')" -ge 1 ]]; }
  wait_for 60 "the first device to finish" second_wave
  container="$(compose ps -q server)"
  restarts="$(docker inspect -f '{{.RestartCount}}' "$container")"
  pid="$(docker inspect -f '{{.State.Pid}}' "$container")"
  # From outside, like a crash: docker kill would count as a manual stop and suppress the restart.
  kill -9 "$pid" 2>/dev/null || sudo kill -9 "$pid"
  sleep 1
  wait_for 60 "the server to return" server_ready
  (($(docker inspect -f '{{.RestartCount}}' "$container") > restarts)) || fail "Docker did not restart the server"
  echo "ok: server process $pid killed, container restarted by Docker"
  wait_for 180 "the rollout to end" deployment_ended "$id"
  expect "rollout after the crash" "$(deployment_state "$id")" succeeded
  for device in "${devices[@]}"; do wait_for 30 "$device healthy" healthy_on "$device" 1.1.0; done
  expect "one successful attempt per device" "$(ctl_json deployment show "$id" | jq -c '[.targets[].state] | unique')" '["succeeded"]'
  for device in "${devices[@]}"; do settle "$device" 1.0.0; done
}

case_persistence_after_full_restart() {
  local before after query count
  # shellcheck disable=SC2016  # jq variables
  query='{releases: $r.items | map({version, sha256, status}) | sort_by(.version),
    devices: $d.items | map(select(.id | test("^ubot-[0-9]{3}$"))) | map({id, current_version, enrolled_at, cert_not_after}) | sort_by(.id)}'
  snapshot() { jq -nS --argjson r "$(ctl_json release list)" --argjson d "$(ctl_json devices)" "$query"; }
  count="$(fleet_devices | wc -l)"
  before="$(snapshot)"
  local old_deployment
  old_deployment="$(api GET '/deployments?limit=1' | jq -c '.items[0] | {id, version, state, finished_at}')"
  "$root/scripts/down.sh" >/dev/null 2>&1
  expect "containers after down" "$(docker ps -aq --filter label=com.docker.compose.project=ultrabotos | wc -l)" 0
  "$root/scripts/up.sh" --no-build >/dev/null 2>&1
  "$root/scripts/fleet.sh" create "$count"
  after="$(snapshot)"
  [[ "$after" == "$before" ]] || { diff <(echo "$before") <(echo "$after") || true; fail "state differs after the restart"; }
  echo "ok: releases, device versions, enrollment times and certificates are unchanged"
  expect "latest deployment" "$(api GET "/deployments/$(jq -r .id <<<"$old_deployment")" | jq -c '{id, version, state, finished_at}')" "$old_deployment"
}

run_case() { # NAME: runs in a subshell so that one failure does not end the others
  local name="$1" started code
  started="$(now_ms)"
  # Not as an "if" condition: bash ignores errexit there, and a failed step would go unnoticed.
  set +e
  (set -e; "case_$name") >"$logs/$name.log" 2>&1
  code=$?
  set -e
  if [[ "$code" == 0 ]]; then echo passed >"$logs/$name.state"; else echo failed >"$logs/$name.state"; fi
  echo $(($(now_ms) - started)) >"$logs/$name.ms"
  say "$(<"$logs/$name.state")  $name  ($(<"$logs/$name.ms") ms)"
  sed 's/^/          /' "$logs/$name.log"
}

prepare() {
  "$root/scripts/fleet.sh" create 6
  "$root/scripts/build-releases.sh" >/dev/null
  if ! ctl release show "$padded" >/dev/null 2>&1; then
    local dir="$root/build/padded"
    mkdir -p "$dir/bin"
    cp "$root/build/simulator/releases/1.0.0/bin/"* "$dir/bin/"
    # Incompressible, and the same bytes every time.
    openssl enc -aes-128-ctr -nosalt -K 00000000000000000000000000000001 -iv 00000000000000000000000000000000 \
      -in /dev/zero 2>/dev/null | head -c 41943040 >"$dir/padding.bin" || true
    jq --arg v "$padded" '.version = $v | .notes = "System test: 1.0.0 with 40 MiB of padding"' \
      "$root/build/releases/1.0.0.in.json" >"$root/build/padded.in.json"
    "$root/scripts/ubosctl.sh" pack --dir "$dir" --manifest-in "$root/build/padded.in.json" \
      --key "$(compgen -G "$secrets/signing/*.key" | head -1)" --out "$root/build/releases/$padded" >/dev/null
    ctl release upload --dir "$root/build/releases/$padded" >/dev/null
  fi
  docker build -q -t ultrabotos-tls-probe:local - >/dev/null <<'DOCKERFILE'
FROM alpine:3.23
RUN apk add --no-cache openssl
DOCKERFILE
}

selected=("$@")
[[ ${#selected[@]} -gt 0 ]] || selected=("${parallel_cases[@]}" "${serial_cases[@]}")
for name in "${selected[@]}"; do declare -F "case_$name" >/dev/null || die "unknown case $name"; done
wanted() { printf '%s\n' "${selected[@]}" | grep -qx "$1"; }

info="$(run_info "tests/system/run.sh $*")"
prepare
for name in "${parallel_cases[@]}"; do
  if wanted "$name"; then run_case "$name" & fi
done
wait
for name in "${serial_cases[@]}"; do
  if wanted "$name"; then run_case "$name"; fi
done

results='[]'
for name in "${selected[@]}"; do
  results="$(jq -c --arg n "$name" --arg s "$(<"$logs/$name.state")" --argjson ms "$(<"$logs/$name.ms")" --rawfile l "$logs/$name.log" \
    '. + [{case: $n, state: $s, duration_ms: $ms, log: ($l | split("\n") | map(select(. != "")))}]' <<<"$results")"
done
file="$(jq -n --argjson info "$info" --argjson r "$results" '$info + {passed: all($r[]; .state == "passed"), cases: $r}' | save_result system-tests)"
say "$(jq -r '"\([.cases[] | select(.state == "passed")] | length) of \(.cases | length) cases passed"' "$file"), result: $file"
jq -e .passed "$file" >/dev/null
