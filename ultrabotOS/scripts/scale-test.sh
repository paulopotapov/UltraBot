#!/usr/bin/env bash
# Grows the fleet step by step, measures each size and stops before the machine is in trouble.
#
#   scripts/scale-test.sh [SIZES...]          default: 10 20 30 40 50
#
# Stops when less than UBOS_MIN_FREE_MB (3000) of memory or 3 GB of disk is available, the CPUs are more
# than UBOS_MAX_CPU_PCT (85) busy, or a device is offline. Returns to the original size afterwards.
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
need docker jq curl
sizes=("$@")
[[ ${#sizes[@]} -gt 0 ]] || sizes=(10 20 30 40 50)
for size in "${sizes[@]}"; do [[ "$size" =~ ^[0-9]+$ ]] || die "sizes must be numbers"; done
min_free_mb="${UBOS_MIN_FREE_MB:-3000}" max_cpu="${UBOS_MAX_CPU_PCT:-85}" seconds="${UBOS_SAMPLE_S:-20}"
info="$(run_info "scripts/scale-test.sh ${sizes[*]}")"
original="$(fleet_devices | wc -l)"

free_mb() { awk '/^MemAvailable/ {printf "%d", $2 / 1024}' /proc/meminfo; }
disk_mb() { df --output=avail -m "$root" | tail -1 | tr -d ' '; }
cpu_ticks() { awk '/^cpu / {print $2+$3+$4+$6+$7+$8+$9, $5}' /proc/stat; }

trap '"$root/scripts/fleet.sh" shrink "$original"' EXIT  # also after a failure or on an empty lab

steps='[]' reason="all sizes measured"
for size in "${sizes[@]}"; do
  if (($(free_mb) < min_free_mb)); then reason="stopped before $size devices: $(free_mb) MB of memory available"; break; fi
  if (($(disk_mb) < 3000)); then reason="stopped before $size devices: $(disk_mb) MB of disk available"; break; fi
  started="$(now_ms)"
  if ! "$root/scripts/fleet.sh" create "$size"; then reason="$size devices did not all come online"; break; fi
  join_ms=$(($(now_ms) - started))
  mapfile -t todo < <(devices_not_on 1.0.0 "$size")
  deploy_ms=null
  if [[ ${#todo[@]} -gt 0 ]]; then
    started="$(now_ms)"
    bring_fleet_to 1.0.0 "$size"
    deploy_ms=$(($(now_ms) - started))
  fi
  sleep 10
  read -r busy0 idle0 < <(cpu_ticks)
  sleep "$seconds"
  read -r busy1 idle1 < <(cpu_ticks)
  cpu=$(((busy1 - busy0) * 100 / (busy1 - busy0 + idle1 - idle0)))
  containers="$(docker stats --no-stream --format '{{json .}}' | jq -sc '
    def mb: capture("^(?<n>[0-9.]+)(?<u>[A-Za-z]+)") | (.n | tonumber) * ({B: 0.000001, KiB: 0.001024, MiB: 1.048576, GiB: 1073.741824}[.u]);
    map({name: .Name, cpu: (.CPUPerc | rtrimstr("%") | tonumber), mem: (.MemUsage | split(" / ")[0] | mb), pids: (.PIDs | tonumber)})
    | {server: (map(select(.name == "ultrabotos-server-1")) | .[0] | {cpu_pct: .cpu, mem_mb: .mem}),
       postgres: (map(select(.name == "ultrabotos-postgres-1")) | .[0] | {cpu_pct: .cpu, mem_mb: .mem}),
       devices: (map(select(.name | startswith("ubot-"))) | {count: length, cpu_pct_total: (map(.cpu) | add), mem_mb_total: (map(.mem) | add),
         mem_mb_mean: ((map(.mem) | add) / length), pids_total: (map(.pids) | add)})}')"
  fleet="$(ctl_json devices | jq -c --argjson n "$size" '
    def pct(p): sort | if length == 0 then null else .[((length * p) | ceil) - 1] end;
    [.items[] | select(.id | test("^ubot-[0-9]{3}$")) | select((.id[5:] | tonumber) <= $n)]
    | {online: (map(select(.status == "online")) | length), healthy: (map(select(.health == "healthy")) | length),
       rtt_p50_ms: (map(.rtt_ms | values) | pct(0.5)), rtt_p95_ms: (map(.rtt_ms | values) | pct(0.95))}')"
  step="$(jq -nc --argjson size "$size" --argjson join "$join_ms" --argjson deploy "$deploy_ms" --argjson deployed "${#todo[@]}" \
    --argjson cpu "$cpu" --argjson free "$(free_mb)" --argjson disk "$(disk_mb)" --arg load "$(cut -d' ' -f1 /proc/loadavg)" \
    --argjson c "$containers" --argjson f "$fleet" --argjson s "$seconds" \
    '{devices: $size, join_ms: $join, deployed_devices: $deployed, deploy_ms: $deploy, sample_s: $s, host_cpu_busy_pct: $cpu,
      host_mem_available_mb: $free, host_disk_available_mb: $disk, load1: ($load | tonumber)} + $f + {containers: $c}')"
  steps="$(jq -c --argjson s "$step" '. + [$s]' <<<"$steps")"
  say "$(jq -r '"\(.devices) devices: \(.online) online, \(.healthy) healthy, cpu \(.host_cpu_busy_pct)%, \(.host_mem_available_mb) MB available, rtt p95 \(.rtt_p95_ms) ms"' <<<"$step")"
  if jq -e '.online < .devices' >/dev/null <<<"$step"; then reason="stopped at $size devices: some are offline"; break; fi
  if ((cpu > max_cpu)); then reason="stopped at $size devices: CPUs ${cpu}% busy"; break; fi
done

file="$(jq -n --argjson info "$info" --argjson steps "$steps" --arg reason "$reason" \
  --argjson min "$min_free_mb" --argjson max "$max_cpu" \
  '$info + {limits: {min_free_mb: $min, max_cpu_pct: $max}, stop_reason: $reason, steps: $steps}' | save_result scale)"
say "$reason"
say "result: $file"
