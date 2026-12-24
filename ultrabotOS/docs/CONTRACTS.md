# ultrabotOS contracts

Normative for every component. `communication/proto/ultrabotos/v1/fleet.proto` is the wire format.
ultrabotOS is a Linux management runtime and fleet platform. It is **not** an operating system or kernel.

## Release manifest

Compact UTF-8 JSON. The Ed25519 signature covers the exact bytes; nobody re-serializes them.

```json
{"schema":1,"name":"ultrabot-stack","version":"1.0.0","arch":"x86_64",
 "profiles":["ultrabot-virtual"],"min_agent_version":"0.1.0",
 "artifact":{"sha256":"<hex>","size":123},"created_at":"RFC3339","notes":"",
 "services":[{"name":"sensor-sim","exec":"bin/sensor-sim","args":[],"depends_on":[],"critical":true,
   "health":{"interval_ms":500,"timeout_ms":1000,"failures":3,"start_grace_ms":5000},
   "restart":{"max_restarts":5,"window_ms":60000,"backoff_initial_ms":250,"backoff_max_ms":8000},
   "limits":{"memory_mb":128,"nofile":256}}]}
```

- `version`: strict `MAJOR.MINOR.PATCH`. `name` and service names: `^[a-z][a-z0-9-]{0,31}$`.
- `exec`: relative, inside the release, no `..`. Artifact: `.tar.gz`, at most 64 MiB, regular files and
  directories only (links, devices, absolute paths and `..` are rejected), at most 256 MiB unpacked.
- The server accepts nothing that a robot refuses. `communication/manifest-limits.json` holds the limits as test cases for
  both sides. The bytes are valid UTF-8 without null, U+0000 or U+FFFD, and no key is given twice.
- `key_id`: first 16 hex characters of SHA-256 of the raw 32-byte public key.
- The agent trusts only keys in `/etc/ultrabotos/trusted-keys/<key_id>.pub` (base64 raw key) and verifies
  signature, then compatibility, then size and SHA-256. The server verifies on upload too, but the agent
  never relies on that.

## Service runtime contract

The supervisor starts `<release>/<exec> args` as an unprivileged user, in its own process group, with
stdout/stderr captured and environment: `UBOS_SERVICE`, `UBOS_VERSION`, `UBOS_DEVICE_ID`,
`UBOS_RUN_DIR` (shared by services), `UBOS_HEALTH_SOCK` (Unix stream socket the service must listen on).

Health protocol, one request per connection, newline terminated: `HEALTH` → `OK <detail>` or `FAIL <reason>`.
`sensor-sim` also accepts `READINGS` → one-line JSON array `[{"name","value","unit"}]` (simulated) and
`DISCONNECT <ms>` → `OK`. No answer within `timeout_ms` counts as a failure; after `failures` consecutive
failures the service is UNHEALTHY and the watchdog kills (SIGKILL) and restarts it.

## Device layout

`/etc/ultrabotos/agent.json` config, `/var/lib/ultrabotos/` state: `identity/` (`device.pem`, key and certificate, 0600),
`agent.db` (SQLite), `releases/<version>/`, `current` and `previous` symlinks (switched with `rename(2)`),
`staging/`. Runtime: `/run/ultrabotos/`, including the local control socket `agent.sock`.

`agent.json`: `device_id, profile, virtual, enroll_addr, fleet_addr, server_name, ca_file, enrollment_token_file,
trusted_keys_dir, state_dir, run_dir, service_user, log_level`.

## Behaviour

- Server marks a device offline 3 missed heartbeats after the last one (heartbeat 1 s, telemetry 2 s) or on stream end plus 3 s.
- Agent reconnect: exponential backoff 250 ms → 5 s with full jitter. gRPC keepalive 2 s, timeout 2 s.
- Commands persist in PostgreSQL: `pending → sent → accepted → succeeded|failed|rejected|expired`, and reach a
  device in the order in which they were created. The server resends every unfinished command after each Hello and every 5 s. `expired`
  means that nobody took the command in time or that its result never came. A result that arrives later replaces it. The agent records each command id in SQLite before acting
  and answers a duplicate with the stored result, never by executing it twice. It judges `expires_at_ms` by the server's
  time, which it takes from `sent_at_ms`, so a wrong device clock does not matter.
