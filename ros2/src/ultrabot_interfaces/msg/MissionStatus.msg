string IDLE=IDLE
string RUNNING=RUNNING
string PAUSED=PAUSED                  # on request
string INTERRUPTED=INTERRUPTED        # by a safety stop or a lost position; needs an explicit RESUME
string COMPLETED=COMPLETED
string CANCELLED=CANCELLED
string FAILED=FAILED

builtin_interfaces/Time stamp
string mission_id
string state
string detail
uint32 waypoint                # next one, from 0
uint32 waypoint_count
uint32 skipped
float32 area_covered_ratio     # COVERAGE: share of the reachable area passed over while treating, 0 to 1
bool treatment_simulated       # true while a real robot would be treating; no emitter is connected
