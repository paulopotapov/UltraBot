# Fleet server API details

`CONTRACTS.md` is normative. This file records the exact shapes and the readings chosen where the contract leaves room.
Base path `/api/v1`, JSON, unknown request fields are refused with `400 invalid_request`.

## Errors

`{"error":{"code","message"}}`. Common codes: `unauthenticated` 401, `csrf` 403, `forbidden` 403, `not_found` 404,
`invalid_request` 400, `invalid_field` 422, `conflict` 409, `rate_limited` 429 (with `Retry-After`), `too_large` 413, `internal` 500.

## Session

- `POST /auth/login {username,password}` → `{username, role, csrf_token}` and the cookie. `GET /auth/me` returns the same object, so a page
  reload recovers the CSRF token. `POST /auth/token {username,password}` → `{token, username, role, expires_at}`. `POST /auth/logout` → 204.
- Sessions last 12 h. Five failed logins for one user and address within a minute give 429 for the rest of that minute.
  Each attempt counts before its password is checked, and a correct one is taken back, so parallel attempts gain nothing. More than five at the same
  moment for one user and address are refused even with the correct password.
- A cookie is never accepted as a bearer token, nor the reverse.

## Objects

Device: `id, display_name, group (string|null), profile, virtual, status, health, current_version, previous_version, installed_versions[],
agent_version, os, kernel, arch, enrolled_at, last_seen_at, revoked_at, cert_not_after, reserved_reason, reserved_by, reserved_at, rtt_ms (number|null)` and
- `telemetry` (`{}` until the first sample): `at, cpu_percent, mem_used_bytes, mem_limit_bytes, disk_used_bytes, disk_total_bytes, rx_bytes, tx_bytes, rx_bps, tx_bps, load1, process_count`.
  `cpu_percent`, `rx_bps`, `tx_bps` and the `cpu_percent` of a service are null when they were not measured, for example in the first sample after a start
- `services[]`: `name, state, critical, pid, restarts, since, last_exit_code, last_exit_signal, detail, cpu_percent, rss_bytes`;
  `state` is one of `stopped waiting starting healthy unhealthy backoff stopping failed`
- `simulated[]`: `name, value, unit` (always simulated values)

`health`: `healthy` = every service healthy; `failed` = a critical service is FAILED; `degraded` = anything else; `unknown` = offline or no services.

Event: `id, device_id (string|null), at, received_at, kind, severity(info|warning|critical), service, experiment_id, message, attrs{}, source(device|server)`.
Kinds added by the server: `device.connected, device.online, device.offline, server.started, server.interrupted, deployment.target,
experiment.artifact_corrupted, observed.rtt_high, observed.rtt_normal, observed.cpu_high, observed.cpu_normal, observed.memory_high,
observed.memory_normal, observed.healthy`. A device cannot send these kinds.

Command: as in the contract, plus `expires_at, deployment_id, experiment_id`. `kind` is `service, get_logs, deploy, rollback, inject_fault, cancel_fault, set_config`.
`params` for `service` is `{op:"start|stop|restart", service}`, for `get_logs` `{service, max_lines}`. Creating one returns `202 {"command":{...}}`.

Release: as in the contract; `manifest` is the parsed object. `POST /releases` → 201 release. A version that exists gives `409 version_exists`.
The upload takes an optional fourth part `key_id`. The signature file carries no key id, so only with this part can the answer be `unknown_key`; without it
a signature by an untrusted key is `signature_invalid`. An archive that matches its checksum but holds links, devices, escaping paths or lacks a declared
program gives `422 artifact_invalid`.
`GET /releases/compare?a=&b=` → `{a, b, same_artifact, size_delta, services:{added[], removed[], changed[{name, fields[{field,a,b}]}]}, fields:[{field,a,b}]}`.
`POST /releases/{version}/verify` → `{version, signature_valid, checksum_valid, manifest_valid, key_id, verified_at, message}`. Requests for the same release share one run,
and two releases at a time are verified; more give `429 rate_limited`.
`POST /releases/{version}/quarantine {reason}` and `/release` (no body) → release. Quarantining also pauses the running deployments of the release that still
have devices to update, and ends downloads of it within about a second. A second quarantine keeps the first reason.