- Deployments are resumed from SQLite after an agent restart. Before SWITCHING: restart the step. From SWITCHING on:
  continue the health check, or roll back. Every operation ends in a terminal phase, also after a storage error.
- `DeploymentUpdate.at_ms` always grows on a device, also when its clock is set back and after an agent restart.
- A `Rollback` is accepted at any time after its deployment succeeded, and repeating it changes nothing.
- Automatic rollback on the device when a critical service is not HEALTHY within `health_timeout_ms`, or becomes FAILED.
  Healthy means all critical services HEALTHY continuously for 3 s.
- An enrollment token works once. The agent sends the token in its file when it has no identity, when the server refuses its
  identity, and at its start in the last 30 days of its certificate, but never a token that the server has already decided on.
  Each enrollment makes a new key, and the old identity stays until the new one is stored.
- After the end of a deployment the agent sends an `Inventory` with the installed versions, without `recent_*`.
- A fault needs `virtual=true` on the device AND on the server's record. Both refuse otherwise. The agent ends every fault
  on its own timer even when disconnected, and clears leftovers at start-up. It sends `fault.cleared` only when the fault
  is known to be over. Until then it keeps trying, and a cancel is answered with `failed`.
- The agent replaces `agent.db` only when its content is damaged, and keeps the old files as `agent.db.damaged-*`. On a full
  disk, a lock or an I/O error it exits and changes nothing.
- `Heartbeat.last_rtt_us` is 0 when there is no new measurement in this session. A `cpu_percent` in
  telemetry is NaN when it could not be measured, for example for a process that was not there at the last sample.

