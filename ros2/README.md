# agv-platform on ROS 2 Jazzy and Humble

Compiles agv-platform without changing its repository, runs its tests, puts keys and rights around
its safety chain ([docs/security.md](docs/security.md)), and runs that chain without hardware
([docs/hardware.md](docs/hardware.md)), also in Gazebo ([docs/simulation.md](docs/simulation.md)), where the robot
makes maps, finds itself on them ([docs/localization.md](docs/localization.md)) and drives to a place
([docs/navigation.md](docs/navigation.md)). No missions. For development only. It is **not** approved for a robot: read
[docs/blockers.md](docs/blockers.md).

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

## Run it without hardware

After the build, in a shell with ROS 2 and `ros2/ws/<version>/install/local_setup.bash`:

```bash
ros2 launch ultrabot_simulation simulation.launch.py gui:=true   # Gazebo, on Jazzy
ros2 launch ultrabot_localization localization.launch.py         # the same, and it knows where it is
ros2 launch ultrabot_navigation navigation.launch.py             # the same, and it drives by itself
ros2 launch ultrabot_bringup virtual_robot.launch.py             # or without a simulator
ros2 service call /operator/reset std_srvs/srv/Trigger        # it starts stopped
ros2 topic pub -r 20 /cmd_vel_auto geometry_msgs/msg/Twist '{linear: {x: 0.1}}'
```

[docs/hardware.md](docs/hardware.md) says how to run it with keys and how to break a device.

## What is here

| Path | What it is |
| --- | --- |
| `patches/somanet` | Six patches, each with its reason. [docs/patches.md](docs/patches.md) says what they change and how that is checked |
| `scripts/prepare.sh` | Copies agv-platform to `ws/src/somanet` and patches the copy. The submodule stays at its commit |
| `env` | The packages that each version needs, and lock files with their exact builds |
| `src/agv_platform_checks` | Tests that compare the patched copy with the original |
| `src/ultrabot_safety` | Who may command the robot or release a stop, the keys for it, and checks before a start |
| `src/ultrabot_drivers` | The interfaces for motors, encoders and sensors, and devices without hardware behind them |
| `src/ultrabot_interfaces` | The one service that breaks a virtual device |
| `src/ultrabot_bringup` | Starts the whole chain on the virtual devices |
| `src/ultrabot_description` | The model of the robot. Each number says where it comes from |
| `src/ultrabot_simulation` | Two invented buildings, and the robot in them, in Gazebo or without it |
| `src/ultrabot_localization` | Odometry from the wheels, making maps with slam_toolbox, and finding the robot on one |
| `src/ultrabot_navigation` | Nav2, and the one process that hands its speeds to the arbitrator |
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
