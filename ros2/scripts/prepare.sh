#!/usr/bin/env bash
# Creates ros2/ws: a patched copy of agv-platform, a pinned SOEM, and links to our own packages.
# The submodule is only read.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
repo="$(cd "$here/.." && pwd)"
agv_commit=da4ff1848a44496e4bb9be575d84b933f74c7bc2
soem_commit=abbf0d42e38d6cfbaa4c1e9e8e07ace651c386fd # v1.4.0
ws="$here/ws"

[[ -e "$repo/agv-platform/Navigation" ]] || git -C "$repo" submodule update --init agv-platform
actual="$(git -C "$repo/agv-platform" rev-parse HEAD)"
if [[ "$actual" != "$agv_commit" ]]; then
  echo "agv-platform is at $actual, the patches are for $agv_commit" >&2
  exit 1
fi

mkdir -p "$ws/src" "$ws/deps"
rm -rf "$ws/src/somanet"
mkdir "$ws/src/somanet"
git -C "$repo/agv-platform" archive HEAD:Navigation | tar -x -C "$ws/src/somanet"
for patch in "$here"/patches/somanet/*.patch; do
  patch -d "$ws/src/somanet" -p1 --forward --fuzz=0 --no-backup-if-mismatch <"$patch" >/dev/null
  echo "applied $(basename "$patch")"
done

if [[ "$(git -C "$ws/deps/soem" rev-parse HEAD 2>/dev/null)" != "$soem_commit" ]]; then
  rm -rf "$ws/deps/soem"
  git init -q "$ws/deps/soem"
  git -C "$ws/deps/soem" fetch -q --depth 1 https://github.com/OpenEtherCATsociety/SOEM "$soem_commit"
  git -C "$ws/deps/soem" checkout -q FETCH_HEAD
fi

for package in "$here"/src/*/; do
  ln -sfn "../../src/$(basename "$package")" "$ws/src/$(basename "$package")"
done
