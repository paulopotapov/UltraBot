# The robot in Gazebo

A model of the robot in two invented buildings, with the real supervisor, arbitrator and driver node
of agv-platform. It shows that the software works together. It is **not** a copy of the UltraBot, and
no result here says anything about how the real robot moves, stops or measures.

```
supervisor -> wheel_cmd_safe -> driver node of agv-platform -> GazeboDrive -> wheel joints in Gazebo
              joint_states, scan, imu  <-  SensorNode  <-  GazeboDrive, GazeboLidar, GazeboImu
```

The devices of Gazebo sit behind the interfaces of [hardware.md](hardware.md), so nothing above them
knows whether they are simulated. Everything runs on the clock of the computer, as on a robot. The
time of Gazebo stays below the interfaces.

## Run it

```bash
ros2 launch ultrabot_simulation simulation.launch.py gui:=true          # Gazebo, on Jazzy
ros2 launch ultrabot_simulation simulation.launch.py simulator:=virtual # without Gazebo, also on Humble
ros2 service call /operator/reset std_srvs/srv/Trigger                  # it starts stopped
ros2 topic pub -r 20 /cmd_vel_auto geometry_msgs/msg/Twist '{linear: {x: 0.1}}'
```

| Argument | Values |
| --- | --- |
| `world` | `clinic`, `corridor` with four rooms, a table above the scanner and a box below it, or `clinic_changed` with a trolley and a closed door |
| `simulator` | `gazebo`, or `virtual`: the light simulation, where the robot goes through walls |
| `driver_tf` | `true`, or `false` when another node says where the robot is |
| `keystore`, `drive_fault_at_start` | As in [hardware.md](hardware.md). `/sim/inject_fault` works in both |

A building is one file in `ultrabot_simulation/worlds`. Both simulators read it, and so does
`ros2 run ultrabot_simulation tour --world NAME`, which drives past every room. Gazebo Harmonic has
no official packages for Humble, so there only `virtual` runs.

Keys protect the ROS 2 side. Gazebo has its own network, `gz-transport`, without protection: run it on
a computer that others cannot reach.

## What is known about the robot

[`geometry.yaml`](../src/ultrabot_description/config/geometry.yaml) is the only place with numbers for
the model, and says for each where it comes from. A test fails when one has no source.

| Known, from the configuration of agv-platform, not measured | Assumed |
| --- | --- |
| Wheels 0.5 m apart | Size, mass and clearance of the body, width and mass of the wheels, casters |
| Wheels 0.17 m in diameter | Friction with the floor |
| | Whether there is a scanner or an inertial sensor. Their place, range, rate and noise |

Not in the model at all:

- **Motors.** The joints reach any speed at once. Torque, current, delay and braking distance are unknown.
- **The disinfection lamps.** They are not modelled, connected or commanded.
- Emergency stop circuit, brakes, bumpers, battery, cables, slopes, thresholds, wet floors, people.
- Glass, mirrors and sunlight, which disturb a real scanner.

To replace an assumption, measure it, change its value and its source together, and run the tests.

## What the tests show

`ultrabot_simulation`, with keys, in both buildings and, on Jazzy, both simulators:

| Claim | Test |
| --- | --- |
| At least 90 % of the beams of the scanner measure the walls and boxes of the file within 0.15 m | `test_the_lidar_sees_the_building` |
| Every part has its place in the transforms | `test_every_part_has_a_place` |
| Gazebo's walls stop the robot, those of the light simulation do not | `test_only_gazebo_has_solid_walls` |
| It goes where its wheels say, straight and in curves, and the inertial sensor agrees | `test_it_goes_where_its_wheels_say` |
| Letting go of the button stops it | `test_letting_go_of_the_button_stops_it` |
| A lost scanner or inertial sensor is silent. A lost drive stops the robot | `test_devices_fail_alone` |
| Without Gazebo, the drive does not start and the program ends with status 1 | `test_without_gazebo_the_drive_does_not_start` |
| A flat scanner misses the table top and the low box | `test_a_flat_lidar_sees_only_what_is_at_its_height` |

Here nothing in the robot reacts to a wall: in Gazebo it pushes against it with turning wheels.
Only [navigation](navigation.md) avoids obstacles, and it is not a safety function.

## Finding: the odometry of agv-platform gets the direction wrong in curves

Five seconds straight at 0.15 m/s, five seconds at 0.12 m/s and 0.2 rad/s, then four seconds standing
still. One run in each simulator, in `clinic`:

| | Turned | The odometry of agv-platform says |
| --- | --- | --- |
| Gazebo | 1.08 rad (62°) | 1.38 rad (79°) |
| Light simulation | 1.00 rad (57°) | 1.38 rad (79°) |

The cause is B5 in [blockers.md](blockers.md): the odometry lets a wheel change its speed by only
0.045 m/s², and the wheels of a curve start and stop at different speeds. On a straight line from
standstill to standstill the error cancels out. The angles of the wheels themselves were
within 0.05 rad of the true direction, so [localisation](localization.md) uses those.
Nothing in agv-platform was changed.
