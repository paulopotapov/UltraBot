#!/usr/bin/env bash
# Deploys a release and follows it to the end. Exits non-zero unless it succeeds.
#
#   scripts/deploy.sh VERSION [DEVICE_ID...]      canary first, then waves of two; no ids means all
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
need jq curl
[[ $# -ge 1 ]] || die "usage: deploy.sh VERSION [DEVICE_ID...]"
version="$1"
shift
id="$(start_deployment "$version" '{"strategy":"canary","canary_count":1,"concurrency":2}' "$@")"
say "deployment $id of $version started"
last=""
while true; do
  deployment="$(api GET "/deployments/$id")"
  line="$(jq -r '"\(.state)  " + ([.targets[].state] | group_by(.) | map("\(.[0])=\(length)") | join(" "))' <<<"$deployment")"
  if [[ "$line" != "$last" ]]; then say "$line"; last="$line"; fi
  case "$(jq -r .state <<<"$deployment")" in
    succeeded) exit 0 ;;
    failed | cancelled | rolled_back)
      jq -r '"reason: \(.state_reason)", (.targets[] | select(.state != "succeeded") | "  \(.device_id) \(.state): \(.message)")' <<<"$deployment"
      exit 1
      ;;
  esac
  sleep 1
done
