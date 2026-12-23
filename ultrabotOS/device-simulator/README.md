# Virtual robot services

Three small C++20 services that give the platform something real to supervise. They follow the service
runtime contract in `docs/CONTRACTS.md`. **Every reading is synthetic**, and nothing here can command motion.

| Service | What it does |
| --- | --- |
| `sensor-sim` | Computes synthetic lidar, battery and odometry values at 10 Hz. Answers `HEALTH`, `READINGS` and `DISCONNECT <ms>` on its health socket and on `$UBOS_RUN_DIR/sensor-sim.data`. While disconnected `READINGS` is `[]` and its own health stays `OK`. |
| `nav-core` | Reads `sensor-sim` five times a second. `FAIL` when the newest data is older than 1.5 s, `OK` again as soon as data returns. |
| `motion-mock` | Holds zero velocity on the `MockDriver` of the unmodified `agv-platform` submodule and reports its state. It accepts no other request than `HEALTH`. |

`nav-core` turns unhealthy during a long sensor loss and the watchdog then restarts it, as for any other failing
check. Its restart budget (10 in 60 s) is larger than the 7 to 9 restarts that a two-minute loss can cause, so that a sensor fault
does not end in `FAILED`.

| Release | Difference |
| --- | --- |
| 1.0.0 | six readings; `nav-core` uses the raw lidar distance |
| 1.1.0 | adds the readings `lidar_min_distance_filtered` and `battery_runtime`; `nav-core` uses the filtered distance and reports a zone |
| 1.2.0 | like 1.1.0, but `nav-core` starts and always answers `FAIL` |
| 1.9.0 | lab release, notes `lab:failed-startup`: `nav-core` exits with code 70 at start-up |

    cmake -S . -B build -G Ninja && ninja -C build && ctest --test-dir build

`scripts/build-releases.sh` turns `build/releases/<version>/` into signed artifacts.
