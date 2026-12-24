"""Navigation must stop when the lidar goes silent. In the light simulation, which can do that."""
import math
import unittest

import rclpy
from ultrabot_interfaces.srv import InjectFault
from ultrabot_navigation.testing import NavigationProbe, description


def generate_test_description():
    return description('ultrabot_navigation', 'simulated_navigation.launch.py', simulator='virtual')


class TestSensorLoss(unittest.TestCase):
    def test_lidar_loss(self):
        rclpy.init()
        probe = NavigationProbe()
        probe.wait_until_ready()

        def lidar(fault):
            answer = probe.call(
                InjectFault, 'sim/inject_fault', InjectFault.Request(device='lidar', fault=fault))
            self.assertTrue(answer.success)

        probe.navigator.go(6.2 - probe.start[0], 3.2 - probe.start[1], 0.0)
        self.assertTrue(probe.spin(30, lambda: probe.speed > 0.1))
        lidar('unavailable')
        self.assertTrue(probe.spin(3, lambda: abs(probe.speed) < 0.005), 'still moving without a lidar')
        before = probe.true_position()
        probe.spin(3)
        after = probe.true_position()
        self.assertLess(math.hypot(after[0] - before[0], after[1] - before[1]), 0.01)
        lidar('none')
        probe.spin(2)
        self.assertEqual(probe.go(6.2, 3.2), 'succeeded')
        rclpy.shutdown()
