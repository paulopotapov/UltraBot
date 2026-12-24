"""Stands in for the person who holds the button and releases a stop. Only for the tests."""
import rclpy
from geometry_msgs.msg import Twist
from std_msgs.msg import Bool, String
from std_srvs.srv import Trigger

rclpy.init()
node = rclpy.create_node('operator')
state = {'command': None}
button = node.create_publisher(Bool, 'deadman_status', 10)
events = node.create_publisher(String, 'safety/fault_events', 10)
node.create_subscription(Twist, 'cmd_vel', lambda message: state.update(command=message), 10)


def reset(_, response):
    command = state['command']
    if command is None or command.linear.x or command.angular.z:
        response.message = 'no commands, or something still asks for a movement'
    else:
        events.publish(String(data='CLEAR'))
        response.success = True
    return response


node.create_service(Trigger, '~/reset', reset)
node.create_timer(0.02, lambda: button.publish(Bool(data=True)))
rclpy.spin(node)