Event kinds: `service.exited, service.unhealthy, service.restarting, service.recovered, service.failed, service.started,
service.stopped, fault.injected, fault.cleared, deploy.phase, agent.started, agent.reconnected, sensor.disconnected, sensor.reconnected`.
`service.exited` attrs: `exit_code, exit_signal, pid`. `service.recovered` attrs: `down_ms` (from the failure's detection to HEALTHY),
`detect_ms` when the agent knows the fault instant. `fault.injected` attrs: `kind, at_ms, duration_ms, magnitude`.

## HTTP API (`https://:8443/api/v1`)

JSON, snake_case, timestamps RFC 3339 UTC. Errors: `{"error":{"code","message"}}`. Lists: `{"items":[...]}`; `?limit=&before=&before_id=` on
events, audit and commands. Session: `POST /auth/login {username,password}` sets an HttpOnly, Secure, SameSite=Strict cookie `ubos_session` and returns
`{username,role,csrf_token}`; every non-GET needs header `X-CSRF-Token`. `Authorization: Bearer <session token>` (from
`POST /auth/token`) works for CLI use without CSRF. Roles: `viewer` < `operator` (services, deployments, rollback, experiments) < `admin`
(release upload, enrollment tokens, users, quarantine).

| Method and path | Role | Notes |
| --- | --- | --- |
| POST /auth/login, /auth/token, /auth/logout; GET /auth/me | - | login is rate limited |
| GET /overview | viewer | counts, versions, active deployments, recent incidents, 24 h availability |
| GET /devices, /devices/{id} | viewer | device: `id, display_name, group, profile, virtual, status(online/offline/never), health(healthy/degraded/failed/unknown), current_version, previous_version, agent_version, last_seen_at, rtt_ms, telemetry{}, services[], simulated[]` |
| PATCH /devices/{id} | operator | `{display_name?, group?, reserved_reason?}`; a reserved device takes no new release |
| GET /devices/{id}/telemetry?range=15m | viewer | `{points:[{at,cpu_percent,mem_used_bytes,mem_limit_bytes,disk_used_bytes,disk_total_bytes,rx_bps,tx_bps,rtt_ms}]}` |
| GET /devices/{id}/events | viewer | also `/events?device=&kind=&severity=` fleet-wide |
| POST /devices/{id}/services/{name}/{start,stop,restart} | operator | 202 `{command}` |
| POST /devices/{id}/services/{name}/logs | operator | `{max_lines}` → 202 `{command}`; lines appear in the command |
| GET /commands, /commands/{id} | viewer | `id, device_id, kind, params, state, message, log_lines, created_by, created_at, sent_at, accepted_at, finished_at, attempts` |
| GET, POST /groups; DELETE /groups/{name} | viewer / operator | |
| POST /enrollment-tokens | admin | `{device_id, virtual, group?, ttl_s}` → token shown once |
| GET /releases, /releases/{version}, /releases/compare?a=&b= | viewer | `version, status(available/quarantined), manifest, key_id, signature_valid, sha256, size, uploaded_by, uploaded_at, quarantine_reason` |
| POST /releases | admin | multipart `manifest`, `signature` (base64), `artifact`; 422 with `signature_invalid`, `checksum_mismatch`, `manifest_invalid`, `unknown_key` |
| POST /releases/{version}/verify | viewer | re-verifies stored bytes now |
| POST /releases/{version}/quarantine, /release | admin | |
| GET, POST /deployments; GET /deployments/{id} | viewer / operator | create: `{version, device_ids?|group?|all?, strategy:"canary"|"rolling", canary_count, concurrency, max_failures, health_timeout_ms, soak_ms, max_retries, scheduled_at?, force?}` |
| POST /deployments/{id}/{cancel,pause,resume,rollback,retry} | operator | `rollback` returns every updated target to its previous version |
| GET, POST /experiments; GET /experiments/{id}; POST /experiments/{id}/abort | viewer / operator | `{kind, device_id, service?, duration_ms, magnitude?}`; kinds below |
| GET /experiments/summary | viewer | per kind: runs, passed, failed, detection/recovery p50/p95/max, MTTR; deployment, rollback and command success rates |
| GET /metrics/fleet?range= | viewer | availability, rtt p50/p95, command latency, deployment durations, recovery timeline |
| GET /alerts | viewer | currently firing server-side rules |
| GET /audit | operator | `at, actor, role, action, target, outcome, remote_ip, detail` |
| GET /reports/{audit,deployments,experiments,security}?format=csv or json | operator | download |
| GET /stream | viewer | SSE: `device`, `event`, `command`, `deployment`, `experiment`, `alert` with the changed object |

Deployment: `id, version, strategy, state(scheduled/running/paused/succeeded/failed/cancelled/rolling_back/rolled_back), state_reason,
config{}, created_by, created_at, started_at, finished_at, targets[{device_id, state(pending/dispatched/verifying/downloading/installing/switching/health_check/succeeded/rejected/rolling_back/rolled_back/failed/skipped), wave, from_version, attempts, message, started_at, finished_at}]`.
Canary wave first; then rolling waves of `concurrency`, each after the previous is healthy for `soak_ms`. When failures exceed `max_failures`
the rollout pauses, the release is quarantined, and updated targets are rolled back.

Experiment kinds: `process_kill, process_hang, network_loss, network_delay, cpu_stress, memory_pressure, sensor_disconnect, corrupted_artifact,
failed_startup, server_interruption`. Object: `id, kind, device_id, service, duration_ms, magnitude, state(running/passed/failed/aborted), expected,
started_at, injected_at, detected_at, cleared_at, recovered_at, detection_ms, recovery_ms, availability_pct, outcome, evidence[event ids]`.
`passed` requires observed evidence of the fault AND recovery; absence of evidence is `failed`.
- `recovery_ms` runs from detection to recovery. For faults that last until a timer ends it runs from the end of the fault. A time that cannot be proven is
  null, never 0. MTTR is always given with the number of runs behind it and the number of runs that never recovered; aborted runs are left out.
- `corrupted_artifact`: the server flips bytes in this deployment's download stream only; expected: device REJECTED and version unchanged.
- `failed_startup`: deploys a signed release whose critical service exits at start-up; expected ROLLED_BACK.
- `server_interruption`: the server persists the experiment, exits, its container restarts it, it stays closed until `duration_ms` has passed,
  then measures the reconnection of every previously online device.

Prometheus: `:9464/metrics` on the internal network only, prefix `ubos_`.
