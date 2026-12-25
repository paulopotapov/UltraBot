"""Drives the simulated robot past the rooms of a building, for example to make a map.

    ros2 run ultrabot_simulation tour [--world corridor] [--stops 3]

It is not navigation. It follows fixed points, sees no obstacles, and reads the true position, which
only a simulation has. Status 1 when the robot is stopped or gets stuck.
"""
import argparse
import math
import sys
import time

import rclpy
from geometry_msgs.msg import Twist
from nav_msgs.msg import Odometry
from rclpy.node import Node
from rclpy.utilities import remove_ros_args
from std_msgs.msg import Bool
from ultrabot_simulation import layout as layouts

SPEED, TURN = 0.15, 0.19  # the driver goes no faster than 0.178 m/s
RATE = 20


class Tour(Node):
    def __init__(self):
        super().__init__('navigation')  # the one that may ask for speeds
        self._place = None
        self._stopped = False
        self._linear = self._angular = 0.0
        self._commands = self.create_publisher(Twist, 'cmd_vel_auto', 10)
        self.create_subscription(Odometry, 'sim/ground_truth', self._on_truth, 10)
        self.create_subscription(Bool, 'safety_stop', self._on_stop, 10)

    def _on_truth(self, message):
        pose = message.pose.pose
        self._place = (pose.position.x, pose.position.y, 2 * math.atan2(pose.orientation.z, pose.orientation.w))

    def _on_stop(self, message):
        self._stopped = message.data

    def _wait(self):
        end = time.monotonic() + 1 / RATE
        while time.monotonic() < end:
            rclpy.spin_once(self, timeout_sec=max(0.0, end - time.monotonic()))

    def _command(self, linear, angular):
        """Change the speed no faster than 0.3 m/s2 and 0.6 rad/s2."""
        def towards(now, wanted, step):
            return now + max(-step, min(step, wanted - now))
        self._linear = towards(self._linear, linear, 0.3 / RATE)
        self._angular = towards(self._angular, angular, 0.6 / RATE)
        command = Twist()
        command.linear.x, command.angular.z = self._linear, self._angular
        self._commands.publish(command)
        self._wait()

    def halt(self, seconds):
        for _ in range(int(seconds * RATE)):
            self._command(0.0, 0.0)

    def go(self, x, y):
        """Drive to a point, backwards when it lies behind."""
        for _ in range(100):
            if self._place:
                break
            self._wait()
        else:
            raise RuntimeError('there is no simulated robot')
        end = time.monotonic() + 30 + 2 * math.dist(self._place[:2], (x, y)) / SPEED
        while time.monotonic() < end:
            if self._stopped:
                raise RuntimeError('the supervisor stopped the robot')
            dx, dy = x - self._place[0], y - self._place[1]
            left = math.hypot(dx, dy)
            error = math.remainder(math.atan2(dy, dx) - self._place[2], math.tau)
            way = 1
            if abs(error) > 0.6 * math.pi:
                error, way = math.remainder(error + math.pi, math.tau), -1
            if left < 0.05:
                return
            angular = max(-TURN, min(TURN, 1.5 * error))
            linear = way * min(SPEED, 0.04 + 0.8 * left) if abs(error) < 0.1 else 0.0
            self._command(linear, angular)
        raise RuntimeError(f'({x}, {y}) was not reached in time')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--world', default='clinic')
    parser.add_argument('--stops', type=int, help='only the first points')
    args = parser.parse_args(remove_ros_args(sys.argv)[1:])
    points = layouts.load(args.world)['tour'][:args.stops]
    rclpy.init()
    tour = Tour()
    try:
        for x, y in points:
            tour.go(x, y)
            # The odometry of agv-platform needs 3.4 s to see a stop from this speed. Turning back sooner
            # looks like a wrong movement to the supervisor, and it stops the robot (B5 in blockers.md)
            tour.halt(4)
            print(f'at ({x}, {y})', flush=True)
    except KeyboardInterrupt:
        sys.exit(130)
    except RuntimeError as error:
        sys.exit(str(error))
    finally:
        if rclpy.ok():
            tour.halt(1)
