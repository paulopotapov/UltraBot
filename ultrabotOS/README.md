# ultrabotOS

ultrabotOS installs, supervises, updates and repairs the software of a robot fleet, and measures how well it does that.
It was built for the UltraBot hospital disinfection robot.

> **What it is not.** Despite its name, ultrabotOS is not an operating system or kernel. It is a management runtime on Linux with a central server.
> It updates applications, not operating systems or firmware. It has only been tested on **virtual robots** with **simulated sensor readings**, never on a physical robot.

![Fleet overview](docs/screenshots/overview.png)

## What it does

- **Agent on every robot** (C++20): own identity and certificate, telemetry from Linux, process supervision, local state that survives crashes.
- **Recovery:** detects crashed and frozen services, restarts them with growing delays, and stops trying when a limit is reached.
- **Signed updates:** Ed25519 signatures checked on the robot itself, atomic version switch, health check, automatic return to the previous version.
- **Fleet rollouts:** canary first, then waves; pause, cancel, retry, quarantine and rollback; continues after a server restart.
- **Reliability lab:** ten kinds of real, time-limited faults on virtual robots, judged only from recorded events.
- **Dashboard, API and command line,** with roles, audit log and exports.

## UltraBot context

This folder is a separate module of the [UltraBot](../README.md) repository. The existing robot software stays in its own unmodified submodules:
[agv-platform](https://github.com/geralmedrobots/ultrabot_coding_robtic) and [autonomous-navigation](https://github.com/geralmedrobots/Miguel_Robo).
ultrabotOS has no command for motion, motors or disinfection emitters, and no connection to the robot's safety supervision, which stays independent.

## Architecture

```mermaid
flowchart LR
  UI[Dashboard] & CLI[ubosctl] -- HTTPS --> S[Fleet server, Go]
  S --- DB[(PostgreSQL)]
  P[Prometheus] --> S
  A1[Agent, robot 1] & A2[Agent, robot 2] & AN[Agent, robot N] -- gRPC, mutual TLS --> S
  A1 -. supervises .-> V[sensor-sim, nav-core, motion-mock]
```

| Part | Technology | Folder |
| --- | --- | --- |
| Agent and supervisor | C++20, gRPC, SQLite, OpenSSL | `edge-agent/`, `process-supervisor/` |
| Protocol | Protocol Buffers | `communication/` |
| Server, registry, rollouts, lab | Go, PostgreSQL 16 | `fleet-server/` |
| Dashboard | React, TypeScript, Vite | `frontend/` |
| Virtual robots | C++20, Docker | `device-simulator/`, `infrastructure/` |
| Metrics and alerts | Prometheus | `observability/` |
| Certificates, keys, scripts, tests | OpenSSL, bash | `security/`, `scripts/`, `tests/` |

[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) has the flows, the recovery and deployment state machines, the trust boundaries and the reasons for the main decisions.
[docs/CONTRACTS.md](docs/CONTRACTS.md) defines the formats and [docs/API.md](docs/API.md) the HTTP API.

## Start it

You need Linux on x86-64 with Docker and Compose, plus `jq`, `curl`, `openssl`, CMake, Ninja, a C++20 compiler and `nlohmann-json3-dev`. The first start builds the images.

```bash
git submodule update --init agv-platform      # in the repository root
cd ultrabotOS
scripts/up.sh                                 # server, database, Prometheus; creates keys and passwords in secrets/
scripts/scenario-rollout.sh 10                # ten virtual robots and the demonstration below
```

Open `https://localhost:8443` and sign in as `admin` with the password in `secrets/admin_password`. The browser warns about the certificate because it is a
development certificate. `operator` and `viewer` have their own password files.

| Task | Command |
| --- | --- |
| Create or grow the fleet | `scripts/fleet.sh create 20` |
| Build, sign and upload the demo releases | `scripts/build-releases.sh` |
| Deploy | `scripts/deploy.sh` |
| Run the reliability experiments | `scripts/run-experiments.sh --repeat 3` |
| Test larger fleets | `scripts/scale-test.sh 10 20 40` |
| Store the measured results | `scripts/collect-results.sh` |
| Keep new releases away from one robot | `scripts/ubosctl.sh device reserve ubot-003 --reason "wheel repair"` |
| Renew the server certificate | `security/setup.sh --renew-server` |
| Stop, reset, remove everything | `scripts/down.sh`, `scripts/reset.sh --yes`, `scripts/destroy.sh --yes --secrets` |

## How an update works

1. `ubosctl pack` creates the archive and a manifest with its SHA-256, and signs the manifest with a key that never enters a container.
2. The server checks the signature and the content before it accepts the release.
3. The robot checks the signature again with its own trusted keys, then compatibility, size and checksum.
4. It unpacks into a new version folder and switches with one atomic rename. The previous version stays.
5. All critical services must be healthy for three seconds. Otherwise the robot returns to the previous version by itself.
6. The server pauses the rollout, quarantines the release and rolls back every robot that had changed.

## Demonstration

`scripts/scenario-rollout.sh 10` was run on 24 December 2026. Raw result: `benchmarks/results/scenario-rollout-20261224T044852Z.json`.

| Check | Result | What was observed |
| --- | --- | --- |
| baseline | Passed | 10 devices healthy on 1.0.0 |
| 1.1.0 succeeds everywhere | Passed | succeeded, 10 of 10 targets |
| canary first | Passed | the other targets started after the canary had finished |
| fleet healthy on 1.1.0 | Passed | 10 devices |
| 1.2.0 stops and is rolled back | Passed | rolled_back: rollout stopped: 1 failed, more than max_failures 0; release quarantined; 1 back on the previous version |
| canary rolled back on the device | Passed | ubot-001 rolled_back: critical service nav-core is STARTING (FAIL route planner self-check failed (defect built into lab release 1.2.0)) after 12000 ms; version 1.1.0 is running |
| other devices untouched | Passed | 9 skipped |
| 1.2.0 is quarantined | Passed | quarantined: deployment 299f41e7-f820-4622-a28e-74e6363d2d3c: 1 failed, more than max_failures 0 |
| all devices healthy on 1.1.0 after the rollback | Passed | 10 x 1.1.0 healthy |
| canary's current link | Passed | ubot-001: releases/1.1.0 |

![A defective release is stopped at the canary](docs/screenshots/deployment-rolled-back.png)

## Measured results

Machine: GitHub Codespace, 4 cores of an AMD EPYC 7763 64-Core Processor, 16 GB memory, Linux 6.8.0-1073-azure. The server and all robots share it, so there is no real network distance. Every figure comes from the named file in `benchmarks/results/`.

### Reliability experiments

100 runs, 100 passed. File: `server-snapshot-20261224T045424Z.json`.

| Fault | Passed | Detected, median | Detected, slowest | Recovered, median | Recovered, slowest |
| --- | --- | --- | --- | --- | --- |
| `corrupted_artifact` | 10 of 10 | 71 ms | 89 ms | 1.06 s | 1.95 s |
| `cpu_stress` | 10 of 10 | 1.57 s | 2.19 s | 2.58 s | 3.21 s |
| `failed_startup` | 10 of 10 | 1.12 s | 1.12 s | 5.59 s | 5.89 s |
| `memory_pressure` | 10 of 10 | 1.12 s | 1.62 s | 1.11 s | 1.61 s |
| `network_delay` | 10 of 10 | 2.05 s | 2.20 s | 1.64 s | 1.79 s |
| `network_loss` | 10 of 10 | 3.30 s | 6.24 s | 1.03 s | 1.78 s |
| `process_hang` | 10 of 10 | 3.23 s | 3.47 s | 287 ms | 330 ms |
| `process_kill` | 10 of 10 | 1 ms | 2 ms | 447 ms | 535 ms |
| `sensor_disconnect` | 10 of 10 | 138 ms | 193 ms | 145 ms | 200 ms |
| `server_interruption` | 10 of 10 | Not measured | Not measured | 4.24 s | 4.71 s |

Detection counts from the fault. Recovery counts from detection, and for faults that last a set time (CPU, memory, delay, network loss, sensor disconnect) from the end of the fault.
`server_interruption` counts from the server's return until every robot is connected again. "Not measured" means that the figure does not exist for that kind.

### Rates over the same session

| Measure | Result |
| --- | --- |
| Mean recovery time, all kinds, without the set duration of the faults that have one | 2.20 s over 100 runs |
| Mean time from the start of the fault to recovery, all kinds | 8.31 s over 100 runs |
| Runs that did not recover | 0 |
| Commands that succeeded | 20 of 21 (95.2%) |
| Deployments that succeeded | 2 of 3 (66.7%); the other one was the defective release |
| Rollbacks on a robot that succeeded | 11 of 11 (100.0%) |
| Size of `ultrabotos-server` image | 52.0 MB |
| Size of `ultrabotos-device` image | 207.6 MB |

### Fleet size

File: `scale-20261224T014126Z.json`. **100 robots is the largest size tested**, not a measured limit. This run used an earlier build of the same day (its commit is in the file); later changes touched the overview counts and a database setting.

| Robots | Healthy | CPU of the whole machine | Round trip, median | Round trip, 95th percentile | Memory per robot | Update |
| --- | --- | --- | --- | --- | --- | --- |
| 10 | 10 | 11% | 0.55 ms | 1.37 ms | 10.0 MB | 4 robots in 5.4 s |
| 20 | 20 | 11% | 0.28 ms | 0.34 ms | 9.5 MB | 10 robots in 11.2 s |
| 40 | 40 | 18% | 0.28 ms | 0.43 ms | 9.6 MB | 20 robots in 21.7 s |
| 60 | 60 | 21% | 0.30 ms | 0.52 ms | 10.0 MB | 20 robots in 22.4 s |
| 80 | 80 | 25% | 0.33 ms | 0.62 ms | 9.7 MB | 20 robots in 22.1 s |
| 100 | 100 | 35% | 0.35 ms | 0.80 ms | 10.5 MB | 20 robots in 22.4 s |

CPU use with 10 robots over 15 seconds, as a share of one core (`benchmarks/results/cpu-20261224.json`): the server used 1.5% and all agents together 1.8% without API load. With one client requesting the overview as fast as it could (1025 requests in 17 seconds), the server used 28.4%. No CPU bottleneck was visible at this load. A function-level profile was not obtained, because the binaries have no symbols, and no performance work was done from it.

![A lab run with its evidence](docs/screenshots/lab-run.png)

## Tests

| Suite | Result on the final code |
| --- | --- |
| Agent and supervisor (C++) | 203 tests, 0 failed: 197 in the normal build and 6 inside a container |
| Server (Go, with race detector and PostgreSQL) | All 8 packages with tests passed |
| Dashboard against a mocked API (Playwright) | 64 passed; 4 picture jobs skipped by default |
| Dashboard against the running server | 11 passed: 8 workflow tests and 3 picture jobs |
| System failure scenarios | 10 of 10 passed, `system-tests-20261224T045738Z.json` |
| Shell scripts, Compose file, CI file and alert rules | Passed |

The system scenarios are: corrupted package, disconnect during deployment, failing health checks, invalid signature, network interruption, persistence after full restart, repeated crashes, restart during installation, server killed during rollout, unregistered device.

The agent and supervisor suite also passed with AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer. ThreadSanitizer reports inside the system's gRPC and OpenSSL libraries are suppressed.
A separate review by AI agents confirmed 31 defects, which were corrected with regression tests. No human has reviewed the code.
The commit ids recorded in the result files are from before the history was rewritten for publication, so they cannot be looked up here.
Earlier runs, including two system tests that failed because of a mistake in the test script, are kept in `benchmarks/results/`.

```bash
fleet-server/test.sh                                   # server, needs Docker
cmake -S edge-agent -B build/agent -G Ninja && ninja -C build/agent -j2 && ctest --test-dir build/agent
(cd frontend && npm ci && npx playwright install --with-deps chromium && npm run build && npm test)   # dashboard against a mocked API
tests/system/run.sh                                    # failure scenarios on the running fleet
scripts/lint.sh && observability/check.sh
```

The [CI workflow](../.github/workflows/ultrabotos.yml) runs these checks on every push that changes ultrabotOS, including the whole platform in containers.

## Security

- Every robot has its own key and certificate. The key is created on the robot and never leaves it. Revocation ends open connections.
- Only listed commands exist. There is no remote shell.
- Roles `viewer`, `operator` and `admin`; login limits; CSRF protection; every privileged action and refusal is in the audit log.
- Containers have read-only file systems, no capabilities by default and fixed limits. Robot services run as a separate user that cannot read the robot's key.
- Faults are refused unless both the robot and the server have it registered as virtual.
- `secrets/` is created on your machine and ignored by Git. These are development credentials, not suitable for production.

## Known limitations

- **No physical robot** was used. Lidar, battery and odometry values are simulated and labelled as such.
- **The existing ROS 2 nodes are not part of the fleet.** At `da4ff18` they do not build on ROS 2 Jazzy: SOEM is not found and there are compile errors. `tests/ros2/run.sh` reproduces this.
- **Containers share one kernel and clock.** They are separate in files, processes, network and limits, but they are not separate machines.
- **x86-64 only.** ARM was not built or tested.
- **One server process,** without high availability, tested backups or certificate renewal. A robot with an expired certificate must enrol again.
- **Short faults:** each experiment lasts seconds, with ten runs per kind. The figures do not predict long-term availability.
- **A frozen service counts as available until the health checks notice it,** so its availability figure is slightly too high.
- **No hosted demo.** The dashboard is reachable through a private port of the development Codespace only.

## Acceptance criteria

| # | Criterion | Status | Evidence |
| --- | --- | --- | --- |
| 1 | Several independent virtual robots run real agents | Met | Own container, key, certificate and state for each; up to 100 at once |
| 2 | The server discovers and monitors them | Met | Enrolment with one-time tokens, heartbeats, 10 of 10 online |
| 3 | Telemetry reflects real measurements | Met | Read from Linux `/proc` and cgroups. Sensor values are simulated and labelled |
| 4 | The dashboard uses the working backend | Met | 11 browser tests against the running server |
| 5 | Services are managed remotely by authorised operations | Met | Start, stop and restart with roles and audit log |
| 6 | Signed releases are deployed | Met | 1.1.0 on 10 of 10 robots |
| 7 | Invalid artifacts are rejected | Met | System cases `invalid_signature` and `corrupted_package` |
| 8 | Failed updates cause a verified rollback | Met | 1.2.0 stopped at the canary; 11 of 11 rollbacks succeeded |
| 9 | Crashes are detected and recovery is tested | Met | `process_kill` and `process_hang`, 10 of 10 each |
| 10 | Interrupted communication is handled | Met | `network_loss`, 10 of 10, and two system cases |
| 11 | Experiments produce measured results | Met | 100 runs with raw data |
| 12 | Persistent state survives restarts | Met | System case `persistence_after_full_restart` |
| 13 | Core functions have automated tests | Met | See Tests |
| 14 | Deployment and start are reproducible | Partly met | Repeated from an empty state on one development machine and on GitHub runners. Not tried on other machines |
| 15 | Existing safety mechanisms are unchanged | Met | Both submodules are at their original commits with no changes |
| 16 | Simulated hardware is clearly identified | Met | "Virtual" and "Simulated" labels in the dashboard and the data |
| 17 | No results are fabricated | Met | Tables here were generated from the files in `benchmarks/results/` |
| 18 | Limitations and created resources are documented | Met | Known limitations and `docs/INVENTORY.md` |

## Created resources

[docs/INVENTORY.md](docs/INVENTORY.md) lists everything that was installed or created, and how to remove it.

## Credits

UltraBot and its navigation and safety software belong to their authors in the linked repositories. `agv-platform` is under the Unlicense, and `motion-mock` compiles its
`DriveInterface` and `MockDriver` unchanged from the submodule. Nothing was copied from `autonomous-navigation`, which has no licence.
The dashboard uses the Atkinson Hyperlegible fonts (SIL Open Font License). No licence has been chosen for it yet.
