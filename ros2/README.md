# UltraBot on ROS 2

Builds agv-platform on ROS 2 Jazzy and Humble without changing it, and runs it on a virtual robot:
mapping, navigation and simulated missions. For development only. Read [docs/limits.md](docs/limits.md)
for what a simulation does not tell and [docs/security.md](docs/security.md) before any use on a robot.

## Start

With Docker, on Linux x86-64. The first run downloads about 2 GB of pinned packages.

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
source ros2/ws/jazzy/install/local_setup.bash
ros2 launch ultrabot_missions virtual_robot.launch.py gui:=true
```

Then ask for a mission. Positions are in the map frame, which starts where the robot starts:

```bash
ros2 service call /request_mission ultrabot_interfaces/srv/RequestMission "{mission_id: test-1,
  requested_by: me, type: 0, area: {points: [{x: 0.5, y: -2.25}, {x: 2.9, y: -2.25},
  {x: 2.9, y: -0.85}, {x: 0.5, y: -0.85}]}}"
ros2 topic echo /mission_status
ros2 service call /control_mission ultrabot_interfaces/srv/ControlMission "{mission_id: test-1, command: 0}"
```

Commands: 0 pause, 1 resume, 2 cancel. After a safety stop, somebody has to release it
(`ros2 service call /virtual_operator/reset std_srvs/srv/Trigger`) and then resume the mission.

## Packages

| Package | What it does | Jazzy | Humble |
| --- | --- | --- | --- |
| `somanet` | Patched copy of agv-platform, made by `prepare.sh` | yes | yes |
| `ultrabot_interfaces` | Messages and services | yes | yes |
| `ultrabot_drivers` | Virtual motors, encoders, lidar and IMU with faults to inject; odometry | yes | yes |
| `ultrabot_safety` | Access rights, checks, simulation certificate | yes | yes |
| `ultrabot_bringup` | Starts the safety chain in order; virtual operator | yes | yes |
| `ultrabot_description` | Shape of the robot, mostly assumed | yes | yes |
| `ultrabot_simulation` | An invented clinic, in Gazebo or without physics | yes | without Gazebo |
| `ultrabot_navigation` | SLAM Toolbox, AMCL and Nav2 | yes | not configured |
| `ultrabot_missions` | Accepts, refuses and runs missions | yes | logic tested, no navigation |

## agv-platform

The submodule stays at its commit, untouched. `prepare.sh` copies it to `ws/src/somanet` and applies
`patches/somanet`, each of which says why it is needed and changes only what stops the code from
compiling. `known-failures.txt` lists the two upstream tests that fail and why. CI accepts those two
and nothing else, and also fails when one of them starts to pass.

No code or configuration of autonomous-navigation is used, because it has no licence.

## Make a new map

```bash
ros2 launch ultrabot_navigation simulated_navigation.launch.py localization:=slam
# drive it round with goals, for example from RViz, then
ros2 run nav2_map_server map_saver_cli -f my_map
```
