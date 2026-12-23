#!/usr/bin/env bash
# Compiles the virtual robot services, packs and signs releases 1.0.0, 1.1.0, 1.2.0 and 1.9.0 into
# build/releases/, and uploads those that the server does not have.
#
#   scripts/build-releases.sh [--no-upload]
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
need jq cmake

upload=yes
case "${1:-}" in "") ;; --no-upload) upload=no ;; *) die "usage: build-releases.sh [--no-upload]" ;; esac

declare -A notes=(
  [1.0.0]="Baseline: raw lidar distance"
  [1.1.0]="Filtered lidar distance, battery runtime estimate and obstacle zones"
  [1.2.0]="Known bad: nav-core starts but its self-check fails"
  [1.9.0]="lab:failed-startup"
)
simulator="$root/device-simulator"
out="$root/build/releases"
key=("$secrets"/signing/*.key)
[[ -s "${key[0]}" ]] || die "no signing key: run security/setup.sh"

cmake -S "$simulator" -B "$root/build/simulator" -DUBOS_SIM_TESTS=OFF >/dev/null
cmake --build "$root/build/simulator" -j2 >/dev/null

# The commit time instead of the clock, so that the same source gives the same signed bytes.
SOURCE_DATE_EPOCH="$(git -C "$root" log -1 --format=%ct -- device-simulator 2>/dev/null || true)"
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-0}"
mkdir -p "$out"
for version in "${release_versions[@]}"; do
  jq --arg version "$version" --arg notes "${notes[$version]}" '
    .version = $version | .notes = $notes
    # A crash at start-up repeats at once; three restarts prove it without waiting for ten.
    | if $version == "1.9.0" then (.services[] | select(.name == "nav-core") | .restart.max_restarts) = 3 else . end
  ' "$simulator/release/manifest-in.json" >"$out/$version.in.json"
  "$root/scripts/ubosctl.sh" pack --dir "$root/build/simulator/releases/$version" \
    --manifest-in "$out/$version.in.json" --key "${key[0]}" --out "$out/$version" >/dev/null
  say "packed $version: $(jq -r '.artifact | "\(.size) bytes, sha256 \(.sha256[0:16])"' "$out/$version/manifest.json")"
done

[[ "$upload" == yes ]] || exit 0
present="$(ctl_json release list | jq -r '.items[].version')"
for version in "${release_versions[@]}"; do
  if grep -qx "$version" <<<"$present"; then
    say "$version is already on the server"
    continue
  fi
  ctl release upload --dir "$out/$version" >/dev/null
  say "uploaded $version"
done
