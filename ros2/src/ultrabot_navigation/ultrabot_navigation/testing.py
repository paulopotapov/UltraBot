"""What the navigation and mission tests share. Positions here are those of the layout."""
import math
import os

import launch
import launch_testing.actions
import rclpy
from ament_index_python.packages import get_package_share_directory
from launch.launch_description_sources import PythonLaunchDescriptionSource
from tf2_ros import Buffer, TransformListener
from ultrabot_bringup.testing import Probe, position
from ultrabot_simulation import layout as layouts

from ultrabot_navigation.client import Navigator


def description(package, name, **arguments):
    path = os.path.join(get_package_share_directory(package), 'launch', name)
    return launch.LaunchDescription([
        launch.actions.IncludeLaunchDescription(
            PythonLaunchDescriptionSource(path), launch_arguments=arguments.items()),
        launch_testing.actions.ReadyToTest(),
    ])


class NavigationProbe(Probe):
    def __init__(self):
        super().__init__('navigation_probe')
        self.layout = layouts.load('clinic')
        self.start = self.layout['start']
        self.navigator = Navigator(self)
        self.buffer = Buffer()
        self.listener = TransformListener(self.buffer, self)

    def wait_until_ready(self):
        assert self.spin(120, lambda: self.ready and self.truth), 'the stack did not become ready'
        assert self.spin(120, lambda: self.navigator.available() and self.believed()), \
            'navigation did not become ready'
        self.spin(5)

    def go(self, x, y, yaw=0.0, timeout=120, attempts=2, until=lambda: False):
        """Return the result of Nav2, or None when `until` came first or time ran out."""
        for _ in range(attempts):
            self.navigator.go(x - self.start[0], y - self.start[1], yaw)
            self.spin(timeout, lambda: self.navigator.result or until())
            if self.navigator.result != 'aborted':
                break
            self.spin(1)
        return self.navigator.result

    def true_position(self):
        return position(self.truth)

    def believed(self):
        """Where the robot thinks that it is, or None."""
        if not self.buffer.can_transform('map', 'base_link', rclpy.time.Time()):
            return None
        transform = self.buffer.lookup_transform('map', 'base_link', rclpy.time.Time()).transform
        return (transform.translation.x + self.start[0], transform.translation.y + self.start[1],
                2.0 * math.atan2(transform.rotation.z, transform.rotation.w))

    def position_error(self):
        self.spin(1.0)  # both positions of the same, still robot
        true, believed = self.true_position(), self.believed()
        turn = math.remainder(true[2] - believed[2], 2 * math.pi)
        return math.hypot(true[0] - believed[0], true[1] - believed[1]), abs(turn)