Deployment: as in the contract, plus `scheduled_at` and `experiment_id` (set for lab deployments). Targets also have `bytes_done, bytes_total`.
`config`: `canary_count, concurrency, max_failures, health_timeout_ms, soak_ms, max_retries, offline_wait_ms, force`.
Defaults: strategy `canary`, 1, 2, 0, 30000, 5000, 0, 60000, false. `POST` → 201 deployment. Actions → 200 deployment.

Experiment: as in the contract, plus `created_by, deadline_at, deployment_id, finished_at`. `POST` → 201 experiment.

Limits: `duration_ms` 1 to 120000 (default 10000), at least 5000 for `network_loss`, `network_delay`, `cpu_stress` and `memory_pressure`, because a shorter
one could end between two measurements. `magnitude`: `network_delay` 1 to 5000 ms (default 200), `cpu_stress` 1 to 200 % (80), `memory_pressure` 1 to 256 MiB (128),
0 for the other kinds. The deadline is the duration plus 75 s, or 120 s for `corrupted_artifact` and `failed_startup`, which ignore the duration.
`server_interruption` is refused while any device that is not virtual is enrolled, connected or not. Refusals: `403 not_virtual`; `409 device_offline, device_not_healthy, device_revoked, device_busy, experiment_running, no_release`.

Alert: `id, rule, severity, device_id, service, deployment_id, message, since`; on the stream it also has `firing`.
Rules: `device_offline, service_failed, crash_loop, deployment_paused, high_memory, high_rtt, quarantined_release` (a connected device runs a quarantined version),
`certificate_expiry` (30 days before a certificate ends, critical in the last 7 days and after it).
Certificates are those of the devices that are not revoked, of the server and of the device CA; for the last two `device_id` is empty.
A device renews its certificate at its next start with a new enrollment token, within the last 30 days. `security/setup.sh --renew-server` replaces the server's.

Audit: `id, at, actor, role, action, target, outcome(success|denied|refused|error), remote_ip, detail`.
A refused device connection or download is recorded at once. Equal ones within the next hour are counted and give one more entry, "repeated N times since ..."

## Views

- `GET /overview` → `{devices:{total,revoked,online,offline,never,healthy,degraded,failed,unknown}, versions:[{version,count}], active_deployments:[deployment],
  running_experiments:[experiment], recent_incidents:[event], alerts_firing, availability_24h_pct (number|null), availability_24h_measured_pct (number|null)}`
- `GET /metrics/fleet?range=1h` → `{range, availability_pct, availability_measured_pct, availability:[{at,pct,measured_pct}], rtt:[{at,p50_ms,p95_ms}], command_latency:{count,p50_ms,p95_ms,by_kind:[{kind,count,p50_ms,p95_ms}]},
  deployment_durations:[{id,version,state,duration_ms,finished_at}], recovery_timeline:[{experiment_id,kind,device_id,at,detection_ms,recovery_ms,state}]}`
- `GET /experiments/summary` → `{kinds:[{kind,runs,passed,failed,aborted,detection:{count,p50_ms,p95_ms,max_ms},recovery:{count,p50_ms,p95_ms,max_ms},mttr_ms,mttr_runs,unrecovered}],
  mttr_ms, mttr_runs, unrecovered, deployments:{total,succeeded,success_rate}, rollbacks:{...}, commands:{...}}`; rates are 0..1 or null without data and leave out
  the deployments and commands of experiments, as do the Prometheus counters of both.
- `range`: `1m` to `30d` (`m`, `h`, `d`). `limit`: 1..500, default 100. Lists are sorted by time, newest first. For the next page give `at` or
  `created_at` or `started_at` of the last row as `before` and its `id` as `before_id`. Without `before_id`, rows with exactly that time are skipped.
- Filters: `/commands?device=&state=`, `/deployments?state=`, `/experiments?device=&kind=`, `/audit?actor=&action=`.
- `GET /stream`: SSE, `event:` is the type and `data:` the object. A comment is sent every 15 s. Reload state after a reconnect; nothing is replayed.
- `GET /reports/...`: at most 50000 rows, and at most the newest 5000 deployments. When rows are missing, the answer has the header
  `X-Report-Truncated: true` and the JSON form `"truncated": true`.
