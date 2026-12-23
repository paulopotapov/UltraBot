#!/usr/bin/env bash
# Removes everything this project created on this machine and nothing else: containers, networks and
# volumes with the compose project label "ultrabotos", the ultrabotos-* images, build output and, with
# --secrets, the development secrets. Images pulled from a registry stay: others may use them.
#
#   scripts/destroy.sh --yes [--secrets]
# shellcheck source=scripts/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
confirmed=no with_secrets=no
for argument in "$@"; do
  case "$argument" in
    --yes) confirmed=yes ;;
    --secrets) with_secrets=yes ;;
    *) die "usage: destroy.sh --yes [--secrets]" ;;
  esac
done
label=label=com.docker.compose.project=ultrabotos
images=(ultrabotos-server:local ultrabotos-device:local ultrabotos-ros2-check:local ultrabotos-tls-probe:local)

echo "containers: $(docker ps -aq --filter "$label" | wc -l)"
echo "volumes:    $(docker volume ls -q --filter "$label" | wc -l)"
echo "networks:   $(docker network ls -q --filter "$label" | wc -l)"
echo "folders:    $root/build $generated"
if [[ "$with_secrets" == yes ]]; then echo "secrets:    $secrets"; fi
[[ "$confirmed" == yes ]] || die "nothing removed: run it again with --yes"

docker ps -aq --filter "$label" | xargs -r docker rm --force >/dev/null
docker volume ls -q --filter "$label" | xargs -r docker volume rm >/dev/null
docker network ls -q --filter "$label" | xargs -r docker network rm >/dev/null
for image in "${images[@]}"; do
  if docker image inspect "$image" >/dev/null 2>&1; then docker rmi "$image" >/dev/null; fi
done
rm -rf "${root:?}/build" "${generated:?}" "${secrets:?}/devices"
if [[ "$with_secrets" == yes ]]; then rm -rf "${secrets:?}"; fi
say "removed"
