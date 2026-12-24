"""Makes a map of part of the clinic while driving by itself, saves it and compares it with the truth."""
import os
import subprocess
import tempfile
import unittest

import rclpy
from ultrabot_navigation import map_quality
from ultrabot_navigation.testing import NavigationProbe, description
from ultrabot_simulation import layout as layouts


def generate_test_description():
    return description('ultrabot_navigation', 'simulated_navigation.launch.py', localization='slam')


class TestMapping(unittest.TestCase):
    def test_map(self):
        rclpy.init()
        probe = NavigationProbe()
        probe.wait_until_ready()
        for place in ((2.2, 3.2, -1.57), (2.2, 1.2, 1.57), (2.2, 3.2, 0.0), (4.0, 3.2, 1.57),
                      (4.0, 5.2, 0.0)):
            self.assertEqual(probe.go(*place), 'succeeded', place)
            error, turn = probe.position_error()
            print(f'at {place}: off by {error:.3f} m and {turn:.3f} rad')
            self.assertLess(error, 0.15)
            self.assertLess(turn, 0.1)
        self.assertFalse(probe.stopped)

        path = os.path.join(tempfile.mkdtemp(), 'map')
        subprocess.run(['ros2', 'run', 'nav2_map_server', 'map_saver_cli', '-f', path, '--ros-args',
                        '-p', 'save_map_timeout:=20.0'], check=True, timeout=60)
        points = map_quality.occupied_points(path + '.yaml')
        segments = layouts.segments(probe.layout)
        true = map_quality.true_share(points, segments, probe.start)
        seen = map_quality.seen_share(points, segments, probe.start)
        print(f'{len(points)} occupied cells, {true:.3f} on a real wall, {seen:.3f} of the walls seen')
        self.assertGreater(true, 0.95)
        self.assertGreater(seen, 0.6)
        rclpy.shutdown()