- `GET /reports/security`: refused and denied actions, sign-ins, key and certificate state, release signature state.

Reservation: `PATCH /devices/{id} {"reserved_reason": "wheel repair"}` keeps new releases away from a device, `""` ends it. A deployment to `all` or to a group leaves
reserved devices out; naming one gives `409 device_reserved`, and so does a deployment that finds only reserved devices. A target whose device is reserved after the
deployment was created, but before its turn, is `skipped`. What has begun on the device goes on, and a rollback still reaches it. This is a decision of the operators and not
a safety function: commands to its services and lab experiments that install nothing work as before.

## Additions to the contract table

| Method and path | Role | Reason |
| --- | --- | --- |
| GET, POST /users; PATCH /users/{username} | admin | the role table names users but no route |
| POST /devices/{id}/revoke | admin | needed to refuse a device's certificate; an enrollment token made after it readmits the device. A revoked device is not in the metrics |

## Readings of the contract

- **Availability** is the share of time in which the device was connected and every critical service healthy, from recorded transitions.
  Time in which the server itself was down is unknown and left out of fleet figures, but counts as unavailable inside an experiment window. A device that does
  not return after such a time counts as down from the server's start, and only once it had time to reconnect. One that was offline before stays down throughout.
  Every percentage comes with the share of the period that it rests on (`..._measured_pct`).
  A hung service counts as available until its health checks fail, because nothing measured it as down before.
- `failed_startup` may use its release even when quarantined. If the server was away and heard only of the end, the kept device events prove the
  failure, but `detection_ms` stays null.
- `detection_ms` = `detected_at - injected_at`. `recovery_ms` = `recovered_at - detected_at`, like `down_ms`, for `process_kill`, `process_hang`,
  `corrupted_artifact` and `failed_startup`. The other faults last until a timer ends them, so their `recovery_ms` = `recovered_at - cleared_at`. It is null when
  the end is not proven or the recovery was seen before it. For `server_interruption` there is no detection, and `cleared_at` is the server's return.
- `mttr_ms` is the mean of `recovered_at - injected_at`, or of `recovery_ms` for the faults that last, so that no chosen duration is in it. `mttr_runs` is the
  number of runs in that mean, `unrecovered` the number of runs with a proven fault and no recovery. Aborted runs are counted, but none of their times are used.
- When failures exceed `max_failures` no new target starts, the release is quarantined and the state goes to `rolling_back`. It ends `rolled_back`,
  or `failed` when a target could not be restored or when nothing had been changed (only rejections). A device that returns later and turns out to run the
  withdrawn version is returned to its previous one then, unless another deployment has started on it. The deployment is `rolling_back` again meanwhile.
- A deploy command that expired before the device saw it says nothing about the release. The target is tried again while it has retries, then `skipped`.
- Only time in which the server could listen counts against a device: after a start of the server or an outage of the database every deadline and
  every canary observation starts again. The wait for a device is not part of the time it has for the update.
- `started_at` is the start of the present run. A rollback or retry of a finished deployment sets it again.
- `force` also deploys to devices already on that version and skips the server's own compatibility check; the agent still checks. It never bypasses quarantine.
- A device that is offline when its turn comes is waited for `offline_wait_ms`, then `skipped`. Skipped targets are not failures, but a canary wave without one success stops the rollout.
- The order of a target's updates counts, not only their device time, so a device clock that is set back does not hide them. If the last update is lost, the
  result of the deploy command replaces it.
- `cancel` lets devices that already started finish, skips the others, then ends `cancelled`. `retry` runs the failed, rejected, rolled back and skipped targets again.
- A scheduled deployment reserves its devices when it starts, not when it is created.
- `crash_loop` and the retention of events go by the time of arrival, because the clock of a device may be wrong. The exits of a loop must also be close
  together by the device's own times, so a device that was away does not raise it with old news.
- An enrollment token is consumed even if the reply is lost; create another one then. Enrolling again invalidates the earlier certificate.
- **Retention**: telemetry 7 days; events, health records and finished commands 90 days; finished deployments and experiments 365 days. The audit log is
  kept. What belongs to an open
  deployment or a running experiment stays.
