#!/usr/bin/env bash
# The main demonstration, with ten devices and checks at every step:
#   1. all ten run 1.0.0 and are healthy
#   2. 1.1.0 goes to one canary, stays healthy and continues to the other nine
#   3. 1.2.0 goes to one canary, fails its health check there, the rollout stops, the canary returns
#      to 1.1.0, the other nine are never touched, and all ten are verified healthy on 1.1.0
#
#   scripts/scenario-rollout.sh [DEVICES]      default 10
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
need docker jq curl
count="${1:-10}"
if ! [[ "$count" =~ ^[0-9]+$ ]] || ((count < 3)); then die "usage: scenario-rollout.sh [DEVICES], at least 3"; fi

info="$(run_info "scripts/scenario-rollout.sh $count")"
checks='[]'
check() { # NAME CONDITION_EXIT_CODE DETAIL
  local ok=true
  [[ "$2" == 0 ]] || ok=false
  checks="$(jq -c --arg n "$1" --argjson ok "$ok" --arg d "$3" '. + [{name: $n, passed: $ok, detail: $d}]' <<<"$checks")"
  say "$([[ "$ok" == true ]] && echo PASS || echo FAIL)  $1: $3"
}
holds() { jq -e "$2" >/dev/null <<<"$1" && echo 0 || echo 1; }

"$root/scripts/fleet.sh" create "$count"
"$root/scripts/build-releases.sh"
for version in 1.0.0 1.1.0 1.2.0; do release_available "$version"; done
say "step 1: $count devices on 1.0.0"
bring_fleet_to 1.0.0 "$count"
mapfile -t devices < <(for ((i = 1; i <= count; i++)); do device_id "$i"; echo; done)
check "baseline" 0 "$count devices healthy on 1.0.0"

say "step 2: canary rollout of 1.1.0"
good="$(start_deployment 1.1.0 '{"strategy":"canary","canary_count":1,"concurrency":3,"soak_ms":5000,"health_timeout_ms":20000}' "${devices[@]}")"
wait_for 300 "deployment $good" deployment_ended "$good"
good_result="$(api GET "/deployments/$good")"
check "1.1.0 succeeds everywhere" "$(holds "$good_result" '.state == "succeeded" and all(.targets[]; .state == "succeeded")')" \
  "$(jq -r '"\(.state), \([.targets[] | select(.state == "succeeded")] | length) of \(.targets | length) targets"' <<<"$good_result")"
check "canary first" "$(holds "$good_result" '
  ([.targets[] | select(.wave == 0)] | length) == 1 and
  ([.targets[] | select(.wave == 0) | .finished_at] | max) <= ([.targets[] | select(.wave > 0) | .started_at] | min)')" \
  "the other targets started after the canary had finished"
wait_for 30 "devices healthy on 1.1.0" fleet_healthy_on 1.1.0 "$count"
check "fleet healthy on 1.1.0" 0 "$count devices"

say "step 3: canary rollout of 1.2.0, which is known to be bad"
bad="$(start_deployment 1.2.0 '{"strategy":"canary","canary_count":1,"concurrency":3,"soak_ms":5000,"health_timeout_ms":12000}' "${devices[@]}")"
wait_for 180 "deployment $bad" deployment_ended "$bad"
bad_result="$(api GET "/deployments/$bad")"
check "1.2.0 stops and is rolled back" "$(holds "$bad_result" '.state == "rolled_back"')" \
  "$(jq -r '"\(.state): \(.state_reason)"' <<<"$bad_result")"
check "canary rolled back on the device" "$(holds "$bad_result" '[.targets[] | select(.wave == 0)] | length == 1 and .[0].state == "rolled_back"')" \
  "$(jq -r '.targets[] | select(.wave == 0) | "\(.device_id) \(.state): \(.message)"' <<<"$bad_result")"
check "other devices untouched" "$(holds "$bad_result" 'all(.targets[] | select(.wave > 0); .state == "skipped" or .state == "pending")')" \
  "$(jq -r '[.targets[] | select(.wave > 0) | .state] | group_by(.) | map("\(length) \(.[0])") | join(", ")' <<<"$bad_result")"
release="$(api GET /releases/1.2.0)"
check "1.2.0 is quarantined" "$(holds "$release" '.status == "quarantined"')" "$(jq -r '"\(.status): \(.quarantine_reason)"' <<<"$release")"
healthy=0
wait_for 30 "devices healthy on 1.1.0" fleet_healthy_on 1.1.0 "$count" || healthy=1
check "all devices healthy on 1.1.0 after the rollback" "$healthy" "$(api GET /devices |
  jq -r '[.items[] | select(.status == "online") | "\(.current_version) \(.health)"] | group_by(.) | map("\(length) x \(.[0])") | join(", ")')"
# The server's view could be wrong, so ask the canary's own file system too.
canary="$(jq -r '.targets[] | select(.wave == 0) | .device_id' <<<"$bad_result")"
link="$(docker exec "$canary" readlink /var/lib/ultrabotos/current || true)"
check "canary's current link" "$([[ "${link##*/}" == 1.1.0 ]] && echo 0 || echo 1)" "$canary: $link"

file="$(jq -n --argjson info "$info" --argjson checks "$checks" --argjson good "$good_result" --argjson bad "$bad_result" \
  '$info + {devices: ($good.targets | length), checks: $checks, passed: all($checks[]; .passed), deployments: [$good, $bad]}' |
  save_result scenario-rollout)"
say "result: $file"
jq -e .passed "$file" >/dev/null
