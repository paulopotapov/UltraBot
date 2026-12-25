# Who may do what

agv-platform accepts commands, and the release of a stop, from any node on the network
([blockers.md](blockers.md)). This phase puts keys and rights around it, with SROS2. **Not one line
of agv-platform changes**, and the robot reacts to danger exactly as before. It ran on a mock drive
only. It is not an approval for a robot.

## The chain

```
navigation -> cmd_vel_auto   \
operator   -> cmd_vel_manual  -> arbitrator -> cmd_vel -> supervisor -> wheel_cmd_safe -> driver
                                                              ^
operator   -> deadman_status, release of a stop --------------|
driver     -> odom, faults of the drives ---------------------|
```

## The rights

`ultrabot_safety/rights.py` is the only table. The keys, the audit and the tests are made from it.
What it does not name is refused.

| Process | May publish | May call |
| --- | --- | --- |
| `driver` | `odom`, `tf`, `safety/fault_events` | - |
| `supervisor` | `wheel_cmd_safe`, `safety_stop`, `diagnostics` | - |
| `arbitrator` | `cmd_vel`, `active_command_source`, `diagnostics` | - |
| `operator` | `deadman_status`, `cmd_vel_manual`, `safety/fault_events` | - |
| `operator_panel` | - | the reset of the operator |
| `navigation` | `cmd_vel_auto` | - |
| `monitor` | - | - |
| `ultrabotos` | - | `request_mission`, `control_mission` |

- **UltraBotOS only asks.** It has no message for a speed, a release or an emitter. The two mission
  services do not exist yet. The robot may refuse a mission.
- **Nobody has a right over the lifecycle or the parameters of the three safety nodes**, not even the
  operator. They start by themselves with `--autostart`, and a change means a new start.
- `cmd_vel_semi_auto`, `cmd_vel_emergency` and `cmd_vel_test` are closed: nothing uses them.
- Everybody with a key may read every topic, except UltraBotOS, which reads four.

### Without hardware

`make_keystore DIRECTORY --simulation` adds twelve processes. Five run the simulated robot:
`virtual_robot`, `virtual_operator`, `simulation_panel`, `gazebo_bridge` and `description`. They can
break devices and hold the button from a distance. Six find out where it is
([localization.md](localization.md)): `odometry`, `slam`, `map_server`, `amcl`,
`localization_manager` and `map_saver`. Those cannot move, hold or release the robot. `nav2` plans
and drives, but cannot command the arbitrator: only `navigation` can
([navigation.md](navigation.md)), and a robot has that key too. `simulation_panel` may ask for a
goal. A keystore for a robot never gets any of them, and `preflight` refuses one that has them.

## Use

```bash
ros2 run ultrabot_safety make_keystore DIRECTORY       # then take DIRECTORY/private off the robot
ros2 run ultrabot_safety preflight --keystore DIRECTORY --params FILE...
ros2 run ultrabot_safety graph_audit --ros-args --enclave /ultrabot/monitor
```

`make_keystore --help` says how each process gets its key. Tested with Cyclone DDS
(`RMW_IMPLEMENTATION=rmw_cyclonedds_cpp`). `preflight` also looks at the PIN file, the certificate,
and at parameter files that switch a protection off. `graph_audit` sees an unexpected publisher. It
does not stop one.

## What the tests show

On Jazzy and Humble, with the real supervisor, arbitrator and driver node:

| Claim | Test |
| --- | --- |
| With keys, navigation moves the robot | `test_the_chain_moves_for_navigation` |
| No other process, with a key or without, gets a command through, on any of the seven command topics | `test_nobody_else_can_command` |
| Only the operator releases a stop, and only its panel can ask for that | `test_only_the_operator_releases_a_stop` |
| Nobody can switch a safety node or change its parameters | `test_nobody_can_switch_the_nodes_or_change_their_parameters` |
| UltraBotOS cannot read more than its topics | `test_ultrabotos_reads_only_its_own_topics` |
| A process whose key is missing does not start | `test_without_its_key_a_process_does_not_start` |
| `preflight` and the table itself | `test_checks.py` |

## What this does not solve

- **The driver keeps its right to release a stop** (B3). It has to report faults on the same topic, and
  rights cannot tell a fault from a release. Only a change in agv-platform can.
- Whoever is root on the robot has all the keys. A process that is taken over has the rights of its key.
- A robot started without the three `ROS_SECURITY_*` variables has no protection.
- B4 to B6, B8, B9, B11 and B12 stay as they are.

## Needs a qualified safety review

Proposals. None is implemented, because they change how the robot behaves in danger.

1. Release a stop only on a request of a person, never on the driver's own recovery (B3).
2. Treat a button that has been silent for too long as released (B4).
3. Correct the acceleration limit of the odometry, and set the thresholds again with it (B5, B6).
4. Refuse to start without a PIN file (B7), and with a protection switched off (B10).
5. Decide who signs the limits, with a signature whose private key is not on the robot (B8, B9).
6. Read patches 0002 and 0003 line by line.
