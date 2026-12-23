#!/usr/bin/env bash
# Checks the Prometheus configuration and rules and runs the rule tests, with promtool from the
# same image that the lab runs.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
image="$(sed -n 's/^ *image: \(prom\/prometheus:.*\)$/\1/p' "$here/../infrastructure/compose.yaml")"
promtool() {
  docker run --rm --name "ubt-infra-promtool-$$" --network none --cap-drop ALL \
    -v "$here/prometheus:/etc/prometheus:ro" --entrypoint promtool "$image" "$@"
}
# The CA file exists only in a running lab, hence the syntax check.
promtool check config --syntax-only /etc/prometheus/prometheus.yml
# Prometheus reaches the server by the name in its certificate; the server listens on the backend network only.
grep -q '^      UBOS_METRICS_ADDR: server-metrics:9464$' "$here/../infrastructure/compose.yaml"
grep -q '^      backend: {aliases: \[server-metrics\]}$' "$here/../infrastructure/compose.yaml"
promtool check rules /etc/prometheus/rules/ultrabotos.yml
promtool test rules /etc/prometheus/tests/ultrabotos_test.yml
