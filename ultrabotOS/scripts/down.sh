#!/usr/bin/env bash
# Stops and removes the containers and networks. Volumes, images and secrets stay, so scripts/up.sh
# followed by scripts/fleet.sh continues where this left off.
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
compose down --remove-orphans
