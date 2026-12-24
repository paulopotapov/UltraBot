"""The safety chain with SROS2: the weaknesses of test_safety_chain.py are closed from the outside.

Uses Cyclone DDS, because not every build of Fast DDS comes with its security plugins.
"""
import os
import subprocess
import sys
import tempfile
import textwrap
import unittest

import launch
import launch_testing.actions
from ament_index_python.packages import get_package_share_directory
from launch.launch_description_sources import PythonLaunchDescriptionSource
from ultrabot_safety.access import make_keystore

os.environ['RMW_IMPLEMENTATION'] = 'rmw_cyclonedds_cpp'
KEYSTORE = os.path.join(tempfile.mkdtemp(), 'keystore')


def generate_test_description():
    make_keystore(KEYSTORE)
    stack = os.path.join(get_package_share_directory('ultrabot_bringup'), 'launch', 'stack.launch.py')
    return launch.LaunchDescription([
        launch.actions.IncludeLaunchDescription(
            PythonLaunchDescriptionSource(stack), launch_arguments={'keystore': KEYSTORE}.items()),
        launch_testing.actions.ReadyToTest(),
    ])


def run(enclave, code):
    """Run `code` in its own process, with the key of `enclave` or with none."""
    env = dict(os.environ)
    arguments = []
    if enclave:
        env.update(ROS_SECURITY_KEYSTORE=KEYSTORE, ROS_SECURITY_ENABLE='true',
                   ROS_SECURITY_STRATEGY='Enforce')
        arguments = ['--ros-args', '--enclave', f'/ultrabot/{enclave}']
    start = f"""
        import time, rclpy
        from geometry_msgs.msg import Twist
        from std_msgs.msg import Bool, String
        from std_srvs.srv import SetBool, Trigger
        from nav_msgs.msg import Odometry
        rclpy.init(args={arguments!r})
        node = rclpy.create_node({(enclave or 'stranger')!r})
        def spin(seconds, until=lambda: False):
            end = time.monotonic() + seconds
            while time.monotonic() < end and not until():
                rclpy.spin_once(node, timeout_sec=0.05)
            return until()
    """
    program = textwrap.dedent(start) + textwrap.dedent(code)
    result = subprocess.run([sys.executable, '-c', program], env=env, text=True, timeout=60,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(f'--- {enclave}: {result.stdout[-1500:]}')
    return result.stdout


SEE = textwrap.dedent("""
    seen = {}
    node.create_subscription(Bool, 'safety_stop', lambda m: seen.update(stop=m.data), 10)
    node.create_subscription(Odometry, 'odometry', lambda m: seen.update(v=m.twist.twist.linear.x), 10)
    spin(3)
""")


class TestAccessControl(unittest.TestCase):
    def test_1_the_chain_works_with_keys(self):
        output = run('operator_panel', """
            from rclpy.qos import QoSProfile, DurabilityPolicy
            seen = {}
            node.create_subscription(Bool, 'stack_ready', lambda m: seen.update(ready=m.data),
                                     QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL))
            print('READY' if spin(45, lambda: seen.get('ready')) else 'NOT READY')
        """)
        self.assertIn('\nREADY', '\n' + output)

    def test_2_nobody_else_can_command_the_wheels(self):
        for enclave in ('ultrabotos', 'monitor', None):
            for topic in ('wheel_cmd_safe', 'cmd_vel', 'cmd_vel_auto'):
                run(enclave, f"""
                    publisher = node.create_publisher(Twist, '{topic}', 10)
                    command = Twist()
                    command.linear.x = 0.1
                    for _ in range(60):
                        publisher.publish(command)
                        spin(0.03)
                """)
        output = run('monitor', SEE + "print('SPEED', abs(seen['v']) < 0.001)")
        self.assertIn('SPEED True', output)

    def test_3_only_the_operator_can_release_a_stop(self):
        output = run('operator_panel', """
            client = node.create_client(SetBool, 'virtual_operator/hold_deadman')
            assert client.wait_for_service(10)
            for held in (False, True):
                future = client.call_async(SetBool.Request(data=held))
                rclpy.spin_until_future_complete(node, future, timeout_sec=5)
                print('ANSWER', future.result().success)
                spin(0.5)
        """)
        self.assertEqual(output.count('ANSWER True'), 2)
        for enclave in ('ultrabotos', None):
            run(enclave, """
                publisher = node.create_publisher(String, 'safety/fault_events', 10)
                for _ in range(40):
                    publisher.publish(String(data='CLEAR'))
                    spin(0.05)
            """)
        reset = """
            client = node.create_client(Trigger, 'virtual_operator/reset')
            if client.wait_for_service(3):
                future = client.call_async(Trigger.Request())
                rclpy.spin_until_future_complete(node, future, timeout_sec=3)
                print('RESET', future.result() and future.result().success)
        """
        run('ultrabotos', reset)
        still = SEE + "print('STOP', seen.get('stop'))"
        self.assertIn('STOP True', run('monitor', still))
        self.assertIn('RESET True', run('operator_panel', reset))
        self.assertNotIn('STOP True', run('monitor', still))

    def test_4_ultrabotos_cannot_reach_the_safety_nodes(self):
        output = run('ultrabotos', """
            from lifecycle_msgs.srv import ChangeState
            client = node.create_client(ChangeState, 'safety_supervisor/change_state')
            if client.wait_for_service(3):
                request = ChangeState.Request()
                request.transition.id = 4
                future = client.call_async(request)
                rclpy.spin_until_future_complete(node, future, timeout_sec=3)
                print('CHANGED', future.result() and future.result().success)
        """)
        self.assertNotIn('CHANGED True', output)
