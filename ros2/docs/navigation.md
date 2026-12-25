# Driving to a place

Nav2 plans a way to a place on the saved map and drives the simulated robot there. In simulation only,
with an assumed scanner and an assumed body. **It is not a safety function**, it is not approved for a
robot, and no result here says how a real one would do. No missions yet.

```
controller, recoveries -> velocity_smoother -> collision_monitor -> navigation -> arbitrator -> supervisor -> driver
------------------- Nav2, one process, one key -------------------  cmd_vel_auto
```

The supervisor and the arbitrator of agv-platform are not changed, and stay above all of this.

## Run it

```bash
ros2 launch ultrabot_navigation navigation.launch.py          # or simulator:=virtual, also on Humble
ros2 service call /operator/reset std_srvs/srv/Trigger        # it starts stopped
ros2 run ultrabot_navigation go 5.2 0.0                       # metres on the map. Ctrl-C gives up
```

The map begins where the robot stood when it was made. `world:=clinic_changed` has a trolley in the
corridor and a closed door that are not on the map. The other arguments are those of
[localization.md](localization.md).

## `navigation`, the last filter

Only this small process has the right to `cmd_vel_auto`. Nav2 has not, so nothing of it reaches the arbitrator
without passing here. A speed passes when all of this is true:

- there is a goal;
- the robot knew its place on the map within the last 0.7 s;
- the speed is a number between -0.04 and 0.15 m/s and up to 0.19 rad/s.

When the supervisor stops the robot, `navigation` cancels the goal. After somebody has released the stop, the
robot waits for a new goal. It never drives on by itself.

After a lost scanner it may drive on by itself when the scanner is back, as long as Nav2 has not given up.

## Speeds

They come from agv-platform, not from Nav2. Its supervisor latches a stop when command and odometry differ
too much, and that odometry is slow (B5 in [blockers.md](blockers.md)). So the whole range from reverse to
ahead stays below 0.2 m/s. A test checks that. Raise nothing before that odometry is corrected.

## What the tests show

`ultrabot_navigation`, with keys and all safety nodes, on both versions and, on Jazzy, both simulators:

| Claim | Test |
| --- | --- |
| It reaches a room, the ward and the corridor within 0.2 m and 0.2 rad, and touches nothing | `test_it_reaches_its_goals` |
| It gives up a goal inside a wall or outside the building | `test_it_refuses_places_where_it_cannot_be` |
| It goes round the trolley, tries its recoveries at the closed door, gives up, and then reaches another goal | `test_it_goes_round_something_new_and_gives_up_at_a_closed_door` |
| It stops in front of a box that appears while it drives. Gazebo only | `test_it_stops_for_something_that_appears_in_front` |
| It stops when the goal is cancelled, and without its scanner | `test_it_stops_when_the_goal_is_cancelled`, `test_it_stops_without_its_scanner` |
| After a stop and its release it stands still until there is a new goal | `test_after_a_stop_it_waits_for_a_new_goal` |
| The rules of `navigation`, one by one | `test_command_gate.cpp` |
| The body of the model fits the footprint, and the speeds the supervisor | `test_configuration.py` |

In single runs it ended 0.02 to 0.09 m from its goals, and kept 0.14 to 0.18 m from the trolley.

## Limits

- **It sees only what is at the height of the scanner**, assumed to be 0.35 m. It drives into a table top, a
  low box, a foot or a step.
- Nothing predicts how people move. Something that comes from the side or faster than it can brake is hit.
- It believes the map about where there is floor. Stairs and thresholds are unknown to it.
- A start in the wrong room is not noticed ([localization.md](localization.md)).
- When a server of Nav2 cannot start, the log says so and no goal is accepted.
- The doors here are 1.2 m wide. Narrower ones are not tested.
