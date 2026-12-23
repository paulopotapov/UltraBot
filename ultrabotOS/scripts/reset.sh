#!/usr/bin/env bash
# Back to an empty lab: removes the containers, networks and all data volumes (database, releases,
# metrics, device identities) and the device configuration. Keeps images, secrets and build output.
#
#   scripts/reset.sh --yes
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
[[ "${1:-}" == --yes ]] || die "this deletes the lab's database and device identities: run it again with --yes"
compose down --volumes --remove-orphans
rm -rf "${generated:?}" "${secrets:?}/devices"
rm -f "${secrets:?}/admin.token" "${secrets:?}/operator.token" "${secrets:?}/viewer.token"
say "lab data removed"
