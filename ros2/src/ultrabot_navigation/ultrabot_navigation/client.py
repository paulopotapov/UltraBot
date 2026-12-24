"""Asks Nav2 for one goal at a time."""
import math

from action_msgs.msg import GoalStatus
from geometry_msgs.msg import PoseStamped
from nav2_msgs.action import NavigateToPose
from rclpy.action import ActionClient


def pose_stamped(x, y, yaw, frame='map'):
    pose = PoseStamped()
    pose.header.frame_id = frame
    pose.pose.position.x, pose.pose.position.y = float(x), float(y)
    pose.pose.orientation.z, pose.pose.orientation.w = math.sin(yaw / 2), math.cos(yaw / 2)
    return pose


class Navigator:
    """`result` is None while moving, then 'succeeded', 'canceled', 'aborted' or 'rejected'."""

    def __init__(self, node):
        self._client = ActionClient(node, NavigateToPose, 'navigate_to_pose')
        self._goal = 0
        self._handle = None
        self._cancel = False
        self.result = 'idle'

    def available(self):
        return self._client.server_is_ready()

    def go(self, x, y, yaw):
        self._goal += 1
        self._handle, self._cancel, self.result = None, False, None
        goal = NavigateToPose.Goal(pose=pose_stamped(x, y, yaw))
        number = self._goal
        self._client.send_goal_async(goal).add_done_callback(lambda f: self._on_answer(number, f))

    def cancel(self):
        self._cancel = True
        if self._handle is not None:
            self._handle.cancel_goal_async()

    def _on_answer(self, number, future):
        handle = future.result()
        if number != self._goal:
            if handle.accepted:
                handle.cancel_goal_async()
            return
        if not handle.accepted:
            self.result = 'rejected'
            return
        self._handle = handle
        handle.get_result_async().add_done_callback(lambda f: self._on_result(number, f))
        if self._cancel:
            handle.cancel_goal_async()

    def _on_result(self, number, future):
        if number == self._goal:
            self.result = {
                GoalStatus.STATUS_SUCCEEDED: 'succeeded', GoalStatus.STATUS_CANCELED: 'canceled',
            }.get(future.result().status, 'aborted')
