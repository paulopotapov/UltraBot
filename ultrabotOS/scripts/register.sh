#!/usr/bin/env bash
# Registers devices: writes their agent configuration and a fresh one-time enrollment token.
#
#   scripts/register.sh ubot-001 [ubot-002 ...]
#
# A device that already has an identity keeps it; the token is only read by an agent without one.
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
need jq curl

[[ $# -gt 0 ]] || die "usage: register.sh DEVICE_ID..."
for id in "$@"; do
  [[ "$id" =~ ^[a-z0-9][a-z0-9-]{2,62}$ ]] || die "invalid device id: $id"
done

mkdir -p "$generated/devices" "$secrets/devices"
chmod 0700 "$secrets/devices"
for id in "$@"; do
  mkdir -p "$generated/devices/$id"
  jq -n --arg id "$id" '{
    device_id: $id, profile: "ultrabot-virtual", virtual: true,
    enroll_addr: "server:7443", fleet_addr: "server:7444", server_name: "server",
    ca_file: "/etc/ultrabotos/ca.crt", enrollment_token_file: "/etc/ultrabotos/enrollment-token",
    trusted_keys_dir: "/etc/ultrabotos/trusted-keys", state_dir: "/var/lib/ultrabotos",
    run_dir: "/run/ultrabotos", service_user: "ubos-svc", log_level: "info"}' \
    >"$generated/devices/$id/agent.json"
  chmod 0644 "$generated/devices/$id/agent.json"

  token_file="$secrets/devices/$id.token"
  token="$(api POST /enrollment-tokens "$(jq -n --arg id "$id" '{device_id: $id, virtual: true, ttl_s: 3600}')" | jq -er .token)"
  # Readable by the group so that the agent, root without any DAC capability, can read it through
  # group_add. On the host the folder is 0700. Written in place because it is bind-mounted as a file.
  [[ -e "$token_file" ]] || install -m 0640 /dev/null "$token_file"
  printf '%s' "$token" >"$token_file"
  chmod 0640 "$token_file"
done
say "registered: $*"
