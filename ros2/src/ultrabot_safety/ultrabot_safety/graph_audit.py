"""Lists nodes that publish where rights.py does not let them. Exit code 1 if there is any.

It sees, it does not prevent, and node names can be faked: the keys prevent.
"""
import sys
import time

import rclpy

from ultrabot_safety.rights import PROTECTED, violations


def main():
    rclpy.init()
    node = rclpy.create_node('graph_audit')
    end = time.monotonic() + node.declare_parameter('discovery_time', 3.0).value
    while time.monotonic() < end:
        rclpy.spin_once(node, timeout_sec=0.1)
    found = violations({topic: [info.node_name for info in node.get_publishers_info_by_topic(topic)]
                        for topic in PROTECTED})
    for topic, name in found:
        print(f'UNEXPECTED {topic}: {name}')
    print(f'{len(found)} unexpected publishers on {len(PROTECTED)} protected topics')
    rclpy.try_shutdown()
    sys.exit(1 if found else 0)
