# Blockers for use on a robot

Read in the source of agv-platform at `da4ff18`. **None is corrected here.** Corrections change how
the robot behaves in danger, and need a qualified safety review. Until all are closed, this code must
not move a robot. The words "must not" are ours: nothing in the software prevents it.

| # | Finding | Where | Effect |
| --- | --- | --- | --- |
| B1 | Any node may publish `wheel_cmd_safe` | `somanet_lifecycle_node.cpp:171` | Goes around the supervisor, also during a stop |
| B2 | Any node may publish `CLEAR`, `RESET` or `RECOVERED` | `safety_supervisor_node.cpp:649` | Releases a latched stop |
| B3 | The driver publishes `RECOVERED` by itself | `somanet_lifecycle_node.cpp:373` | A stop, whatever its cause, can end without a person |
| B4 | The age of `deadman_status` is never checked | `safety_supervisor_node.cpp:543`, `586` | If the node that reads the button dies while it is held, the robot may go on |
| B5 | Odometry limits wheel acceleration to 5000 mRPM/s, 0.045 m/s² on 0.17 m wheels; the supervisor allows 0.5 m/s² | `odometry_calculator.cpp:117` | Odometry lags behind; the check that compares it with the command can stop the robot without cause |
| B6 | The plausibility threshold is 0.2 m/s; the driver goes no faster than 20000 mRPM, 0.178 m/s | `command_limiter.hpp:42`, `certified_safety_params.yaml:74` | A dead encoder on a straight is not noticed |
| B7 | Without a PIN file, `1234` is accepted | `maintenance_mode_manager.cpp:188` | No effect while nothing calls maintenance mode. Open to anyone once something does |
| B8 | The certificate expired on 2026-10-31 and the owner of the key is unknown | `certified_safety_params.yaml:33` | The supervisor refuses to start, as it should |
| B9 | The signature is a shared secret (HMAC) that the robot holds | `certified_params_validator.cpp` | Who can read the key can sign other limits |
| B10 | `require_deadman` and `enable_plausibility_check` are ordinary parameters, outside of the certificate | `safety_supervisor_node.cpp:267` | A configuration file can switch both protections off without anything noticing |
| B11 | The wheel polarity is not settled | [investigations.md](investigations.md) | The robot could turn when told to go straight, unnoticed |
| B12 | The audit of refused access is incomplete | [investigations.md](investigations.md) | Attempts cannot be reconstructed |

Further findings that were not public before are reported to the project owner and not listed here,
because this repository is public.

With the keys of phase 2 ([security.md](security.md)), B1 is closed, and B2 is closed to all but the
operator and the driver. `preflight` reports B7, B8 and B10. Without the keys, all stay open.

B1 to B6 also have tests that show them in simulation. Those are on the branch
`claude/project-thread-l2x6v2` (pull request 1), not here.

## Also open

- Patches 0002 and 0003 have no qualified human review.
- `LICENSE` of agv-platform says public domain, `package.xml` says Apache-2.0.
- SOEM is under GPLv2 with an exception, and use as an EtherCAT master may need a licence of
  Beckhoff. To be checked before distribution.
- The EtherCAT driver compiles and starts. It was never connected to a drive.
- Emergency stop circuit, brakes, bumpers, presence detection and lamps: no documentation, no access.
