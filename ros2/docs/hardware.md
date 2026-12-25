# Hardware and software apart

The driver node of agv-platform talks to its motors through one interface, `DriveInterface`. This
phase keeps that, adds interfaces for the encoders, the laser scanner and the inertial sensor, and
gives each a version without hardware. The real supervisor, arbitrator and driver node then run on
any computer. **A robot that works here has not been shown to work.** No device was connected.

```
supervisor -> wheel_cmd_safe -> driver node of agv-platform -> MotorDrive     -> VirtualDrive
              joint_states   <- SensorNode                  <- WheelEncoders  <- VirtualDrive
              scan           <- SensorNode                  <- RangeSensor    <- VirtualLidar
              imu            <- SensorNode                  <- InertialSensor <- VirtualImu
```

`ultrabot_drivers/devices.hpp` has the four interfaces. A real device gets a class of its own that
implements one, and nothing above it changes. `read()` returns `false` when there is no new valid
data. `SensorNode` then publishes nothing: an old value is never sent as a new one.

## Run it

```bash
ros2 run ultrabot_safety make_keystore KEYS --simulation
ros2 launch ultrabot_bringup virtual_robot.launch.py keystore:=KEYS
```

With keys, use Cyclone DDS, and a key for each other process as `make_keystore --help` says
(`simulation_panel` for the calls below). Without `keystore:=`, nothing is protected.

The robot starts stopped. `/operator/reset` releases it, if the button is held and nothing asks for a
movement. When one of the four processes ends, all end.

The certificate of agv-platform has expired, and the supervisor refuses it. The launch file makes one
for that run, called `SIMULATION-ONLY`, with the same limits. `preflight` refuses it on a robot.

## Break a device

`/sim/inject_fault` takes a device and a fault. `none` repairs it.

| Device | Fault | What happens |
| --- | --- | --- |
| `drive` | `lost_connection` | Commands are refused, the wheels run out, the encoders are silent. The robot stops |
| `drive` | `left_wheel_stuck` | One wheel stands still, and the robot turns |
| `drive` | `frozen_encoder` | The wheels turn and the encoders repeat their last speed |
| `drive` | `refuse_initialize` | Only at the start: `drive_fault_at_start:=refuse_initialize`. The program ends with status 1 |
| `lidar`, `imu` | `unavailable` | The topic is silent. Nothing in agv-platform uses either, so the robot goes on |

## What the tests show

With the real nodes and with keys, on Jazzy and Humble, in `ultrabot_bringup`:

| Claim | Test |
| --- | --- |
| It moves, and wheels, scanner and true position agree | `test_it_moves_and_the_sensors_agree` |
| Letting go of the button stops it until a reset | `test_letting_go_of_the_button_stops_until_a_reset` |
| A lost drive stops it, and only the encoders go silent | `test_a_lost_drive_stops_the_robot` |
| A lost sensor is silent and comes back | `test_a_lost_sensor_is_silent_and_comes_back` |
| A stuck wheel turns it | `test_a_stuck_wheel_turns_the_robot` |
| A drive that does not start ends everything | `test_a_drive_that_does_not_start_ends_everything` |
| The EtherCAT library is not in the program | `test_no_ethercat_in_the_simulated_robots` |

`ultrabot_drivers` tests each device on its own, `frozen_encoder` included.

## What is known and what is invented

| Value | Where it comes from |
| --- | --- |
| Wheels 0.5 m apart, 0.17 m in diameter | The configuration of agv-platform. Not measured |
| Speed limits | The code and certificate of agv-platform |
| How fast the wheels follow a command (0.05 s) | Invented |
| Range, noise and place of the scanner, noise of the inertial sensor | Invented |
| Whether the robot has a scanner or an inertial sensor at all, and which | **Unknown** |
| The room of 6 m by 4 m | Invented |

There is no weight, slip, slope, battery or collision here: the robot goes through a wall. Gazebo has
walls and weight ([simulation.md](simulation.md)). The wheels always turn the way the driver asks, so this says nothing about the wheel polarity (B11).

`SensorNode` was written for this phase and has only run on virtual devices.
