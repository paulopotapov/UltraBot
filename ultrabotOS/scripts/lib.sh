# shellcheck shell=bash
# Shared by the scripts in this folder: source it, do not run it.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
secrets="${UBOS_SECRETS_DIR:-$root/secrets}"
generated="$root/infrastructure/generated"
https_port="${UBOS_HTTPS_PORT:-8443}"
server_url="https://localhost:$https_port"
export UBOS_SECRETS_DIR="$secrets"
UBOS_UID="$(id -u)"
export UBOS_UID
# shellcheck disable=SC2034  # used by the scripts that source this file
release_versions=(1.0.0 1.1.0 1.2.0 1.9.0)

die() { echo "${0##*/}: $*" >&2; exit 1; }
say() { printf '%s  %s\n' "$(date -u +%H:%M:%S)" "$*"; }
now_ms() { date +%s%3N; }

need() {
  local tool
  for tool in "$@"; do command -v "$tool" >/dev/null || die "$tool is required"; done
}

# Every docker compose call goes through here, so that all of them see the same project.
compose() {
  local files=(-f "$root/infrastructure/compose.yaml")
  if [[ -s "$generated/devices.yaml" ]]; then files+=(-f "$generated/devices.yaml"); fi
  docker compose -p ultrabotos --project-directory "$root/infrastructure" "${files[@]}" "$@"
}

# ubosctl as one of the three lab users. The session token stays in a 0600 file.
ctl_as() {
  local role="$1" token
  shift
  token="$secrets/$role.token"
  if [[ ! -s "$token" ]] || [[ -n "$(find "$token" -mmin +600)" ]]; then login "$role"; fi
  "$root/scripts/ubosctl.sh" --server "$server_url" --ca-file "$secrets/dev-ca.crt" --token-file "$token" "$@"
}
ctl() { ctl_as admin "$@"; }
ctl_json() { ctl_as admin --json "$@"; }

login() {
  local role="$1"
  "$root/scripts/ubosctl.sh" --server "$server_url" --ca-file "$secrets/dev-ca.crt" \
    --token-file "$secrets/$role.token" login --username "$role" --password-file "$secrets/${role}_password" >/dev/null
  chmod 0600 "$secrets/$role.token"
}

# api METHOD PATH [JSON]: for routes that ubosctl has no command for. Prints the body, fails on an error status.
api() {
  local method="$1" path="$2" body="${3:-}" token args=()
  [[ -s "$secrets/admin.token" ]] || login admin
  token="$(<"$secrets/admin.token")"
  if [[ -n "$body" ]]; then args=(-H 'Content-Type: application/json' --data-binary "$body"); fi
  # The header goes through a file descriptor to keep the token out of the process list.
  curl -sS --fail-with-body --max-time 30 --cacert "$secrets/dev-ca.crt" -X "$method" \
    -H @<(printf 'Authorization: Bearer %s\n' "$token") "${args[@]}" "$server_url/api/v1$path"
}

# wait_for SECONDS DESCRIPTION COMMAND...: polls until the command succeeds.
wait_for() {
  local limit="$1" what="$2" deadline
  shift 2
  deadline=$((SECONDS + limit))
  until "$@" >/dev/null 2>&1; do
    if ((SECONDS >= deadline)); then
      echo "timed out after ${limit}s waiting for: $what" >&2
      return 1
    fi
    sleep 0.5
  done
}

server_ready() { curl -fsS --max-time 3 --cacert "$secrets/dev-ca.crt" "$server_url/healthz"; }

device_id() { printf 'ubot-%03d' "$1"; }

# device_field ID JQ_FILTER
device_field() { api GET "/devices/$1" | jq -r "$2"; }

fleet_devices() { # ids of the generated devices, one per line
  [[ -d "$generated/devices" ]] || return 0
  find "$generated/devices" -mindepth 1 -maxdepth 1 -type d -printf '%f\n' | sort
}

