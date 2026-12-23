# Architecture

ultrabotOS manages the software of a robot fleet: it installs signed releases, supervises their processes, recovers them
and measures how well that works. It is a set of ordinary Linux programs, **not an operating system or kernel**, and it does
not update an operating system or firmware.

## Components

| Component | Where | Responsibility |
| --- | --- | --- |
| Edge agent | `edge-agent/` (C++20) | identity, session with the server, telemetry, commands, installing and rolling back releases, bounded lab faults |
| Process supervisor | `process-supervisor/` (C++20 library) | starting, checking, stopping and recovering service processes |
| Communication layer | `communication/` (Protocol Buffers) | the only protocol between devices and server |
| Fleet server | `fleet-server/` (Go) | registry, API, roles, audit, commands, history |
| Deployment engine | `fleet-server/internal/deploy` and `edge-agent/src/deployment.cpp` | fleet rollout on the server; installation, health gate and rollback on the device |
| Artifact registry | `fleet-server/internal/release` | verified storage of signed releases |
| Reliability lab | `fleet-server/internal/lab` and `edge-agent/src/faults.cpp` | experiments and their evaluation from recorded events |
| Observability | `observability/`, `fleet-server/internal/metrics`, `alerts` | Prometheus metrics, alert rules, structured logs |
| Dashboard | `frontend/` (React, TypeScript) | operations console on the public API |
| Virtual fleet | `device-simulator/`, `infrastructure/`, `scripts/` | virtual robots and the reproducible lab |

```mermaid
flowchart LR
  subgraph operator[Operator]
    UI[Dashboard]
    CLI[ubosctl]
  end
  subgraph control[Control plane]
    S[Fleet server]
    DB[(PostgreSQL)]
    P[Prometheus]
  end
  subgraph dev[Virtual robot, one container each]
    A[ubos-agent]
    Q[(SQLite)]
    SS[sensor-sim] --> N[nav-core]
    M[motion-mock]
  end
  UI -- HTTPS :8443 --> S
  CLI -- HTTPS :8443 --> S
  S --- DB
  P -- :9464 --> S
  A -- "enrollment, TLS :7443" --> S
  A -- "gRPC, mutual TLS :7444" --> S
  A --- Q
  A -. "starts, checks, restarts" .-> SS & N & M
```

Devices open every connection themselves and listen on no network port.

## A device joins

```mermaid
sequenceDiagram
  participant O as Admin
  participant S as Server
  participant A as Agent
  O->>S: create enrollment token for one device id
  A->>A: generate P-256 key (never leaves the device)
  A->>S: certificate request + token
  S->>A: client certificate, token is used up
  A->>S: Connect (mutual TLS), Hello with full inventory
  S->>A: Welcome, then every unfinished command
```

The server takes the device id from the verified certificate, never from a message.

## Commands

The protocol is an allowlist: start, stop and restart a service, read its log, deploy, roll back, set two harmless settings,
and lab faults on virtual devices. There is no shell, no free path and no motion command.

A command is stored in PostgreSQL before it is sent and is sent again until its result arrives or it expires. The agent stores the
command id in SQLite before acting, so a duplicate gets the stored result and is not executed twice. Events and results stay in
the agent's outbox until the server acknowledges them.

## Recovery of a service

```mermaid
stateDiagram-v2
  [*] --> STOPPED
  STOPPED --> WAITING: start
  WAITING --> STARTING: dependencies healthy
  STARTING --> HEALTHY: health check OK
  STARTING --> BACKOFF: exit
  STARTING --> UNHEALTHY: grace period over
  HEALTHY --> BACKOFF: unexpected exit
  HEALTHY --> UNHEALTHY: checks fail repeatedly
  UNHEALTHY --> BACKOFF: watchdog kills it
  BACKOFF --> WAITING: delay over
  BACKOFF --> FAILED: restart budget used up
  HEALTHY --> STOPPING: stop
  STOPPING --> STOPPED: exit
```

The delay doubles with jitter from `backoff_initial_ms` to `backoff_max_ms`. The state machine is a pure class with an injected clock; the
supervisor performs the actions it returns. `FAILED` needs an operator, a new deployment or a rollback.

## Deployment on a device

```mermaid
stateDiagram-v2
  [*] --> VERIFYING
  VERIFYING --> REJECTED: signature or compatibility
  VERIFYING --> DOWNLOADING
  DOWNLOADING --> REJECTED: checksum
  DOWNLOADING --> INSTALLING
  INSTALLING --> SWITCHING: unpacked and synced
  SWITCHING --> HEALTH_CHECK: symlink renamed
  HEALTH_CHECK --> SUCCEEDED: critical services healthy for 3 s
  HEALTH_CHECK --> ROLLING_BACK: failure or time limit
  ROLLING_BACK --> ROLLED_BACK: previous version healthy
  ROLLING_BACK --> FAILED: nothing healthy left
```

Every phase is stored first, so an agent that dies continues where it was. The agent trusts only the release keys on its own disk and does not
rely on the server's check. Versions live side by side in `releases/<version>/`; switching is one `rename(2)`.

## Rollout across the fleet

Canary devices go first, then waves of `concurrency`. Each wave must stay healthy for `soak_ms`. Beyond `max_failures` the rollout
stops, the release is quarantined, and every device it changed returns to its previous version. The rollout is a state machine in PostgreSQL and
continues after a server restart.

## Trust boundaries

| Boundary | Protection |
| --- | --- |
| Browser or CLI to server | TLS, argon2id passwords, HttpOnly session cookie, CSRF token, roles, login limits, audit |
| Device to server | mutual TLS with one certificate per device, revocation, message limits |
| Release author to device | Ed25519 signature over the manifest; the signing key is in no container |
| Agent to services | separate user without capabilities or access to the device key |
| Fleet management to robot safety | no interface. The UltraBot safety supervisors, their topics and parameters are not used or changed |

## Relation to the existing UltraBot code

`agv-platform` and `autonomous-navigation` stay untouched submodules.

- **Reused:** `DriveInterface` and `MockDriver` from `agv-platform`, compiled from the submodule by `motion-mock`, which only holds zero velocity.
- **Not used in the fleet:** the ROS 2 nodes. `tests/ros2/` tries to build them unmodified on ROS 2 Jazzy; at `da4ff18` that fails (SOEM is not found, and there are compile errors
  in `command_arbitrator_node.cpp` and `safety_supervisor_node.cpp`). Correcting safety code is outside this project.
- **Not copied:** anything from `autonomous-navigation`, because it has no licence.

## Main decisions

| Decision | Reason |
| --- | --- |
| gRPC stream opened by the device | works behind NAT, one authenticated channel, clear loss detection |
| Go server, PostgreSQL | simple concurrency, one static program, transactions for rollout and command state |
| C++20 agent with SQLite | direct access to Linux process interfaces, small memory use, durable local state |
| Versioned directories, not image updates | real atomic application updates without claiming to update an operating system |
| Real `tc netem`, `SIGKILL`, `SIGSTOP` for faults | effects are produced by the kernel, not by flags in the code |
| Docker containers as devices | separate file system, network, process list and limits; the kernel and clock are shared |

One server process owns the fleet; there is no high availability.
