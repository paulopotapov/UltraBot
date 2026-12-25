"""The robot drives by itself in both simulators, with keys and all safety nodes."""
import contextlib
import math
import os
import subprocess

import pytest
import rclpy
from std_srvs.srv import SetBool
from tf2_ros import Buffer, TransformListener
from ultrabot_bringup.testing import running
from ultrabot_navigation.client import Navigator
from ultrabot_simulation import layout as layouts

HALF_LENGTH, HALF_WIDTH = 0.30, 0.27  # of the model, wheels included
SIMULATORS = ['virtual'] + ['gazebo'] * (os.environ['ROS_DISTRO'] == 'jazzy')


@pytest.fixture(scope='module')
def folder(tmp_path_factory):
    return tmp_path_factory.mktemp('robot')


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


@pytest.fixture(scope='module', params=SIMULATORS)
def clinic(request, folder):
    with navigating(folder, request.param, 'clinic') as robot:
        yield robot


@pytest.fixture(scope='module', params=SIMULATORS)
def changed(request, folder):
    with navigating(folder, request.param, 'clinic_changed') as robot:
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


def test_it_reaches_its_goals(clinic):
    for goal in ((2.2, 1.2, 1.57), (4.0, 5.2, 1.57), (3.0, 3.2, 0.0)):  # room A, the ward, the corridor
        result, smallest = go(clinic, *goal)
        distance, turn = off(clinic, *goal)
        print('off by', distance, turn)
        assert result == 'succeeded' and distance < 0.2 and turn < 0.2
        assert smallest > 0.05  # half a wall
    assert not clinic.stop


def test_it_refuses_places_where_it_cannot_be(clinic):
    before = clinic.place
    for place in ((0.8, 2.4), (20.0, 3.2)):  # in a wall, outside
        assert go(clinic, *place)[0] == 'aborted'
    assert math.dist(before[:2], clinic.place[:2]) < 0.6  # the recoveries move it a little


def start_moving(robot):
    x = 6.2 if robot.place[0] < 4 else 2.2
    ask(robot, x, 3.2, 0.0 if x > 4 else math.pi)
    assert robot.spin(40, lambda: robot.speed > 0.08), robot.navigator.result


def test_it_stops_when_the_goal_is_cancelled(clinic):
    start_moving(clinic)
    clinic.navigator.cancel()
    assert clinic.spin(3, lambda: abs(clinic.speed) < 1e-3)
    assert clinic.navigator.result == 'canceled'


def test_it_stops_without_its_scanner(clinic):
    start_moving(clinic)
    assert clinic.fault('lidar', 'unavailable')
    assert clinic.spin(3, lambda: abs(clinic.speed) < 1e-3)
    before = clinic.place
    clinic.spin(3)
    assert math.dist(before[:2], clinic.place[:2]) < 0.01
    assert clinic.fault('lidar', 'none')
    clinic.navigator.cancel()
    clinic.spin(5, lambda: clinic.navigator.result)
    clinic.spin(3)  # until it knows its place again
    assert go(clinic, 3.0, 3.2)[0] == 'succeeded'


def test_after_a_stop_it_waits_for_a_new_goal(clinic):
    start_moving(clinic)
    assert clinic.call('operator/hold_button', SetBool.Request(data=False)).success
    assert clinic.spin(2, lambda: abs(clinic.speed) < 1e-3)
    assert clinic.stop
    assert clinic.spin(10, lambda: clinic.navigator.result) and clinic.navigator.result == 'canceled'
    assert clinic.call('operator/hold_button', SetBool.Request(data=True)).success
    before = clinic.place
    assert clinic.spin(10, lambda: clinic.reset() and not clinic.stop), 'the stop was not released'
    clinic.spin(5)
    assert math.dist(before[:2], clinic.place[:2]) < 0.01
    assert go(clinic, 3.0, 3.2)[0] == 'succeeded'


def test_only_one_node_speaks_to_the_arbitrator(clinic):
    names = {info.node_name for info in clinic.node.get_publishers_info_by_topic('cmd_vel_auto')}
    assert names == {'navigation'}


def test_it_goes_round_something_new_and_gives_up_at_a_closed_door(changed):
    result, smallest = go(changed, 6.2, 3.2)
    assert result == 'succeeded' and 0.02 < smallest < 0.3
    result, smallest = go(changed, 6.2, 1.2, seconds=300)
    assert result == 'aborted' and changed.navigator.recoveries > 0 and smallest > 0.0
    assert changed.place[1] > 2.4  # on this side of the door
    result, smallest = go(changed, 4.0, 5.2)  # it still works
    assert result == 'succeeded' and smallest > 0.0
    assert not changed.stop


if 'gazebo' in SIMULATORS:
    def test_it_stops_for_something_that_appears_in_front(folder):
        with navigating(folder, 'gazebo', 'clinic') as robot:
            start_moving(robot)
            robot.spin(3)
            box = (robot.place[0] + 1.0, 3.2, 0.2, 1.4)  # across the corridor, 0.6 m in front of the body
            put_box(robot, *box)
            x, y, length, width = box
            robot.layout['boxes']['surprise'] = [x, y, length, width, 1.0]
            robot.lines = layouts.segments(robot.layout, 0.35)
            smallest = math.inf
            for _ in range(100):  # it brakes, then tries its recoveries
                robot.spin(0.2)
                smallest = min(smallest, room(robot))
            print('smallest room', smallest, 'at', robot.place, 'box at', box)
            assert 0.02 < smallest < 0.5 and robot.place[0] < x - length / 2
            assert not robot.stop


def put_box(robot, x, y, length, width):
    shape = f'<geometry><box><size>{length} {width} 1</size></box></geometry>'
    model = (f'<sdf version="1.9"><model name="surprise"><static>true</static><link name="l"><collision name="c">'
             f'{shape}</collision><visual name="v">{shape}</visual></link></model></sdf>')
    env = {name: value for name, value in os.environ.items() if 'ROS_SECURITY' not in name}
    env.setdefault('GZ_PARTITION', f'ultrabot_{robot.process.pid}')  # as in simulation.launch.py
    subprocess.run(['ros2', 'run', 'ros_gz_sim', 'create', '-world', 'ultrabot', '-string', model,
                    '-x', str(x), '-y', str(y), '-z', '0.5'], check=True, timeout=30, env=env)