# run_info COMMAND_LINE: what is needed to repeat and judge a measurement.
run_info() {
  jq -n --arg command "$1" --arg started_at "$(date -u +%FT%TZ)" \
    --arg commit "$(git -C "$root" rev-parse HEAD)" \
    --argjson modified "$(git -C "$root" status --porcelain -- . | jq -Rsc 'split("\n") | map(select(. != "")) | length')" \
    --arg cpu "$(sed -n 's/^model name[^:]*: //p' /proc/cpuinfo | head -1)" --argjson cpus "$(nproc)" \
    --argjson mem_kb "$(awk '/^MemTotal/ {print $2}' /proc/meminfo)" --arg kernel "$(uname -r)" \
    --arg docker "$(docker version --format '{{.Server.Version}}')" \
    --arg server_image "$(docker image inspect -f '{{.Id}}' ultrabotos-server:local 2>/dev/null || true)" \
    --arg device_image "$(docker image inspect -f '{{.Id}}' ultrabotos-device:local 2>/dev/null || true)" \
    '{command: $command, started_at: $started_at, commit: $commit, uncommitted_files: $modified,
      machine: {cpu: $cpu, cpus: $cpus, mem_total_mb: ($mem_kb / 1024 | floor), kernel: $kernel, docker: $docker},
      images: {server: $server_image, device: $device_image}}'
}

# save_result NAME < JSON: stores one raw result file and prints its path.
save_result() {
  local file
  file="$root/benchmarks/results/$1-$(date -u +%Y%m%dT%H%M%SZ).json"
  mkdir -p "$(dirname "$file")"
  jq . >"$file.part"
  mv "$file.part" "$file"
  echo "$file"
}

deployment_state() { api GET "/deployments/$1" | jq -r .state; }
deployment_ended() { [[ "$(deployment_state "$1")" =~ ^(succeeded|failed|cancelled|rolled_back)$ ]]; }

# start_deployment VERSION JSON_OVERRIDES [DEVICE...]: prints the id. Without devices it targets all.
start_deployment() {
  local version="$1" overrides="$2" devices
  shift 2
  devices="$(printf '%s\n' "$@" | jq -Rsc 'split("\n") | map(select(. != ""))')"
  api POST /deployments "$(jq -nc --arg version "$version" --argjson o "$overrides" --argjson d "$devices" \
    '{version: $version} + (if ($d | length) > 0 then {device_ids: $d} else {all: true} end) + $o')" | jq -er .id
}

# devices_not_on VERSION COUNT: which of ubot-001..COUNT run something else.
devices_not_on() {
  api GET /devices | jq -r --arg v "$1" --argjson n "$2" \
    '.items[] | select(.id | test("^ubot-[0-9]{3}$")) | select((.id[5:] | tonumber) <= $n and .current_version != $v) | .id'
}
fleet_healthy_on() { # VERSION COUNT
  [[ "$(api GET /devices | jq --arg v "$1" --argjson n "$2" '[.items[] | select(.id | test("^ubot-[0-9]{3}$"))
    | select((.id[5:] | tonumber) <= $n and .current_version == $v and .status == "online" and .health == "healthy")] | length')" == "$2" ]]
}

# bring_fleet_to VERSION COUNT: a plain rolling deployment to the devices that need it.
bring_fleet_to() {
  local version="$1" count="$2" todo id
  mapfile -t todo < <(devices_not_on "$version" "$count")
  if [[ ${#todo[@]} -gt 0 ]]; then
    id="$(start_deployment "$version" '{"strategy":"rolling","concurrency":5,"soak_ms":0,"health_timeout_ms":30000}' "${todo[@]}")"
    wait_for 300 "deployment $id of $version" deployment_ended "$id"
    [[ "$(deployment_state "$id")" == succeeded ]] || die "deployment $id of $version ended $(deployment_state "$id")"
  fi
  wait_for 60 "$count devices healthy on $version" fleet_healthy_on "$version" "$count"
}

# A failed rollout quarantines its release on purpose; a repeated demonstration has to lift that.
release_available() {
  if [[ "$(api GET "/releases/$1" | jq -r .status)" == quarantined ]]; then
    api POST "/releases/$1/release" >/dev/null
  fi
}
