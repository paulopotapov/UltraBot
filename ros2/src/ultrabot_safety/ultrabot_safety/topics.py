"""Who may publish on each topic that moves the robot or releases a stop."""

PUBLISHERS = {
    'cmd_vel': {'command_arbitrator'},
    'wheel_cmd_safe': {'safety_supervisor'},
    'safety_stop': {'safety_supervisor'},
    'safety/fault_events': {'somanet_driver', 'virtual_operator'},
    'deadman_status': {'virtual_operator', 'teleop_joy'},
    'odom': {'somanet_driver'},
    'cmd_vel_auto': {'collision_monitor'},
    'cmd_vel_manual': {'teleop_joy'},
    'cmd_vel_semi_auto': set(),
    'cmd_vel_emergency': set(),
    'cmd_vel_test': set(),
}


def violations(publishers):
    """Return (topic, node) of every publisher that is not expected; `publishers`: topic -> names."""
    return sorted(
        (topic, name) for topic, allowed in PUBLISHERS.items()
        for name in set(publishers.get(topic, ())) - allowed)
