"""Who may do what in the safety chain: the one table that the keys, the audit and the tests use.

Whatever is not here is refused. agv-platform itself accepts commands and releases from any node.
"""
import dataclasses


@dataclasses.dataclass(frozen=True)
class Process:
    """A process with a key of its own. `node` is the name it has in the ROS graph."""

    node: str
    publishes: tuple = ()
    calls: tuple = ()
    serves: tuple = ()
    reads: tuple = ('*',)


PROCESSES = {
    # agv-platform. It publishes diagnostics with these names
    'driver': Process('somanet_driver', ('odom', 'tf', 'safety/fault_events')),
    'supervisor': Process('safety_supervisor', ('wheel_cmd_safe', 'safety_stop', 'diagnostics')),
    'arbitrator': Process('command_arbitrator', ('cmd_vel', 'active_command_source', 'diagnostics')),
    # The person at the robot: the button, the joystick, and the only release of a stop
    'operator': Process('operator', ('deadman_status', 'safety/fault_events', 'cmd_vel_manual'),
                        serves=('operator/reset',)),
    'operator_panel': Process('operator_panel', calls=('operator/reset',)),
    # The one autonomous source. The last filter before the arbitrator holds this key
    'navigation': Process('navigation', ('cmd_vel_auto',)),
    'monitor': Process('graph_audit'),
    # Asks for missions, which the robot may refuse. Those services come with a later phase
    'ultrabotos': Process('ultrabotos', calls=('request_mission', 'control_mission'),
                          reads=('mission_status', 'safety_stop', 'odom', 'diagnostics')),
}

# These move the robot, hold it or release it. Topics that no process publishes are closed to all.
PROTECTED = ('wheel_cmd_safe', 'cmd_vel', 'cmd_vel_auto', 'cmd_vel_manual', 'cmd_vel_semi_auto',
             'cmd_vel_emergency', 'cmd_vel_test', 'safety/fault_events', 'safety_stop',
             'deadman_status', 'odom')


def publishers(topic):
    return {process.node for process in PROCESSES.values() if topic in process.publishes}


def violations(found):
    """Return (topic, node) of every publisher that is not allowed; `found`: topic -> node names."""
    return sorted((topic, node) for topic in PROTECTED
                  for node in set(found.get(topic, ())) - publishers(topic))
