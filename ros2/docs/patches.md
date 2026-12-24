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
| 0006 | `CMakeLists.txt` | Exports the driver node as a library, so that it can run on a drive without hardware ([hardware.md](hardware.md)). No source file changes |

0004 is outside of the safety chain, but does more than rename: it subscribes through another
function of image_transport, with the queue length of the sensor profile (5) and not 1. The original
call would also have thrown an exception when the node started.

## 0002

`configure()`, `activate()`, `deactivate()` and `cleanup()` return the state that the node reached.
The original compares that with `CallbackReturn::SUCCESS`, a different type. The patch uses the
other overload, `cleanup(result)`, and asks for both: the result of the callback, which is what the
original names, and the state that a successful transition leads to. The result starts as `ERROR`,
because ROS 2 leaves it alone when it refuses the transition before it calls the node.

An earlier version asked only for the state. It is kept in
`src/agv_platform_checks/comparison/0002-states-only.patch`, and the tests build and run both.

| What happens | Earlier version | This version |
| --- | --- | --- |
| No failure | Reports nothing | Reports nothing |
| `configure()`, `activate()` or `deactivate()` fails, in any way | Reported | Reported |
| `cleanup()` returns `FAILURE` | Reported | Reported |
| `cleanup()` returns `ERROR` or throws, and `on_error()` recovers | **Not reported.** The driver ends with status 0 | Reported. The driver ends with status 1 |
| ROS 2 refuses the transition before it calls the node | Reported | Reported |

| Claim | Test |
| --- | --- |
| Twelve checks change, four in each `main()`. The rest of each file is the same text | `test_0002_changes_four_checks_in_main_and_nothing_else` |
| Without the patch, exactly those checks do not compile | `test_without_0002_exactly_its_lines_do_not_compile` |
| For 40 combinations of transition, outcome and recovery, the state alone misses two and both together miss none | `ResultAndStateSeeEveryFailure` |
| The table above, for each of the three programs: their own `main()` and callbacks, built with both versions, with a failure put in | `test_0002_versions.py`, copies made by `inject.py` |
| When the context ends during a callback that returns `SUCCESS`, Jazzy stays in the old state. Only the state shows that | `TheContextEndsDuringTheCallback` |
| The programs start, refuse and end as before | `test_executables.py` |

All three programs are affected by the case in bold. The supervisor has no `on_error()` of its own,
and the one of ROS 2 returns `SUCCESS` (`WithoutOnErrorANodeRecovers`). In the code as it is,
`on_cleanup()` always returns `SUCCESS`, so only an exception leads there. For the supervisor and
the arbitrator the difference is one line in the log.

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
