#!/usr/bin/env bash
# Stores the server's own figures and reports next to the raw results in benchmarks/results/:
# experiment summary, fleet metrics, every experiment and deployment, and the image sizes.
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
need docker jq curl
work="$(mktemp -d)"
trap 'rm -rf "${work:?}"' EXIT
run_info "scripts/collect-results.sh" >"$work/info"
api GET /overview >"$work/overview"
api GET /experiments/summary >"$work/summary"
api GET '/metrics/fleet?range=24h' >"$work/fleet"
api GET '/experiments?limit=500' >"$work/experiments"
api GET '/deployments?limit=500' >"$work/deployments"
docker image inspect ultrabotos-server:local ultrabotos-device:local |
  jq 'map({image: .RepoTags[0], bytes: .Size})' >"$work/images"
jq -n --slurpfile info "$work/info" --slurpfile o "$work/overview" --slurpfile s "$work/summary" --slurpfile f "$work/fleet" \
  --slurpfile e "$work/experiments" --slurpfile d "$work/deployments" --slurpfile i "$work/images" \
  '$info[0] + {image_sizes: $i[0], overview: $o[0], experiment_summary: $s[0], fleet_metrics: $f[0],
    experiments: $e[0].items, deployments: $d[0].items}' | save_result server-snapshot
