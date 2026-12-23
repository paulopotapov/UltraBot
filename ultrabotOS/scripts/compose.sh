#!/usr/bin/env bash
# docker compose with this project's files, for example: scripts/compose.sh logs -f server
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
compose "$@"
