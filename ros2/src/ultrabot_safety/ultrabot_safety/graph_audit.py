"""Lists nodes that publish where they should not. Exit code 1 if there is any.

Without SROS2 this only sees an intruder, it does not stop one, and node names can be faked.
"""
import sys
import time

import rclpy

from ultrabot_safety.topics import PUBLISHERS, violations


def read_graph(node):
    return {topic: [info.node_name for info in node.get_publishers_info_by_topic(topic)]
            for topic in PUBLISHERS}


def main():
    rclpy.init()
    node = rclpy.create_node('graph_audit')
    end = time.monotonic() + node.declare_parameter('discovery_time', 3.0).value
    while time.monotonic() < end:
        rclpy.spin_once(node, timeout_sec=0.1)
    found = violations(read_graph(node))
    for topic, name in found:
        print(f'UNEXPECTED {topic}: {name}')
    print(f'{len(found)} unexpected publishers on {len(PUBLISHERS)} protected topics')
    rclpy.try_shutdown()
    sys.exit(1 if found else 0)
