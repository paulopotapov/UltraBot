# Fleet server and ubosctl

`cmd/ubos-server` is the control plane: HTTPS API and dashboard on 8443, enrollment on 7443, device streams with mutual TLS on 7444, metrics on 9464.
`cmd/ubosctl` packs and signs releases and operates the server; run it without arguments for its usage.
Interfaces: `docs/CONTRACTS.md`, `docs/API.md`.

| Package under `internal/` | Purpose |
| --- | --- |
| `app` | configuration, listeners, start and stop, retention; the integration tests are here |
| `api`, `auth` | HTTP routes, roles, sessions, CSRF, audit, static files |
| `fleet`, `command` | enrollment, device sessions, commands, events, telemetry |
| `deploy` | rollouts |
| `lab` | reliability experiments and their evaluation from recorded events |
| `release`, `pki` | signed releases, device certificates |
| `store` | PostgreSQL access, migrations, availability |
| `alerts`, `metrics`, `report`, `bus` | alert rules, Prometheus, exports, live stream |
| `fakeagent` | test device that speaks the real protocol; not part of any binary |

`./test.sh` runs vet and all tests with the race detector against a temporary PostgreSQL container (`UBOS_TEST_LOG=1` shows the server log).
`./gen.sh` regenerates `gen/` from the protocol file.

Optional environment besides the contract: `UBOS_HTTP_ADDR`, `UBOS_ENROLL_ADDR`, `UBOS_FLEET_ADDR`, `UBOS_METRICS_ADDR`, `UBOS_LOG_LEVEL`,
`UBOS_TELEMETRY_RETENTION_HOURS` (168), `UBOS_EVENTS_RETENTION_HOURS` (2160, also for finished commands), `UBOS_HISTORY_RETENTION_HOURS` (8760, finished
deployments and experiments). The metrics need no sign-in, so `UBOS_METRICS_ADDR` must name an address that devices cannot reach, as `compose.yaml` does.

One server process owns the fleet. Two at the same time against one database are not supported.
