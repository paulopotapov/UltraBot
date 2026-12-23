#!/usr/bin/env bash
# Runs shellcheck on every script of the parts that ship scripts and checks the compose file syntax.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
mapfile -t files < <(find scripts security observability tests -name '*.sh' -not -name '._*' | sort)
shellcheck -x -P . "${files[@]}"
docker compose -f infrastructure/compose.yaml config --quiet
echo "lint: ${#files[@]} scripts and the compose file are clean"
