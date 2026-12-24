# What the simulation does not tell

A virtual robot that completes a mission shows that the software parts work together. It is **not**
an industrial, safety or disinfection validation, and no number here describes the real robot.

## Assumed, never measured

`src/ultrabot_description/config/geometry.yaml` says for each number where it comes from. Only the
wheel separation (0.5 m) and the wheel diameter (0.17 m) come from agv-platform. Everything else is
an assumption: size and weight of the body, casters, position and kind of the lidar and of the IMU,
their noise. The footprint in `navigation.yaml` and the clearance and lane width of the missions
follow from those assumptions. The lane width does **not** represent the reach of a disinfection lamp.

## Simplified

- Wheel motors reach any commanded speed. Real ones have torque, delay and current limits.
- The floor is flat and even. No thresholds, cables, lifts, wet floors or slopes.
- A flat lidar scan at one height. It misses what is lower or higher, and glass and mirrors look solid.
- Nothing in the clinic moves, except boxes that the tests put there. No people.
- The clinic is invented.
- EtherCAT is not simulated. The driver code that talks to the motors compiles, and was never run.

- Navigation passes close: in the tests it came within 0.12 m of a box and 0.08 m of a closed door
  without touching them. Those margins hold for the assumed footprint and the simulated lidar only.

## Treatment

`treatment_simulated` in `mission_status` is true while a real robot would be treating. It is only a
field in a message. No emitter is modelled, connected or commanded anywhere, and the area covered
says where the robot drove, not what dose arrived.

## Before any of this runs on a robot

1. The review listed in [security.md](security.md).
2. Measure everything marked ASSUMED, and tune the navigation again.
3. SOEM is under GPLv2 with an exception, and using it as an EtherCAT master may need a licence of
   Beckhoff. Somebody has to check this before distribution.
4. Tests on the robot by qualified people, starting with the wheels off the floor. Outside this work.
