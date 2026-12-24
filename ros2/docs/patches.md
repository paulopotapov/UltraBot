# The patches and what they change

agv-platform at commit `da4ff18` does not compile on ROS 2 Humble or Jazzy. There is therefore no
working original to compare the behaviour with. The evidence below compares the source, the parts
that do compile, and what the code asks of ROS 2. It is **not** an approval for hardware: a
qualified person still has to read 0002 and 0003 line by line.

| Patch | Files | Why it is needed |
| --- | --- | --- |
| 0001 | `CMakeLists.txt`, `package.xml` | Dependencies were used and not declared; C++17 is needed; SOEM was looked up in the wrong folder |
| 0002 | `main()` of the supervisor, the arbitrator and the driver | A lifecycle state was compared with a callback result |
| 0003 | `certified_params_validator.hpp` | The supervisor reads a field that did not exist |
| 0004 | `object_segmentation_node.cpp` | Renamed headers, a function that does not exist with those arguments, mixed types |
| 0005 | `CMakeLists.txt` and two test files | Tests that never compiled. No expectation changes |

0004 is outside of the safety chain, but does more than rename: it subscribes through another
function of image_transport, with the queue length of the sensor profile (5) and not 1. The original
call would also have thrown an exception when the node started.

## 0002

`configure()`, `activate()`, `deactivate()` and `cleanup()` return the state that the node reached.
The original compares that with `CallbackReturn::SUCCESS`, a different type. The patch compares it
with the state that a successful transition leads to.

| Claim | Test |
| --- | --- |
| Twelve conditions change, four in each `main()`, and only on the right of the call. Not one line of the safety logic does | `test_0002_changes_four_conditions_in_main_and_nothing_else` |
| Without the patch, exactly those lines do not compile | `test_without_0002_exactly_its_lines_do_not_compile` |
| For 32 combinations of transition, result and error recovery, both questions have the same answer, except for the case below | `StateReachedAnswersTheSameQuestionExceptOnce` |
| The supervisor starts with a valid certificate, refuses the expired one with status 1, and waits without autostart. The arbitrator starts. The driver ends with status 1 without its network interface | `test_executables.py` |

**The exception.** When `cleanup()` ends in an error and `on_error()` recovers from it, the node ends
in the same state as after a good cleanup, so the patched check does not see the error. This is
while the process ends, after deactivation. The arbitrator would leave out one log line, and the
driver would return 0 and not 1. The supervisor does not define `on_error()`, so it is not affected.
In the code as it is, `on_cleanup()` of the three nodes always returns `SUCCESS`; only an exception
could lead there. The alternative is to ask for the callback result with the other overload,
`cleanup(result)`. It needs more changed lines, and is for the reviewer to choose.

## 0003

Adds `std::string hash_algorithm{"SHA-256"}` to `CertificationInfo`. That is the algorithm that
`computeSHA256()` uses.

| Claim | Test |
| --- | --- |
| One line is added. The field is read in one place, for the text of `/diagnostics` | `test_0003_adds_one_member_that_is_only_shown` |
| Without it, exactly that one line of the supervisor does not compile | `test_without_0003_exactly_one_line_does_not_compile` |
| The certificate check compiles in the original too. Both give the same decision, limits and output for 11 files, valid, expired, changed and incomplete | `test_both_copies_decide_the_same` |

## What this does not show

- That the original does what its authors wanted. It never ran in this form.
- Anything about timing, motors, EtherCAT or a robot.
