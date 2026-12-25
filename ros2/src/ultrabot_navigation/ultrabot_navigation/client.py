"""Asks Nav2 to drive to one place at a time.

    ros2 run ultrabot_navigation go X Y [YAW]

Metres and radians on the map, which begins where the robot stood when the map was made. Ctrl-C gives
the goal up. Status 0 when the robot arrived.
"""
import argparse
import math
import sys

import rclpy
from action_msgs.msg import GoalStatus
from geometry_msgs.msg import PoseStamped
from nav2_msgs.action import NavigateToPose
from rclpy.action import ActionClient
from rclpy.signals import SignalHandlerOptions
from rclpy.utilities import remove_ros_args


class Navigator:
    """`result` is None while moving, then 'succeeded', 'canceled', 'aborted' or 'rejected'."""

    def __init__(self, node):
        self._client = ActionClient(node, NavigateToPose, 'navigate_to_pose')
        self._handle = None
        self._goal = 0
        self._cancel = False
        self.result = 'idle'
        self.recoveries = 0

    def available(self):
        return self._client.server_is_ready()

    def go(self, x, y, yaw=0.0):
        self._goal += 1
        self._handle, self._cancel, self.result, self.recoveries = None, False, None, 0
        pose = PoseStamped()
        pose.header.frame_id = 'map'
        pose.pose.position.x, pose.pose.position.y = float(x), float(y)
        pose.pose.orientation.z, pose.pose.orientation.w = math.sin(yaw / 2), math.cos(yaw / 2)
        number = self._goal
        self._client.send_goal_async(
            NavigateToPose.Goal(pose=pose), feedback_callback=lambda m: self._on_feedback(number, m.feedback)
        ).add_done_callback(lambda future: self._on_answer(number, future.result()))

    def cancel(self):
        self._cancel = True
        if self._handle:
            self._handle.cancel_goal_async()

    def _on_feedback(self, number, feedback):
        if number == self._goal:
            self.recoveries = feedback.number_of_recoveries

    def _on_answer(self, number, handle):
        if number != self._goal:
            if handle.accepted:
                handle.cancel_goal_async()
            return
        if not handle.accepted:
            self.result = 'rejected'
            return
        self._handle = handle
        handle.get_result_async().add_done_callback(lambda future: self._on_result(number, future.result()))
        if self._cancel:
            handle.cancel_goal_async()

    def _on_result(self, number, result):
        if number == self._goal:
            self.result = {
                GoalStatus.STATUS_SUCCEEDED: 'succeeded', GoalStatus.STATUS_CANCELED: 'canceled',
            }.get(result.status, 'aborted')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('x', type=float)
    parser.add_argument('y', type=float)
    parser.add_argument('yaw', type=float, nargs='?', default=0.0)
    args = parser.parse_args(remove_ros_args(sys.argv)[1:])
    # Ctrl-C must still reach Nav2 as a cancel
    rclpy.init(signal_handler_options=SignalHandlerOptions.NO)
    node = rclpy.create_node('simulation_panel')
    navigator = Navigator(node)
    try:
        for _ in range(100):
            if navigator.available():
                break
            rclpy.spin_once(node, timeout_sec=0.1)
        else:
            sys.exit('Nav2 does not answer')
        navigator.go(args.x, args.y, args.yaw)
        while navigator.result is None:
            rclpy.spin_once(node, timeout_sec=0.1)
    except KeyboardInterrupt:
        navigator.cancel()
        for _ in range(50):
            if navigator.result:
                break
            rclpy.spin_once(node, timeout_sec=0.1)
        else:
            sys.exit('Nav2 did not confirm that it gave up. The button stops the robot')
    print(navigator.result)
    sys.exit(navigator.result != 'succeeded')
