"""The robot makes a map and finds itself on one, in both simulators, with keys and all safety nodes."""
import contextlib
import math
import os
import subprocess

import pytest
import rclpy
from nav_msgs.msg import Odometry
from tf2_msgs.msg import TFMessage
from tf2_ros import Buffer, TransformListener
from ultrabot_bringup.testing import position, running
from ultrabot_localization import map_quality
from ultrabot_simulation import layout as layouts

LAYOUT = layouts.load('clinic')
LIDAR_HEIGHT = 0.35
simulators = pytest.mark.parametrize(
    'simulator', ['virtual'] + ['gazebo'] * (os.environ['ROS_DISTRO'] == 'jazzy'))


@pytest.fixture(scope='module')
def folder(tmp_path_factory):
    return tmp_path_factory.mktemp('robot')


@contextlib.contextmanager
def localizing(folder, simulator, *arguments):
    with running(folder, 'ultrabot_localization', 'localization.launch.py',
                 f'simulator:={simulator}', *arguments) as robot:
        robot.transforms = Buffer()
        robot.listener = TransformListener(robot.transforms, robot.node)
        robot.odometry, robot.parents = None, {}
        robot.node.create_subscription(Odometry, 'odometry', lambda m: setattr(robot, 'odometry', m), 10)
        robot.node.create_subscription(TFMessage, 'tf', lambda m: [
            robot.parents.setdefault(t.child_frame_id, set()).add(t.header.frame_id) for t in m.transforms], 100)
        robot.ready()
        assert robot.spin(30, lambda: robot.odometry and robot.transforms.can_transform(
            'map', 'base_link', rclpy.time.Time())), 'the robot has no place on the map'
        yield robot


def movement(start, end):
    """Movement as seen from the start."""
    dx, dy = end[0] - start[0], end[1] - start[1]
    return (dx * math.cos(start[2]) + dy * math.sin(start[2]),
            -dx * math.sin(start[2]) + dy * math.cos(start[2]),
            math.remainder(end[2] - start[2], math.tau))


def off(believed, true):
    """Metres and radians between two places."""
    return math.dist(believed[:2], true[:2]), abs(math.remainder(believed[2] - true[2], math.tau))


def off_the_map(robot):
    pose = robot.transforms.lookup_transform('map', 'base_link', rclpy.time.Time()).transform
    believed = (pose.translation.x, pose.translation.y, 2 * math.atan2(pose.rotation.z, pose.rotation.w))
    return off(believed, movement(LAYOUT['start'], robot.place))


def age(robot):
    """Seconds since the robot last knew its place on the map."""
    stamp = robot.transforms.lookup_transform('map', 'base_link', rclpy.time.Time()).header.stamp
    return (robot.node.get_clock().now() - rclpy.time.Time.from_msg(stamp)).nanoseconds / 1e9


def tour(robot, stops):
    """Drive past the first points, and return the largest errors on the way."""
    worst = [0.0, 0.0]
    program = subprocess.Popen(['ros2', 'run', 'ultrabot_simulation', 'tour', '--stops', str(stops),
                                '--ros-args', '--enclave', '/ultrabot/navigation'])
    try:
        while program.poll() is None:
            robot.spin(0.2)
            worst = [max(pair) for pair in zip(worst, off_the_map(robot))]
    finally:
        program.kill()
        program.wait()
    assert program.returncode == 0
    return worst


@simulators
def test_it_makes_a_map(folder, tmp_path, simulator):
    with localizing(folder, simulator, 'mode:=mapping') as robot:
        start, wheels, driver = robot.place, position(robot.odometry), position(robot.odom)
        worst = tour(robot, 5)
        robot.spin(5)  # the odometry of agv-platform is slow
        true = movement(start, robot.place)
        by_wheels = off(movement(wheels, position(robot.odometry)), true)
        by_driver = off(movement(driver, position(robot.odom)), true)
        print(f'on the map {worst} at worst, odometry {by_wheels} at the end, of agv-platform {by_driver}')
        assert worst[0] < 0.15 and worst[1] < 0.1
        assert by_wheels[0] < 0.2 and by_wheels[1] < 0.1

        # One tree. The driver also offers odom -> base_link, and that would show here as errors on the way
        assert robot.parents == {'odom': {'map'}, 'base_link': {'odom'}, 'left_wheel_link': {'base_link'},
                                 'right_wheel_link': {'base_link'}}

        path = tmp_path / 'map'
        subprocess.run(['ros2', 'run', 'nav2_map_server', 'map_saver_cli', '-f', str(path), '--ros-args',
                        '-p', 'save_map_timeout:=20.0', '--enclave', '/ultrabot/map_saver'],
                       check=True, timeout=60)
    points, lines = map_quality.occupied_points(f'{path}.yaml'), layouts.segments(LAYOUT, LIDAR_HEIGHT)
    true = map_quality.true_share(points, lines, LAYOUT['start'])
    seen = map_quality.seen_share(points, lines, LAYOUT['start'])
    print(f'{len(points)} occupied cells, {true:.3f} on a real wall, {seen:.3f} of the walls seen')
    assert true > 0.95 and seen > 0.6


@simulators
def test_it_finds_itself_on_a_saved_map(folder, simulator):
    with localizing(folder, simulator, 'x:=-0.2', 'y:=0.15', 'yaw:=0.1') as robot:
        before = off_the_map(robot)
        tour(robot, 4)
        after = off_the_map(robot)
        print('started', before, 'off, ended', after)
        assert before[0] > 0.15
        assert after[0] < 0.1 and after[1] < 0.05

        # Without the scanner the place on the map gets old, which its time shows. The wheels carry on
        assert robot.fault('lidar', 'unavailable')
        robot.spin(1)
        start, wheels = robot.place, position(robot.odometry)
        robot.drive(0.1, 4)
        assert age(robot) > 2
        assert off(movement(wheels, position(robot.odometry)), movement(start, robot.place))[0] < 0.05
        assert robot.fault('lidar', 'none')
        robot.drive(0.1, 3)
        robot.spin(1)
        back = off_the_map(robot)
        print('after the scanner came back', back, 'off')
        assert age(robot) < 1
        assert back[0] < 0.1 and back[1] < 0.05
        assert not robot.stop
