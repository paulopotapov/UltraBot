# Safety and security model

What protects the robot today, where it is weak, what this workspace adds around it, and what needs
a qualified person. The agv-platform safety code runs here as it is: nothing in its behaviour was
changed. Everything below was read in the source, and what says *tested* runs in simulation in CI.
None of it was tried on a robot.

## The chain

```
navigation -> velocity_smoother -> collision_monitor -> cmd_vel_auto
                                                            |
joystick, semi-automatic, emergency, test inputs -> command_arbitrator -> cmd_vel
                                                            |
deadman_status, safety/fault_events, odom ----------> safety_supervisor -> wheel_cmd_safe
                                                            |
                                                      somanet_driver -> motors
```

UltraBotOS is outside of it. It may ask for a mission, which the robot may refuse, and read its
state. It has no message for a speed, a safety release or an emitter.

## Weaknesses found in agv-platform

| # | Finding | Effect | Test |
| --- | --- | --- | --- |
| 1 | Any node may publish `wheel_cmd_safe` | Goes around the supervisor, also during a stop | `test_known_weakness_commands_can_go_around_the_supervisor` |
| 2 | Any node may publish `CLEAR`, `RESET` or `RECOVERED` on `safety/fault_events` | Releases any latched stop | `test_known_weakness_any_node_can_release_a_stop` |
| 3 | The driver publishes `RECOVERED` by itself when the drives answer again | A stop, whatever its cause, ends without a person, and movement resumes if commands go on | `test_known_weakness_drive_recovery_releases_the_stop` |
| 4 | The supervisor never checks the age of `deadman_status` | If the node that reads the button dies while it is held, the robot goes on | `test_z_known_weakness_robot_goes_on_when_the_deadman_node_dies` |
| 5 | Driver odometry limits wheel acceleration to 5000 mRPM/s, which is 0.045 m/s², while the supervisor allows 0.5 m/s² | `odom` lags behind every change of speed. The supervisor compares commands with it, so normal turns can latch a stop | `test_known_weakness_driver_odometry_lags_behind` |
| 6 | The plausibility threshold, 0.2 m/s, is above the highest speed of the driver, 0.178 m/s (20000 mRPM on 0.17 m wheels) | A dead encoder is not noticed on a straight | `test_known_weakness_frozen_encoder_is_not_noticed_at_our_speeds` |
| 7 | Without a PIN file, maintenance mode accepts `1234`, which is in the source | Anyone can enter it | `ultrabot_safety` `preflight` reports it |
| 8 | The certificate expired on 2026-10-31 and nobody knows who holds the signing key | The supervisor refuses to start, as it should | `test_supervisor_refuses_the_upstream_certificate` |
| 9 | The limits are signed with a shared secret (HMAC) that the robot holds | Whoever can read the robot's key can sign new limits | - |

The `known_weakness` tests pass while the weakness exists. When one fails, the weakness was
corrected: change the test and this table together.

## What this workspace adds, without changing that code

- **Keys and rights for each process** (SROS2). `ros2 run ultrabot_safety make_keystore DIR`, then
  `stack.launch.py keystore:=DIR`. Only the supervisor can publish `wheel_cmd_safe`, only the
  arbitrator `cmd_vel`, only the operator and the driver `safety/fault_events`. This closes 1 and 2
  against everybody but the driver itself. *Tested* in `test_access_control.py`, with Cyclone DDS.
- **`graph_audit`**: lists nodes that publish where they should not. It detects, it does not prevent.
- **`preflight`**: checks the PIN file, the certificate and its key before a real robot is started.
- **Missions** stop on a safety stop, on a released or silent deadman, and on a lost position, and
  wait for an explicit resume. So 3 and 4 do not restart or continue a *mission*. They still apply
  to every other source of commands. *Tested.*
- **Speeds** stay inside the range in which 5 cannot latch a stop.
- **Own odometry** for navigation, so that 5 does not spoil the map. The supervisor still reads `odom`.

## Simulation certificate

The simulation launch files copy the configuration to a temporary folder, sign it with a random key
that lives for one run, valid for one day, and show it to the supervisor process only. It is named
`SIMULATION-ONLY`, the limits are the same, and `preflight` rejects it. The launch files that use it
start only virtual drives: they contain no way to open an EtherCAT interface.

## Needs a qualified safety review

Proposals. None is implemented, because they change how the robot behaves in danger.

1. Release a stop only on an authenticated request of a person, never on the driver's own recovery (2, 3).
2. Treat a deadman that has been silent for longer than the watchdog time as released (4).
3. Correct the acceleration limit of the odometry, and check the thresholds again with it (5, 6).
4. Refuse to start without a PIN file (7).
5. Decide who signs the limits, and use a signature whose private key is not on the robot (8, 9).
6. Decide whether a hand-held deadman suits a robot that works alone in a room.
7. Read patches 0002 and 0003 line by line. They touch the supervisor and the arbitrator, only so
   that they compile.

## Not covered yet

- Nav2 and the missions have no keys yet, so `keystore:=` works for the safety chain alone.
- Keys on the robot are files. Whoever is root on it has them all.
- The emergency stop circuit, brakes, bumpers, presence detection and lamps: no documentation, no access.
