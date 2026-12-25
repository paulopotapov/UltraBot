"""For tests: a simulated robot with keys, all safety nodes and Nav2."""
import contextlib
import math
import os

import rclpy
from tf2_ros import Buffer, TransformListener
from ultrabot_bringup.testing import running
from ultrabot_simulation import layout as layouts

from ultrabot_navigation.client import Navigator

HALF_LENGTH, HALF_WIDTH = 0.30, 0.27  # of the model, wheels included
SIMULATORS = ['virtual'] + ['gazebo'] * (os.environ['ROS_DISTRO'] == 'jazzy')


@contextlib.contextmanager
def navigating(folder, simulator, world):
    with running(folder, 'ultrabot_navigation', 'navigation.launch.py',
                 f'simulator:={simulator}', f'world:={world}') as robot:
        robot.layout = layouts.load(world)
        robot.transforms = Buffer()
        robot.listener = TransformListener(robot.transforms, robot.node)
        robot.navigator = Navigator(robot.node)
        robot.ready()
        assert robot.spin(90, lambda: robot.navigator.available() and robot.transforms.can_transform(
            'map', 'base_link', rclpy.time.Time())), 'navigation did not become ready'
        for _ in range(60):  # it refuses goals until all its servers have started
            ask(robot, *robot.place)
            assert robot.spin(30, lambda: robot.navigator.result)
            if robot.navigator.result != 'rejected':
                break
            robot.spin(1)
        assert robot.navigator.result == 'succeeded'
        yield robot


def room(robot):
    """Metres between the body and the nearest wall or box. The lines are the middle of a wall."""
    x, y, yaw = robot.place
    best = math.inf
    for x1, y1, x2, y2 in robot.lines:
        for i in range(101):
            dx, dy = x1 + (x2 - x1) * i / 100 - x, y1 + (y2 - y1) * i / 100 - y
            ahead, left = dx * math.cos(yaw) + dy * math.sin(yaw), dy * math.cos(yaw) - dx * math.sin(yaw)
            best = min(best, math.hypot(max(abs(ahead) - HALF_LENGTH, 0), max(abs(left) - HALF_WIDTH, 0)))
    return best


def ask(robot, x, y, yaw=0.0):
    """x and y in the building. The map begins where the robot stood, and is not turned."""
    robot.navigator.go(x - robot.layout['start'][0], y - robot.layout['start'][1], yaw)


def go(robot, x, y, yaw=0.0, seconds=180):
    """Return the result and the smallest room on the way."""
    robot.lines = layouts.segments(robot.layout, 0.35)
    smallest = math.inf
    ask(robot, x, y, yaw)
    for _ in range(int(seconds / 0.2)):
        if robot.spin(0.2, lambda: robot.navigator.result):
            break
        smallest = min(smallest, room(robot))
    print(f'({x}, {y}): {robot.navigator.result}, {smallest:.2f} m of room, '
          f'{robot.navigator.recoveries} recoveries, at {robot.place}')
    return robot.navigator.result, smallest


def off(robot, x, y, yaw):
    robot.spin(1)
    return math.dist(robot.place[:2], (x, y)), abs(math.remainder(robot.place[2] - yaw, math.tau))


def start_moving(robot):
    x = 6.2 if robot.place[0] < 4 else 2.2
    ask(robot, x, 3.2, 0.0 if x > 4 else math.pi)
    assert robot.spin(40, lambda: robot.speed > 0.08), robot.navigator.result
