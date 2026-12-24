"""Stands in for the person who holds the button and releases a stop. Only for simulation.

It never releases a stop by itself: somebody has to call operator/reset.
"""
import rclpy
from geometry_msgs.msg import Twist
from rclpy.executors import ExternalShutdownException
from rclpy.node import Node
from std_msgs.msg import Bool, String
from std_srvs.srv import SetBool, Trigger


class VirtualOperator(Node):
    def __init__(self):
        super().__init__('operator')
        self._held = True
        self._command = None
        self._button = self.create_publisher(Bool, 'deadman_status', 10)
        self._events = self.create_publisher(String, 'safety/fault_events', 10)
        self.create_subscription(Twist, 'cmd_vel', self._on_command, 10)
        self.create_service(SetBool, '~/hold_button', self._on_hold)
        self.create_service(Trigger, '~/reset', self._on_reset)
        self.create_timer(0.02, self._publish)

    def _publish(self):
        self._button.publish(Bool(data=self._held))

    def _on_command(self, message):
        self._command = message

    def _on_hold(self, request, response):
        self._held = request.data
        self._publish()
        response.success = True
        return response

    def _on_reset(self, _, response):
        if not self._held:
            response.message = 'the button is not held'
        elif self._command is None:
            response.message = 'there are no commands yet'
        elif self._command.linear.x or self._command.angular.z:
            response.message = 'something still asks for a movement'
        else:
            self._events.publish(String(data='CLEAR'))
            response.success = True
        return response


def main():
    rclpy.init()
    try:
        rclpy.spin(VirtualOperator())
    except (KeyboardInterrupt, ExternalShutdownException):
        pass
