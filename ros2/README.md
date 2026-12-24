# agv-platform on ROS 2 Jazzy and Humble

Compiles agv-platform without changing its repository, runs its tests, and puts keys and rights
around its safety chain ([docs/security.md](docs/security.md)). No simulation, no navigation, no
missions. For development only. It is **not** approved for a robot:
read [docs/blockers.md](docs/blockers.md).

## Build and test

With Docker, on Linux x86-64. The first run downloads the pinned packages.

```bash
git submodule update --init agv-platform
ros2/scripts/docker.sh jazzy scripts/build.sh
ros2/scripts/docker.sh jazzy scripts/test.sh
```

Or on Ubuntu 24.04 with Jazzy, or 22.04 with Humble, installed:

```bash
source /opt/ros/jazzy/setup.bash
ros2/scripts/prepare.sh
rosdep install --from-paths ros2/ws/src --ignore-src -y
ros2/scripts/build.sh && ros2/scripts/test.sh
```

## What is here

| Path | What it is |
| --- | --- |
| `patches/somanet` | Five patches, each with its reason. [docs/patches.md](docs/patches.md) says what they change and how that is checked |
| `scripts/prepare.sh` | Copies agv-platform to `ws/src/somanet` and patches the copy. The submodule stays at its commit |
| `env` | The packages that each version needs, and lock files with their exact builds |
| `src/agv_platform_checks` | Tests that compare the patched copy with the original |
| `src/ultrabot_safety` | Who may command the robot or release a stop, the keys for it, and checks before a start |
| `known-failures.txt` | Tests of agv-platform that fail, and the exact messages. [docs/investigations.md](docs/investigations.md) explains them |
| `excluded-tests.txt` | What does not run, and why |
| `expected-tests.txt` | How many tests each package must run |

## How the result is judged

CI runs on every pull request, with pinned packages and with the official ones of the day. Its
summary page shows how many tests passed, failed as known, failed anew, were skipped or did not run,
and lists every test. A known failure never counts as passed. CI fails when a new test fails, a
known one fails with other messages or passes, a test is skipped, or the number of tests changes.
`scripts/test_check_results.py` tests those rules.

No code or configuration of autonomous-navigation is used, because it has no licence.
