#!/usr/bin/env bash
# Creates and grows the virtual fleet. Each device is one container with its own identity volume,
# hostname, configuration and enrollment token.
#
#   scripts/fleet.sh create N   make sure ubot-001 .. ubot-N exist, are enrolled and online
#   scripts/fleet.sh shrink N   remove the devices above N, with their volumes
#   scripts/fleet.sh list
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
need docker jq curl

write_compose() {
  local id
  {
    cat <<'YAML'
# Written by scripts/fleet.sh. Do not edit.
x-device: &device
  image: ultrabotos-device:local
  restart: unless-stopped
  read_only: true
  tmpfs:
    - /run/ultrabotos:size=16m,mode=0755
    - /tmp:size=16m,mode=1777
  networks: [ubos-net]
  security_opt: ["no-new-privileges:true"]
  cap_drop: [ALL]
  # SETUID/SETGID: start services as an unprivileged user. KILL: stop them again. CHOWN: give them
  # their folders. NET_ADMIN: network faults inside this container's own network namespace.
  cap_add: [CHOWN, KILL, NET_ADMIN, SETGID, SETUID]
YAML
    printf '  group_add: ["%s"]\n' "$(id -g)"
    cat <<'YAML'
  mem_limit: 512m
  memswap_limit: 512m
  cpus: 1.0
  pids_limit: 128
  ulimits: {nofile: 4096, core: 0}
  stop_grace_period: 20s
  logging:
    driver: json-file
    options: {max-size: 5m, max-file: "2"}

services:
YAML
    for id in "$@"; do
      cat <<YAML
  $id:
    <<: *device
    container_name: $id
    hostname: $id
    volumes:
      - $id-state:/var/lib/ultrabotos
      - $generated/devices/$id/agent.json:/etc/ultrabotos/agent.json:ro
      - $secrets/devices/$id.token:/etc/ultrabotos/enrollment-token:ro
      - $secrets/dev-ca.crt:/etc/ultrabotos/ca.crt:ro
      - $secrets/trusted-keys:/etc/ultrabotos/trusted-keys:ro
YAML
    done
    echo
    echo "volumes:"
    for id in "$@"; do printf '  %s-state:\n' "$id"; done
  } >"$generated/devices.yaml.new"
  mv "$generated/devices.yaml.new" "$generated/devices.yaml"
}

fleet_online() {
  local want="$1" online i
  online="$(api GET /devices | jq -r '.items[] | select(.status == "online") | .id')"
  for ((i = 1; i <= want; i++)); do grep -qx "$(device_id "$i")" <<<"$online" || return 1; done
}

create() {
  local count="$1" i id wanted=() missing=() all=() known
  known="$(api GET '/devices' | jq -r '.items[] | select(.status != "never") | .id')"
  for ((i = 1; i <= count; i++)); do
    id="$(device_id "$i")"
    wanted+=("$id")
    if ! grep -qx "$id" <<<"$known" || [[ ! -s "$generated/devices/$id/agent.json" ]] ||
      ! docker volume inspect "ultrabotos_$id-state" >/dev/null 2>&1; then
      missing+=("$id")
    fi
  done
  if [[ ${#missing[@]} -gt 0 ]]; then "$root/scripts/register.sh" "${missing[@]}"; fi
  mapfile -t all < <(fleet_devices)
  write_compose "${all[@]}"
  COMPOSE_PARALLEL_LIMIT=4 compose --progress quiet up -d --no-deps --no-build "${wanted[@]}"
  wait_for $((60 + count)) "$count devices online" fleet_online "$count"
  say "$count devices online, ${#missing[@]} newly registered"
}

shrink() {
  local count="$1" id keep=() drop=()
  while read -r id; do
    if ((10#${id#ubot-} > count)); then drop+=("$id"); else keep+=("$id"); fi
  done < <(fleet_devices)
  [[ ${#drop[@]} -gt 0 ]] || { say "nothing to remove"; return; }
  compose --progress quiet rm --stop --force "${drop[@]}" >/dev/null
  for id in "${drop[@]}"; do
    docker volume rm "ultrabotos_${id:?}-state" >/dev/null
    rm -f "${generated:?}/devices/${id:?}/agent.json" "${secrets:?}/devices/${id:?}.token"
    rmdir "$generated/devices/$id"
  done
  if [[ ${#keep[@]} -gt 0 ]]; then write_compose "${keep[@]}"; else rm -f "${generated:?}/devices.yaml"; fi
  say "removed ${#drop[@]} devices; their records stay in the server's history"
}

case "${1:-}" in
  create | shrink)
    if ! [[ "${2:-}" =~ ^[0-9]{1,3}$ ]] || ((10#$2 > 200)); then die "usage: fleet.sh $1 N (0 to 200)"; fi
    if [[ "$1" == create ]]; then
      ((10#$2 > 0)) || die "create needs at least 1"
      docker image inspect ultrabotos-device:local >/dev/null 2>&1 || die "device image missing: run scripts/up.sh"
    fi
    "$1" "$((10#$2))"
    ;;
  list)
    api GET /devices |
      jq -r '.items[] | [.id, .status, .health, .current_version // "-", (.rtt_ms // "-" | tostring)] | @tsv' | column -t
    ;;
  *) die "usage: fleet.sh create N | shrink N | list" ;;
esac
