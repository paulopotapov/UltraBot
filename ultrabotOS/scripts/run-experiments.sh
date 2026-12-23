#!/usr/bin/env bash
# Runs all ten fault experiments and stores every result as the server recorded it.
#
#   scripts/run-experiments.sh [--repeat N] [--devices N] [--parallel N] [--kinds a,b,c]
#
# Defaults: 3 repetitions, 10 devices, 4 at a time. An experiment occupies one device, so experiments
# on different devices run side by side. server_interruption affects every device and runs alone.
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
need docker jq curl
repeat=3 count=10 parallel=4
kinds=process_kill,process_hang,network_loss,network_delay,cpu_stress,memory_pressure,sensor_disconnect,corrupted_artifact,failed_startup,server_interruption
arguments="$*"
while [[ $# -gt 0 ]]; do
  [[ $# -ge 2 ]] || die "$1 needs a value"
  case "$1" in
    --repeat) repeat="$2" ;;
    --devices) count="$2" ;;
    --parallel) parallel="$2" ;;
    --kinds) kinds="$2" ;;
    *) die "unknown option $1" ;;
  esac
  shift 2
done
for number in "$repeat" "$count" "$parallel"; do
  [[ "$number" =~ ^[1-9][0-9]*$ ]] || die "not a positive number: $number"
done
((parallel <= count)) || parallel="$count"
info="$(run_info "scripts/run-experiments.sh $arguments")"
work="$(mktemp -d)"
trap 'rm -rf "${work:?}"' EXIT

parameters() { # KIND: duration, magnitude and service that suit the 512 MB, one core virtual device
  case "$1" in
    process_kill) echo "--service nav-core --duration 1s" ;;
    process_hang) echo "--service nav-core --duration 10s" ;;
    network_loss) echo "--duration 10s" ;;
    network_delay) echo "--duration 10s --magnitude 400" ;;
    cpu_stress) echo "--duration 15s --magnitude 100" ;;
    memory_pressure) echo "--duration 10s --magnitude 256" ;;
    sensor_disconnect) echo "--duration 6s" ;;
    corrupted_artifact | failed_startup) echo "--duration 60s" ;;
    server_interruption) echo "--duration 10s" ;;
    *) die "unknown experiment kind $1" ;;
  esac
}
# An unreachable server gives an empty state, which must not count as the end.
experiment_ended() { [[ "$(ctl_json experiment show "$1" | jq -r .state)" =~ ^(passed|failed|aborted)$ ]]; }
device_ready() { [[ "$(device_field "$1" '"\(.status) \(.health)"')" == "online healthy" ]]; }

run_one() { # NUMBER KIND DEVICE
  local number="$1" kind="$2" device="$3" id error="" file flags
  file="$work/$(printf '%04d' "$number").json"
  read -ra flags <<<"$(parameters "$kind")"
  if ! wait_for 90 "$device healthy before $kind" device_ready "$device"; then
    error="$device was not healthy before the experiment"
  elif ! id="$(ctl_json experiment run "$kind" --device "$device" "${flags[@]}" | jq -er .id)"; then
    error="the server refused the experiment"
  elif ! wait_for 240 "$kind on $device" experiment_ended "$id"; then
    error="no result within 240 s"
  fi
  if [[ -n "$error" ]]; then
    jq -n --arg k "$kind" --arg d "$device" --arg e "$error" '{kind: $k, device_id: $d, state: "not_run", outcome: $e}' >"$file"
  else
    ctl_json experiment show "$id" >"$file"
  fi
  say "$(jq -r '"\(.state)  \(.kind) on \(.device_id): detection \(.detection_ms // "-") ms, recovery \(.recovery_ms // "-") ms. \(.outcome)"' "$file")"
}

number=0 parallel_jobs=() alone=()
IFS=, read -ra kind_list <<<"$kinds"
for ((r = 1; r <= repeat; r++)); do
  for kind in "${kind_list[@]}"; do
    parameters "$kind" >/dev/null
    number=$((number + 1))
    if [[ "$kind" == server_interruption ]]; then alone+=("$number $kind"); else parallel_jobs+=("$number $kind"); fi
  done
done

# Worker w owns the devices w, w+parallel, ... and uses them in turn, so no device has two at once.
worker() {
  local w="$1" i turn=0 owned=() d number kind
  for ((d = w; d < count; d += parallel)); do owned+=("$(device_id $((d + 1)))"); done
  for ((i = w; i < ${#parallel_jobs[@]}; i += parallel)); do
    read -r number kind <<<"${parallel_jobs[i]}"
    run_one "$number" "$kind" "${owned[turn % ${#owned[@]}]}"
    turn=$((turn + 1))
  done
}
workers=()
for ((w = 0; w < parallel; w++)); do
  worker "$w" &
  workers+=($!)
done
for pid in "${workers[@]}"; do wait "$pid"; done
for job in "${alone[@]}"; do
  read -r number kind <<<"$job"
  run_one "$number" "$kind" "$(device_id 1)"
done

file="$(jq -s --argjson info "$info" --argjson parallel "$parallel" --argjson devices "$count" '
  def pct(p): sort | if length == 0 then null else .[((length * p) | ceil) - 1] end;
  . as $all | $info + {devices: $devices, parallel: $parallel,
    summary: ($all | group_by(.kind) | map({kind: .[0].kind, runs: length,
      passed: (map(select(.state == "passed")) | length),
      detection_p50_ms: (map(.detection_ms | values) | pct(0.5)), detection_max_ms: (map(.detection_ms | values) | max),
      recovery_p50_ms: (map(.recovery_ms | values) | pct(0.5)), recovery_max_ms: (map(.recovery_ms | values) | max)})),
    passed: all($all[]; .state == "passed"), experiments: $all}' "$work"/*.json | save_result experiments)"
jq -r '.summary[] | [.kind, "\(.passed)/\(.runs)", .detection_p50_ms // "-", .detection_max_ms // "-", .recovery_p50_ms // "-", .recovery_max_ms // "-"] | @tsv' "$file" |
  column -t -N KIND,PASSED,DETECT_P50_MS,DETECT_MAX_MS,RECOVER_P50_MS,RECOVER_MAX_MS
say "result: $file"
jq -e .passed "$file" >/dev/null
