"""The same checks in both simulations: sensors, transforms, movement and odometry."""
import math
import os
import unittest

import launch
import launch_testing.actions
import rclpy
from ament_index_python.packages import get_package_share_directory
from launch.launch_description_sources import PythonLaunchDescriptionSource
from launch.substitutions import LaunchConfiguration
from rclpy.qos import qos_profile_sensor_data
from sensor_msgs.msg import Imu, LaserScan
from tf2_ros import Buffer, TransformListener
from ultrabot_bringup.testing import Probe, position
from ultrabot_simulation import layout as layouts


def generate_test_description():
    path = os.path.join(
        get_package_share_directory('ultrabot_simulation'), 'launch', 'simulation.launch.py')
    return launch.LaunchDescription([
        launch.actions.IncludeLaunchDescription(
            PythonLaunchDescriptionSource(path),
            launch_arguments={'simulator': LaunchConfiguration('simulator')}.items()),
        launch_testing.actions.ReadyToTest(),
    ])


def expected_range(lines, x, y, angle):
    """Distance from a point to the first line in a direction."""
    best = math.inf
    dx, dy = math.cos(angle), math.sin(angle)
    for x1, y1, x2, y2 in lines:
        ex, ey = x2 - x1, y2 - y1
        cross = dx * ey - dy * ex
        if abs(cross) < 1e-9:
            continue
        along = ((x1 - x) * ey - (y1 - y) * ex) / cross
        on_line = ((x1 - x) * dy - (y1 - y) * dx) / cross
        if along > 0 and 0 <= on_line <= 1:
            best = min(best, along)
    return best


class TestSimulation(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        rclpy.init()
        cls.probe = Probe()
        cls.scan = cls.imu = None
        cls.probe.create_subscription(
            LaserScan, 'scan', lambda m: setattr(cls, 'scan', m), qos_profile_sensor_data)
        cls.probe.create_subscription(
            Imu, 'imu', lambda m: setattr(cls, 'imu', m), qos_profile_sensor_data)
        cls.buffer = Buffer()
        cls.listener = TransformListener(cls.buffer, cls.probe)
        assert cls.probe.spin(90, lambda: cls.probe.ready), 'the stack did not become ready'
        assert cls.probe.spin(10, lambda: cls.scan and cls.imu and cls.probe.truth), 'no sensors'

    @classmethod
    def tearDownClass(cls):
        rclpy.shutdown()

    def test_1_lidar_sees_the_layout(self):
        layout = layouts.load('clinic')
        x, y, yaw = position(self.probe.truth)
        # Gazebo reports the position from where it started
        if math.hypot(x, y) < 0.5:
            x, y, yaw = x + layout['start'][0], y + layout['start'][1], yaw + layout['start'][2]
        lines = layouts.segments(layout)
        close = 0
        for i, measured in enumerate(self.scan.ranges):
            expected = expected_range(
                lines, x, y, yaw + self.scan.angle_min + i * self.scan.angle_increment)
            close += abs(measured - expected) < 0.15  # the lines have no thickness, the walls do
        self.assertGreater(close, 0.9 * len(self.scan.ranges))

    def test_2_transforms(self):
        for child in ('lidar_link', 'imu_link', 'left_wheel_link', 'right_wheel_link'):
            self.assertTrue(self.probe.spin(5, lambda: self.buffer.can_transform(
                'odom', child, rclpy.time.Time())), child)

    def test_3_drives_a_curve_and_knows_where_it_is(self):
        start, start_odom = position(self.probe.truth), position(self.probe.odom)
        self.probe.drive(0.15, 0.0, 6.0)
        self.probe.drive(0.12, 0.2, 5.0)
        self.assertGreater(self.imu.angular_velocity.z, 0.1)
        self.probe.drive(0.0, 0.0, 1.5)
        self.assertFalse(self.probe.stopped)
        end, end_odom = position(self.probe.truth), position(self.probe.odom)

        def moved(a, b):
            """Movement as seen from the first position."""
            dx, dy = b[0] - a[0], b[1] - a[1]
            return (dx * math.cos(a[2]) + dy * math.sin(a[2]),
                    -dx * math.sin(a[2]) + dy * math.cos(a[2]), b[2] - a[2])

        true, believed = moved(start, end), moved(start_odom, end_odom)
        print('truth', true, 'odometry', believed)
        self.assertGreater(math.hypot(*true[:2]), 1.0)
        self.assertGreater(true[2], 0.7)
        for a, b in zip(true, believed):
            self.assertAlmostEqual(a, b, delta=0.05)
