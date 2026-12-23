# Infrastructure, simulator, scripts and tests: created resources

| Resource | Where | Cleanup |
| --- | --- | --- |
| apt package `shellcheck` | Codespace | with the Codespace |
| Images `ultrabotos-server:local`, `ultrabotos-device:local`, `ultrabotos-ros2-check:local`, `ultrabotos-tls-probe:local` | Codespace Docker | `scripts/destroy.sh --yes` |
| Pulled images `postgres:16-alpine`, `prom/prometheus:v3.8.1`, `node:24-alpine`, `golang:1.27-alpine`, `alpine:3.23`, `ubuntu:24.04`, `ros:jazzy-ros-base` | Codespace Docker | `docker rmi <image>` or with the Codespace |
| Containers, volumes and networks of compose project `ultrabotos` (networks `ubos-net`, `ubos-backend`, `ubos-publish`) | Codespace Docker | `scripts/reset.sh --yes` or `scripts/destroy.sh --yes` |
| Go module `github.com/rhysd/actionlint` v1.7.12, run once with `go run` | Go module cache of the Codespace | with the Codespace |
| Test containers and volumes `ubt-infra-*` | Codespace Docker | removed by the tests themselves |
| `ultrabotOS/secrets/` (development CAs, server certificate, signing key, passwords, session tokens) | Codespace, git-ignored | `scripts/destroy.sh --yes --secrets` |
| `ultrabotOS/build/`, `ultrabotOS/infrastructure/generated/`, `ultrabotOS/device-simulator/build*/` | Codespace, git-ignored | `scripts/destroy.sh --yes`, `rm -r device-simulator/build*` |

The server image contains Alpine packages only from its base image; the device image installs the Ubuntu 24.04 runtime
libraries listed in `infrastructure/docker/device.Dockerfile`.
