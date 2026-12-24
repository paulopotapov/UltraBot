# The two tests that fail

Both fail on the unmodified source files. Nothing was corrected: each needs a decision that this
repository does not hold the facts for.

## Wheel polarity

`CommandLimiterTest.AppliesClampingAndWheelPolarities`

**Facts**

- The test sets left +1 and right -1, asks for 2 m/s forwards and 3 rad/s to the left, and expects a
  negative left and a positive right speed. The code gives left +20000 and right -20000 mRPM.
- The code multiplies by the polarity, as `PARAMETER_VALIDATION.md` and `odometry_params.yaml` say:
  "+1 = normal, -1 = inverted". Odometry uses the same rule.
- After the limits of the test (1 m/s and 1.5 rad/s, wheels 0.6 m apart) both wheels should go
  forwards, at 0.55 and 1.45 m/s. The message of the test, "left wheel should run backwards with
  positive angular velocity", is true on the spot, not at this speed.
- Of the four settings, only left -1 and right +1 gives the signs that the test expects.
- The configuration in the repository has +1 and +1.
- Test and code came in the same commit, `8ede1dd`, which does not say which one is meant.

**Hypotheses, not confirmed**

- The test has its two polarities or its two expectations the wrong way round.
- Or the motors are mounted so that the test is right and the code and documents are wrong.

**Why it matters.** The encoder value is corrected with the same setting as the command. With a wrong
setting the robot would turn when told to go straight, while odometry reports a straight line, so the
plausibility check of the supervisor would see nothing wrong. `test_wheel_polarity.cpp` shows that
odometry agrees with the command for all four settings.

**To settle it:** the motor wiring or the drive configuration, and then a test by qualified people
with the wheels off the floor, comparing the direction that is seen with the one that is asked for.
Until then no value here should be called right.

## Audit record of a refused PIN

`MaintenanceModeSafetyTest.InvalidPinDeniesMaintenanceAccess`

**Facts**

- Access is refused, and the attempt is written to the audit file with the user name and
  "(FAILED AUTH)". The two checks for that pass.
- The reason that the person gave is not written. `enterMaintenanceMode()` puts the fixed text
  "Authentication failed - invalid PIN" in its place (`maintenance_mode_manager.cpp`, line 54). For
  an accepted PIN it does keep the reason.
- No node calls `enterMaintenanceMode()`. At this commit nobody can enter maintenance mode at all, so
  the failure has no effect yet. It would have one as soon as a service is added for it.

**Seen on the way, in the same file**

- When the audit file cannot be opened, the attempt is only reported in the log and is lost. The path
  is inside the installed package, which an ordinary user can often not write to.
- User name and reason go into the YAML file as they are. A quote or a line break in them changes
  the structure of the record.
- The second default PIN is commented as `SHA256("5678")`. It is not: that starts with `f8638b97`.

**Possible correction, for a decision:** keep the fixed text and add the reason that was given. It
changes no access decision, but it changes a safety file, so a qualified person has to agree.
