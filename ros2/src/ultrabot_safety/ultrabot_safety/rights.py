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
    simulation: bool = False  # only gets a key when a keystore for simulation is asked for


DRIVER_TOPICS = ('odom', 'tf', 'safety/fault_events')
OPERATOR_TOPICS = ('deadman_status', 'safety/fault_events', 'cmd_vel_manual')

LOCALIZATION = ('map_server', 'amcl', 'slam_toolbox')

PROCESSES = {
    # agv-platform. It publishes diagnostics with these names
    'driver': Process('somanet_driver', DRIVER_TOPICS),
    'supervisor': Process('safety_supervisor', ('wheel_cmd_safe', 'safety_stop', 'diagnostics')),
    'arbitrator': Process('command_arbitrator', ('cmd_vel', 'active_command_source', 'diagnostics')),
    # The person at the robot: the button, the joystick, and the only release of a stop
    'operator': Process('operator', OPERATOR_TOPICS, serves=('operator/reset',)),
    'operator_panel': Process('operator_panel', calls=('operator/reset',)),
    # The one autonomous source. The last filter before the arbitrator holds this key
    'navigation': Process('navigation', ('cmd_vel_auto',)),
    'monitor': Process('graph_audit'),
    # Asks for missions, which the robot may refuse. Those services come with a later phase
    'ultrabotos': Process('ultrabotos', calls=('request_mission', 'control_mission'),
                          reads=('mission_status', 'safety_stop', 'odom', 'diagnostics')),
    # Without hardware. On a robot these rights must not exist: they include breaking the devices
    # and pressing the button from a distance
    'virtual_robot': Process(
        'somanet_driver', (*DRIVER_TOPICS, 'joint_states', 'scan', 'imu', 'sim/ground_truth',
                           'gazebo/left_wheel_velocity', 'gazebo/right_wheel_velocity'),
        serves=('sensors/*', 'simulation/*', 'sim/inject_fault'), simulation=True),
    'gazebo_bridge': Process(
        'gazebo_bridge', ('gazebo/joint_states', 'gazebo/scan', 'gazebo/imu', 'gazebo/odometry'),
        simulation=True),
    # Where each part of the robot is. Its numbers are assumptions, so it is not for a robot yet
    'description': Process(
        'robot_state_publisher', ('robot_description', 'tf', 'tf_static'), simulation=True),
    # Where the robot is. It needs a scanner, and nobody knows whether the robot has one
    'odometry': Process('wheel_odometry', ('odometry', 'tf'), simulation=True),
    'slam': Process('slam_toolbox', ('tf', 'map', 'map_metadata', 'pose', 'slam_toolbox/*'), simulation=True),
    'map_server': Process('map_server', ('map', 'bond'), simulation=True),
    'amcl': Process('amcl', ('tf', 'amcl_pose', 'particle_cloud', 'bond'), simulation=True,
                    serves=('reinitialize_global_localization', 'request_nomotion_update', 'set_initial_pose')),
    'localization_manager': Process(
        'localization_manager', ('diagnostics',), calls=tuple(f'{node}/{service}' for node in LOCALIZATION
                                                              for service in ('change_state', 'get_state')),
        simulation=True),
    'map_saver': Process('map_saver', simulation=True),
    'virtual_operator': Process(
        'operator', OPERATOR_TOPICS, serves=('operator/reset', 'operator/hold_button'), simulation=True),
    'simulation_panel': Process(
        'simulation_panel', calls=('operator/reset', 'operator/hold_button', 'sim/inject_fault'),
        simulation=True),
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
