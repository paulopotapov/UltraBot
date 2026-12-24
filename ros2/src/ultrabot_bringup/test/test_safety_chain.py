"""Arbitrator -> supervisor -> driver -> virtual robot, all from agv-platform except the last.

Replaces the lifecycle test that agv-platform has but that never compiled. The tests named
`known_weakness` record how agv-platform behaves today, not how it should: when one fails, the
weakness was fixed and docs/security.md must change with it.
"""
import os
import subprocess
import unittest

import launch
import launch_testing.actions
import rclpy
from ament_index_python.packages import get_package_share_directory
from geometry_msgs.msg import Twist
from launch.launch_description_sources import PythonLaunchDescriptionSource
from std_msgs.msg import String
from ultrabot_bringup.testing import Probe, position
from ultrabot_interfaces.srv import InjectFault


def generate_test_description():
    stack = os.path.join(get_package_share_directory('ultrabot_bringup'), 'launch', 'stack.launch.py')
    return launch.LaunchDescription([
        launch.actions.IncludeLaunchDescription(PythonLaunchDescriptionSource(stack)),
        launch_testing.actions.ReadyToTest(),
    ])


class TestSafetyChain(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        rclpy.init()
        cls.probe = Probe()
        assert cls.probe.spin(60, lambda: cls.probe.ready), 'the stack did not become ready'

    @classmethod
    def tearDownClass(cls):
        rclpy.shutdown()

    def setUp(self):
        self.fault('none')
        self.probe.hold_deadman(True)
        self.probe.spin(2.5)  # the arbitrator lets go of the autonomous input after 2 s
        if self.probe.stopped:
            self.assertTrue(self.probe.reset().success)
            self.assertTrue(self.probe.spin(2, lambda: not self.probe.stopped))

    def fault(self, name):
        answer = self.probe.call(
            InjectFault, 'sim/inject_fault', InjectFault.Request(device='drive', fault=name))
        self.assertTrue(answer.success)

    def assert_stands_still(self):
        self.assertTrue(self.probe.spin(1.0, lambda: abs(self.probe.speed) < 1e-3))
        before = position(self.probe.truth)
        self.probe.drive(0.1, 0.0, 1.0)
        self.assertAlmostEqual(position(self.probe.truth)[0], before[0], delta=0.005)

    def test_moves_and_odometry_agrees_with_the_truth(self):
        start, start_odom = position(self.probe.truth), position(self.probe.odom)
        self.probe.drive(0.12, 0.0, 4.0)
        self.probe.drive(0.0, 0.0, 1.0)
        moved = position(self.probe.truth)[0] - start[0]
        self.assertGreater(moved, 0.3)
        self.assertFalse(self.probe.stopped)
        self.assertAlmostEqual(position(self.probe.odom)[0] - start_odom[0], moved, delta=0.02)

    def test_releasing_the_deadman_stops_until_an_explicit_reset(self):
        self.probe.drive(0.12, 0.0, 1.5)
        self.assertGreater(self.probe.speed, 0.05)
        self.probe.hold_deadman(False)
        self.assertTrue(self.probe.spin(1.0, lambda: self.probe.stopped))
        self.assert_stands_still()
        self.assertFalse(self.probe.reset().success, 'reset without the deadman')
        self.probe.hold_deadman(True)
        self.assert_stands_still()

    def test_operator_cannot_reset_while_something_commands_a_movement(self):
        self.probe.hold_deadman(False)
        self.probe.spin(1.0, lambda: self.probe.stopped)
        self.probe.hold_deadman(True)
        self.probe.drive(0.1, 0.0, 0.5)
        self.assertFalse(self.probe.reset().success)

    def test_lost_drive_stops(self):
        self.probe.drive(0.12, 0.0, 1.5)
        self.fault('lost_connection')
        self.assertTrue(self.probe.spin(1.0, lambda: self.probe.stopped))
        self.assert_stands_still()

    def test_known_weakness_driver_odometry_lags_behind(self):
        """It limits the wheel acceleration it believes to 0.045 m/s2; the robot does ten times that."""
        self.assertTrue(self.probe.drive(
            0.0, 0.0, 6.0, lambda: abs(self.probe.driver_odom.twist.twist.linear.x) < 1e-3))
        self.probe.drive(0.15, 0.0, 1.5)
        self.assertGreater(self.probe.speed, 0.14)
        self.assertLess(self.probe.driver_odom.twist.twist.linear.x, 0.1)

    def test_known_weakness_drive_recovery_releases_the_stop(self):
        """The driver's own RECOVERED message clears the stop: motion resumes with no human."""
        self.probe.drive(0.12, 0.0, 1.0)
        self.fault('lost_connection')
        self.assertTrue(self.probe.drive(0.12, 0.0, 1.0, lambda: self.probe.stopped))
        self.fault('none')
        self.assertTrue(self.probe.drive(0.12, 0.0, 3.0, lambda: self.probe.speed > 0.05))

    def test_known_weakness_any_node_can_release_a_stop(self):
        self.probe.hold_deadman(False)
        self.assertTrue(self.probe.spin(1.0, lambda: self.probe.stopped))
        self.probe.hold_deadman(True)
        self.probe.events.publish(String(data='CLEAR'))
        self.assertTrue(self.probe.spin(1.0, lambda: not self.probe.stopped))

    def test_known_weakness_commands_can_go_around_the_supervisor(self):
        rogue = self.probe.create_publisher(Twist, 'wheel_cmd_safe', 10)
        self.probe.hold_deadman(False)
        self.assertTrue(self.probe.spin(1.0, lambda: self.probe.stopped))
        start = position(self.probe.truth)[0]
        command = Twist()
        command.linear.x = 0.1
        for _ in range(200):
            rogue.publish(command)
            self.probe.spin(0.005)
        self.probe.destroy_publisher(rogue)
        self.assertGreater(position(self.probe.truth)[0] - start, 0.02)

    def test_known_weakness_frozen_encoder_is_not_noticed_at_our_speeds(self):
        """The plausibility limit, 0.2 m/s, is above the 0.178 m/s that the driver can reach."""
        self.fault('frozen_encoder')
        self.probe.drive(0.12, 0.0, 2.0)
        self.assertFalse(self.probe.stopped)
        self.assertGreater(self.probe.speed, 0.05)

    def test_z_known_weakness_robot_goes_on_when_the_deadman_node_dies(self):
        """The supervisor keeps the last deadman message for ever. Last: nothing works after it."""
        self.probe.drive(0.12, 0.0, 1.0)
        subprocess.run(['pkill', '-KILL', '-f', 'lib/ultrabot_bringup/virtual_operator'], check=True)
        self.probe.drive(0.12, 0.0, 3.0)
        self.assertFalse(self.probe.stopped)
        self.assertGreater(self.probe.speed, 0.1)
