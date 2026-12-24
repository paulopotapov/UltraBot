#!/usr/bin/env bash
# Resolves env/DISTRO.yaml again and writes env/DISTRO.lock. Needs micromamba.
set -euo pipefail
distro="${1:?jazzy or humble}"
env="$(cd "$(dirname "${BASH_SOURCE[0]}")/../env" && pwd)"
prefix="$(mktemp -d)/env"
trap 'rm -rf "$(dirname "$prefix")"' EXIT
micromamba create --yes --quiet --prefix "$prefix" --file "$env/$distro.yaml"
micromamba env export --prefix "$prefix" --explicit >"$env/$distro.lock"
