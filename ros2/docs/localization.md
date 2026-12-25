# Where the robot is

The simulated robot makes a map of a building, and finds itself on a saved one. In simulation only:
**nobody knows whether the real robot has a scanner**, and every number of the scanner here is an
assumption of [`geometry.yaml`](../src/ultrabot_description/config/geometry.yaml). No result here says
how well the real robot would do.

```
map ── slam_toolbox or amcl ──> odom ── wheel_odometry ──> base_link ── robot_state_publisher ──> parts
       (scan)                            (joint_states, imu)
```

Each arrow has one source. Nothing here moves the robot or can hold or release it, and the safety nodes
do not use any of it.

## Run it

```bash
ros2 launch ultrabot_localization localization.launch.py mode:=mapping   # makes a map
ros2 service call /operator/reset std_srvs/srv/Trigger                   # it starts stopped
ros2 run ultrabot_simulation tour                                        # drives past every room
ros2 run nav2_map_server map_saver_cli -f my_map

ros2 launch ultrabot_localization localization.launch.py map:=$PWD/my_map.yaml   # uses the map
```

| Argument | Values |
| --- | --- |
| `mode` | `localization`, or `mapping` |
| `map` | A saved map. Without it, `maps/clinic.yaml` |
| `x`, `y`, `yaw` | Where the robot is on the map at the start, about. A map begins where the robot stood when it was made |
| Others | Those of [simulation.md](simulation.md). With `simulator:=virtual` it also runs on Humble |

`tour` takes its way from the building's file and its place from the simulator. It is a tool to make
maps and tests, not navigation: it avoids nothing.

On Humble, a computer that keeps ROS 2 to itself (`ROS_LOCALHOST_ONLY=1`) allows Cyclone DDS ten
processes, and this needs more. `scripts/test.sh` shows the setting that raises it.

## What was measured

One run each, with keys. The way: from the corridor into room A, back, and to the door of the ward.
The error is the distance to the place that the simulator knows.

| | Gazebo, Jazzy | Light, Jazzy | Light, Humble |
| --- | --- | --- | --- |
| Mapping: largest error on the way | 0.02 m | 0.04 m | 0.03 m |
| `wheel_odometry` at the end | 0.02 m, 0.01 rad | 0.002 m, 0.001 rad | 0.003 m, 0.001 rad |
| `odom` of agv-platform at the end | 0.68 m, 0.31 rad | 0.89 m, 0.42 rad | 0.92 m, 0.44 rad |
| Occupied cells of the new map within 0.15 m of a real wall | 100 % | 100 % | 100 % |
| Localisation: started 0.25 m and 0.1 rad wrong, ended with | 0.01 m, 0.01 rad | 0.04 m, 0.002 rad | 0.04 m, 0.04 rad |

The simulated floor is flat, the wheels hardly slip, and nobody walks past. Real errors will be larger.

`maps/clinic.yaml` was made in Gazebo with the whole tour. It shows 79 % of the walls and furniture. The
rest are backs of furniture against a wall and the wall behind them, which no scanner sees.

## Why a new odometry

`odom` of agv-platform gets the direction wrong in curves ([simulation.md](simulation.md)).
`wheel_odometry` adds up the angles of the wheels and takes the turning from the inertial sensor, or
from the wheels when that is silent. It publishes `odometry`, a new topic. agv-platform is not changed, and
**its supervisor still checks the speed with its own `odom`**.

## What the tests show

`ultrabot_localization`, with keys and all safety nodes:

| Claim | Test |
| --- | --- |
| The robot makes a map, knows its place while it does, and the transforms are one tree | `test_it_makes_a_map` |
| It corrects a wrong start on a saved map. Without the scanner its place on the map gets old, which the time of the transform shows. It is right again after the scanner is back | `test_it_finds_itself_on_a_saved_map` |
| The saved map is the clinic, and the comparison notices a map that is 0.4 m off | `test_saved_map.py` |
| Curves, a silent inertial sensor, its drift, and readings that are no numbers | `test_odometry_integrator.cpp` |

## Limits

- It corrects a start that is some decimetres wrong. A start in another room is not noticed: `amcl` then
  believes the wrong place.
- A lost scanner stops nothing. Who uses the place must look at its time. Navigation has to do that.
- Glass, mirrors, moved furniture, people and long corridors without features are not tested.
- When slam_toolbox, `amcl` or the map cannot start, the log says so and `map` is missing. The rest runs on.
