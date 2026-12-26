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
- **Live map:** a 3D map of walls, doors and a route, where each robot moves while its software is healthy and stops when it is not. See [below](#live-map).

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

## Live map

![The live map of the demonstration, whole floor](docs/screenshots/live-map.jpg)

The page `/map` shows up to 14 robots of the fleet. **Status is real, movement is not:** connection, health, services and version come from the server as they change, but no robot reports a position.
The floor plan, the route, the lamps, the laser scan, the odometry and the people are simulated in the browser, and the page says so. Nothing on it sends a command to a robot.

- A robot moves only while it is online and every critical service is healthy. A crash of `nav-core` in the reliability lab stops it on the map.
- The map is an occupancy grid with cells of 15 cm: free, occupied or unknown. "Map again" forgets it, and the simulated scanners of the robots find it again.
- For the chosen robot it shows the laser points, how many of them fit the map, the estimated position, and the way that its wheels alone would report, which drifts from the true one by an invented error.
- **Fastest route:** choose a place and the map draws the shortest free way there (A*), with metres and seconds next to those of the usual round. The button sends only the robot of the simulation.
- **People encountered:** invented people walk on the floors. A simulated robot switches its lamp off while it sees one, waits, or goes around, and the page lists each meeting. No robot detects people today, and this is not a safety function.
- The plans in `src/map/plan.ts` are invented. `frontend/floors.json`, which Git ignores, replaces them with the plan of a real building. The demonstration always has the invented floors in `demo/plans.ts`, whether that file exists or not.
- The robot model was drawn from the product photo, because no CAD file is available. Only the wheel distance and diameter come from its configuration; every other size is an estimate.
- `npm run build:demo` in `frontend/` builds the whole dashboard without a server into `dist-demo/`. It shows a recorded run of the lab with 10 virtual robots and refuses every change. The same build makes `draw.html`, a page in Portuguese for drawing walls, doors and a route by hand and seeing the 3D map of them at once.

## Demonstration

`scripts/scenario-rollout.sh 10` was run on 24 December 2026. Raw result: `benchmarks/results/scenario-rollout-20261224T131310Z.json`.

| Check | Result | What was observed |
| --- | --- | --- |
| baseline | Passed | 10 devices healthy on 1.0.0 |
| 1.1.0 succeeds everywhere | Passed | succeeded, 10 of 10 targets |
| canary first | Passed | the other targets started after the canary had finished |
| fleet healthy on 1.1.0 | Passed | 10 devices |
| 1.2.0 stops and is rolled back | Passed | rolled_back: rollout stopped: 1 failed, more than max_failures 0; release quarantined; 1 back on the previous version |
| canary rolled back on the device | Passed | ubot-001 rolled_back: critical service nav-core is STARTING (FAIL route planner self-check failed (defect built into lab release 1.2.0)) after 12000 ms; version 1.1.0 is running |
| other devices untouched | Passed | 9 skipped |
| 1.2.0 is quarantined | Passed | quarantined: deployment cc8f389b-46eb-4138-9b4f-c56a3cc7147c: 1 failed, more than max_failures 0 |
| all devices healthy on 1.1.0 after the rollback | Passed | 10 x 1.1.0 healthy |
| canary's current link | Passed | ubot-001: releases/1.1.0 |

![A defective release is stopped at the canary](docs/screenshots/deployment-rolled-back.png)

## Measured results

Machine: GitHub Actions runner, 4 cores of an AMD EPYC 9V74 80-Core Processor, 16 GB memory, Linux 7.0.0-1020-azure. All measured on 24 December 2026 at commit `05bb467`, in [this run](https://github.com/paulopotapov/UltraBot/actions/runs/51591501498), unless stated. The server and all robots share it, so there is no real network distance. Every figure comes from the named file in `benchmarks/results/`.

### Reliability experiments

100 runs, 100 passed. File: `server-snapshot-20261224T131830Z.json`.

| Fault | Passed | Detected, median | Detected, slowest | Recovered, median | Recovered, slowest |
| --- | --- | --- | --- | --- | --- |
| `corrupted_artifact` | 10 of 10 | 28 ms | 100 ms | 178 ms | 1.99 s |
| `cpu_stress` | 10 of 10 | 1.74 s | 2.56 s | 1.61 s | 2.10 s |
| `failed_startup` | 10 of 10 | 106 ms | 243 ms | 4.73 s | 5.15 s |
| `memory_pressure` | 10 of 10 | 1.26 s | 2.08 s | 1.02 s | 2.00 s |
| `network_delay` | 10 of 10 | 1.91 s | 2.23 s | 1.36 s | 1.69 s |
| `network_loss` | 10 of 10 | 3.48 s | 6.32 s | 400 ms | 1.68 s |
| `process_hang` | 10 of 10 | 3.14 s | 3.50 s | 278 ms | 321 ms |
| `process_kill` | 10 of 10 | 1 ms | 2 ms | 422 ms | 597 ms |
| `sensor_disconnect` | 10 of 10 | 145 ms | 192 ms | 152 ms | 274 ms |
| `server_interruption` | 10 of 10 | Not measured | Not measured | 4.01 s | 4.93 s |

Detection counts from the fault. Recovery counts from detection, and for faults that last a set time (CPU, memory, delay, network loss, sensor disconnect) from the end of the fault.
`server_interruption` counts from the server's return until every robot is connected again. "Not measured" means that the figure does not exist for that kind.

### Rates over the same session

| Measure | Result |
| --- | --- |
| Mean recovery time, all kinds, without the set duration of the faults that have one | 1.81 s over 100 runs |
| Mean time from the start of the fault to recovery, all kinds | 7.92 s over 100 runs |
| Runs that did not recover | 0 |
| Commands that succeeded | 20 of 21 (95.2%) |
| Deployments that succeeded | 2 of 3 (66.7%); the other one was the defective release |
| Rollbacks on a robot that succeeded | 11 of 11 (100.0%) |
| Size of `ultrabotos-server` image | 36.4 MB |
| Size of `ultrabotos-device` image | 141.4 MB |

### Fleet size

File: `scale-20261224T132516Z.json`. **100 robots is the largest size tested**, not a measured limit.

| Robots | Healthy | CPU of the whole machine | Round trip, median | Round trip, 95th percentile | Memory per robot | Update |
| --- | --- | --- | --- | --- | --- | --- |
| 10 | 10 | 5% | 0.31 ms | 0.44 ms | 6.4 MB | 4 robots in 3.7 s |
| 20 | 20 | 10% | 0.31 ms | 0.48 ms | 6.9 MB | 10 robots in 7.3 s |
| 40 | 40 | 13% | 0.28 ms | 0.43 ms | 7.3 MB | 20 robots in 15.2 s |
| 60 | 60 | 18% | 0.23 ms | 0.36 ms | 7.5 MB | 20 robots in 15.8 s |
| 80 | 80 | 15% | 0.36 ms | 0.82 ms | 7.6 MB | 20 robots in 16.1 s |
| 100 | 100 | 21% | 0.28 ms | 0.46 ms | 7.5 MB | 20 robots in 15.3 s |

An earlier build was measured in a GitHub Codespace (4 cores of an AMD EPYC 7763). CPU use with 10 robots over 15 seconds, as a share of one core (`benchmarks/results/cpu-20261224.json`): the server used 1.5% and all agents together 1.8% without API load. With one client requesting the overview as fast as it could (1025 requests in 17 seconds), the server used 28.4%. No CPU bottleneck was visible at this load. A function-level profile was not obtained, because the binaries have no symbols, and no performance work was done from it.

![A lab run with its evidence](docs/screenshots/lab-run.png)

## Tests

| Suite | Result on the final code |
| --- | --- |
| Agent and supervisor (C++) | 219 tests, 0 failed: 213 in the normal build and 6 inside a container |
| Server (Go, with race detector and PostgreSQL) | All 8 packages with tests passed |
| Dashboard against a mocked API (Playwright) | 81 passed; 4 picture jobs skipped by default |
| Dashboard against the running server | 11 passed: 8 workflow tests and 3 picture jobs |
| System failure scenarios | 10 of 10 passed, `system-tests-20261224T132023Z.json` |
| Shell scripts, Compose file, CI file and alert rules | Passed |

Eight of the dashboard tests, for the live map, were added later. The first three rows and the last otherwise come from the [test run](https://github.com/paulopotapov/UltraBot/actions/runs/51591502964) of the same commit.

The system scenarios are: corrupted package, disconnect during deployment, failing health checks, invalid signature, network interruption, persistence after full restart, repeated crashes, restart during installation (in this run the robot was still downloading when it was stopped), server killed during rollout, unregistered device.

The agent and supervisor suite also passed with AddressSanitizer and UndefinedBehaviorSanitizer, and an earlier build with ThreadSanitizer. ThreadSanitizer reports inside the system's gRPC and OpenSSL libraries are suppressed.
A separate review by AI agents confirmed 31 defects, which were corrected with regression tests. No human has reviewed the code.
Result files older than 24 December 2026, 13:00 UTC name commits from before the history was rewritten for publication, so those cannot be looked up here.
Earlier runs, including two system tests that failed because of a mistake in the test script, are kept in `benchmarks/results/`.

```bash
fleet-server/test.sh                                   # server, needs Docker
cmake -S edge-agent -B build/agent -G Ninja && ninja -C build/agent -j2 && ctest --test-dir build/agent
(cd frontend && npm ci && npx playwright install --with-deps chromium && npm run build && npm test)   # dashboard against a mocked API
tests/system/run.sh                                    # failure scenarios on the running fleet
scripts/lint.sh && observability/check.sh
```

The [CI workflow](../.github/workflows/ultrabotos.yml) runs these checks on every push that changes ultrabotOS, including the whole platform in containers. Started by hand with `measure`, it also repeats the measurements above and keeps the raw files.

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
- **One server process,** without high availability or tested backups.
- **Certificates are renewed by hand.** An alert warns 30 days before one ends. The server's is replaced by a script; a robot needs a new enrolment token.
- **Alerts appear only in the dashboard and in Prometheus.** No e-mail or message is sent.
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
The dashboard uses the Atkinson Hyperlegible fonts (SIL Open Font License) and three.js (MIT License). No licence has been chosen for it yet.
