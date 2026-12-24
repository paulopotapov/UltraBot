"""Stands in for the person who holds the deadman button and releases a safety stop.

agv-platform needs the deadman held in every mode, autonomous included. In simulation this node
holds it. It never releases a stop by itself: somebody has to call ~/reset.
"""
import rclpy
from geometry_msgs.msg import Twist
from rclpy.node import Node
from std_msgs.msg import Bool, String
from std_srvs.srv import SetBool, Trigger


class VirtualOperator(Node):
    def __init__(self):
        super().__init__('virtual_operator')
        self._held = self.declare_parameter('hold_at_start', True).value
        self._last_command = None
        self._deadman = self.create_publisher(Bool, 'deadman_status', 10)
        self._events = self.create_publisher(String, 'safety/fault_events', 10)
        self.create_subscription(Twist, 'cmd_vel', self._on_command, 10)
        self.create_service(SetBool, '~/hold_deadman', self._on_hold)
        self.create_service(Trigger, '~/reset', self._on_reset)
        self.create_timer(0.02, self._publish)

    def _publish(self):
        self._deadman.publish(Bool(data=self._held))

    def _on_command(self, message):
        self._last_command = message

    def _on_hold(self, request, response):
        self._held = request.data
        self._publish()
        response.success = True
        return response

    def _on_reset(self, _, response):
        command = self._last_command
        if not self._held:
            response.message = 'the deadman is not held'
        elif command is None:
            response.message = 'no command stream'
        elif command.linear.x or command.angular.z:
            response.message = 'something still commands a movement'
        else:
            self._events.publish(String(data='CLEAR'))
            response.success = True
        return response


def main():
    rclpy.init()
    try:
        rclpy.spin(VirtualOperator())
    except (KeyboardInterrupt, rclpy.executors.ExternalShutdownException):
        pass
