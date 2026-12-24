"""Localisation on the saved map, things in the way, a closed door and the safety chain, in Gazebo."""
import math
import subprocess
import unittest

import rclpy
from ultrabot_navigation.testing import NavigationProbe, description

BODY = (0.31, 0.28)  # half length and half width, wheels included


def generate_test_description():
    return description('ultrabot_navigation', 'simulated_navigation.launch.py', localization='amcl')


def put_box(name, x, y, length, width):
    sdf = ('<sdf version="1.9"><model name="{0}"><static>true</static><link name="l">'
           '<collision name="c"><geometry><box><size>{1} {2} 1</size></box></geometry></collision>'
           '<visual name="v"><geometry><box><size>{1} {2} 1</size></box></geometry></visual>'
           '</link></model></sdf>').format(name, length, width)
    subprocess.run(['ros2', 'run', 'ros_gz_sim', 'create', '-world', 'ultrabot', '-name', name,
                    '-string', sdf, '-x', str(x), '-y', str(y), '-z', '0.5'], check=True, timeout=30)


def remove(name):
    subprocess.run(['gz', 'service', '-s', '/world/ultrabot/remove', '--reqtype', 'gz.msgs.Entity',
                    '--reptype', 'gz.msgs.Boolean', '--timeout', '5000', '--req',
                    f'name: "{name}", type: MODEL'], check=True, timeout=30)


def gap(robot, box):
    """Distance between the robot's body and a box, both rectangles, from points on their edges."""
    x, y, yaw = robot
    bx, by, length, width = box
    best = math.inf
    for i in range(80):
        t = i / 20 % 1 * 2 - 1
        ex, ey = ((t, -1), (1, t), (t, 1), (-1, t))[i // 20]
        px, py = ex * BODY[0], ey * BODY[1]
        wx = x + px * math.cos(yaw) - py * math.sin(yaw)
        wy = y + px * math.sin(yaw) + py * math.cos(yaw)
        best = min(best, math.hypot(max(abs(wx - bx) - length / 2, 0), max(abs(wy - by) - width / 2, 0)))
    return best


class TestNavigation(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        rclpy.init()
        cls.probe = NavigationProbe()
        cls.probe.wait_until_ready()

    @classmethod
    def tearDownClass(cls):
        rclpy.shutdown()

    def go(self, *place, **options):
        self.assertEqual(self.probe.go(*place, **options), 'succeeded', place)
        true = self.probe.true_position()
        self.assertLess(math.hypot(true[0] - place[0], true[1] - place[1]), 0.25)

    def test_1_knows_where_it_is_after_each_goal(self):
        for place in ((2.2, 3.2, -1.57), (2.2, 1.2, 1.57), (3.0, 3.2, 0.0)):
            self.go(*place)
            error, turn = self.probe.position_error()
            print(f'at {place}: off by {error:.3f} m and {turn:.3f} rad')
            self.assertLess(error, 0.12)
            self.assertLess(turn, 0.08)
        self.assertFalse(self.probe.stopped)

    def test_2_goes_round_something_that_is_not_on_the_map(self):
        box = (4.6, 2.75, 0.5, 0.6)  # leaves 0.95 m of the corridor
        put_box('trolley', *box)
        smallest = [math.inf]

        def watch():
            smallest[0] = min(smallest[0], gap(self.probe.true_position(), box))

        self.probe.navigator.go(6.2 - self.probe.start[0], 3.2 - self.probe.start[1], 0.0)
        self.probe.spin(180, lambda: watch() or self.probe.navigator.result)
        remove('trolley')
        print(f'smallest distance to the box: {smallest[0]:.3f} m')
        self.assertEqual(self.probe.navigator.result, 'succeeded')
        self.assertGreater(smallest[0], 0.02)
        self.assertLess(smallest[0], 0.6, 'the box was not in the way')
        self.assertFalse(self.probe.stopped)

    def test_3_gives_up_at_a_closed_door_and_recovers_when_it_opens(self):
        door = (6.2, 2.4, 1.2, 0.1)  # room B
        put_box('door', *door)
        smallest = [math.inf]

        def watch():
            smallest[0] = min(smallest[0], gap(self.probe.true_position(), door))

        self.probe.spin(3)
        self.probe.navigator.go(6.2 - self.probe.start[0], 1.2 - self.probe.start[1], -1.57)
        self.probe.spin(240, lambda: watch() or self.probe.navigator.result)
        result = self.probe.navigator.result
        if result is None:
            self.probe.navigator.cancel()
            self.probe.spin(10, lambda: self.probe.navigator.result)
        remove('door')
        print(f'closed door: {result}, smallest distance {smallest[0]:.3f} m')
        self.assertEqual(result, 'aborted')
        self.assertGreater(smallest[0], 0.0)
        self.assertFalse(self.probe.stopped)
        self.go(6.2, 1.2, 1.57, attempts=4)

    def test_4_deadman_stops_navigation(self):
        self.probe.navigator.go(6.2 - self.probe.start[0], 3.2 - self.probe.start[1], 0.0)
        self.assertTrue(self.probe.spin(30, lambda: self.probe.speed > 0.1))
        self.probe.hold_deadman(False)
        self.assertTrue(self.probe.spin(2, lambda: abs(self.probe.speed) < 0.005))
        before = self.probe.true_position()
        self.probe.spin(3)
        after = self.probe.true_position()
        self.assertLess(math.hypot(after[0] - before[0], after[1] - before[1]), 0.01)
        self.probe.navigator.cancel()
