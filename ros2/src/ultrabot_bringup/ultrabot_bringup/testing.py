"""Helpers shared by the system tests of this workspace."""
import math
import time

import rclpy
from geometry_msgs.msg import Twist
from nav_msgs.msg import Odometry
from rclpy.node import Node
from rclpy.qos import DurabilityPolicy, QoSProfile
from std_msgs.msg import Bool, String
from std_srvs.srv import SetBool, Trigger


class Probe(Node):
    """Watches the stack and can ask it for a movement on the arbitrator's autonomous input."""

    def __init__(self, name='probe'):
        super().__init__(name)
        self.ready = self.stopped = False
        self.odom = self.driver_odom = self.truth = self.safe_command = None
        self.create_subscription(
            Bool, 'stack_ready', lambda m: setattr(self, 'ready', m.data),
            QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL))
        self.create_subscription(Bool, 'safety_stop', lambda m: setattr(self, 'stopped', m.data), 10)
        self.create_subscription(Odometry, 'odometry', lambda m: setattr(self, 'odom', m), 10)
        self.create_subscription(Odometry, 'odom', lambda m: setattr(self, 'driver_odom', m), 10)
        self.create_subscription(
            Odometry, 'sim/ground_truth', lambda m: setattr(self, 'truth', m), 10)
        self.create_subscription(
            Twist, 'wheel_cmd_safe', lambda m: setattr(self, 'safe_command', m), 10)
        self.auto = self.create_publisher(Twist, 'cmd_vel_auto', 10)
        self.events = self.create_publisher(String, 'safety/fault_events', 10)

    def spin(self, seconds, until=lambda: False):
        end = time.monotonic() + seconds
        while time.monotonic() < end and not until():
            rclpy.spin_once(self, timeout_sec=0.05)
        return bool(until())

    def drive(self, linear, angular, seconds, until=lambda: False):
        command = Twist()
        command.linear.x, command.angular.z = float(linear), float(angular)
        end = time.monotonic() + seconds
        while time.monotonic() < end and not until():
            self.auto.publish(command)
            self.spin(0.05)
        return bool(until())

    def call(self, kind, name, request, timeout=10.0):
        client = self.create_client(kind, name)
        if not client.wait_for_service(timeout):
            raise RuntimeError(f'{name} is not there')
        future = client.call_async(request)
        rclpy.spin_until_future_complete(self, future, timeout_sec=timeout)
        self.destroy_client(client)
        return future.result()

    def reset(self):
        return self.call(Trigger, 'virtual_operator/reset', Trigger.Request())

    def hold_deadman(self, held):
        return self.call(SetBool, 'virtual_operator/hold_deadman', SetBool.Request(data=held))

    @property
    def speed(self):
        return self.truth.twist.twist.linear.x


def position(odometry):
    pose = odometry.pose.pose
    yaw = 2.0 * math.atan2(pose.orientation.z, pose.orientation.w)
    return pose.position.x, pose.position.y, yaw
