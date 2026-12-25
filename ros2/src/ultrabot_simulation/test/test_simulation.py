"""The same checks in Gazebo and in the light simulation, in both buildings, with keys."""
import math
import os
import subprocess

import pytest
import rclpy
import yaml
from ament_index_python.packages import get_package_prefix, get_package_share_directory
from std_srvs.srv import SetBool
from tf2_ros import Buffer, TransformListener
from ultrabot_bringup.testing import position, running
from ultrabot_simulation import layout as layouts

with open(os.path.join(get_package_share_directory('ultrabot_description'), 'config', 'geometry.yaml')) as file:
    GEOMETRY = {name: entry['value'] for name, entry in yaml.safe_load(file).items()}
SIMULATORS = ['virtual'] + ['gazebo'] * (os.environ['ROS_DISTRO'] == 'jazzy')


@pytest.fixture(scope='module')
def folder(tmp_path_factory):
    return tmp_path_factory.mktemp('robot')


@pytest.fixture(scope='module', params=[(simulator, world) for simulator in SIMULATORS
                                        for world in ('clinic', 'corridor')], ids='-'.join)
def started(request, folder):
    simulator, world = request.param
    with running(folder, 'ultrabot_simulation', 'simulation.launch.py',
                 f'simulator:={simulator}', f'world:={world}') as robot:
        robot.simulator, robot.layout = simulator, layouts.load(world)
        robot.transforms = Buffer()
        robot.listener = TransformListener(robot.transforms, robot.node)
        yield robot


@pytest.fixture
def robot(started):
    started.ready()
    return started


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


def movement(start, end):
    """Movement as seen from the start."""
    dx, dy = end[0] - start[0], end[1] - start[1]
    return (dx * math.cos(start[2]) + dy * math.sin(start[2]),
            -dx * math.sin(start[2]) + dy * math.cos(start[2]),
            math.remainder(end[2] - start[2], math.tau))


def test_the_lidar_sees_the_building(robot):
    assert robot.silent() == []
    x, y, yaw = robot.place
    scan = robot.latest['scan']
    assert scan.header.frame_id == 'lidar_link' and len(scan.ranges) == GEOMETRY['lidar_samples']
    lines = layouts.segments(robot.layout, GEOMETRY['lidar_z'])
    x, y = x + GEOMETRY['lidar_x'] * math.cos(yaw), y + GEOMETRY['lidar_x'] * math.sin(yaw)
    close = sum(abs(measured - expected_range(lines, x, y, yaw + scan.angle_min + i * scan.angle_increment)) < 0.15
                for i, measured in enumerate(scan.ranges)  # the lines have no thickness, the walls do
                if math.isfinite(measured))
    assert close > 0.9 * len(scan.ranges)


def test_every_part_has_a_place(robot):
    def where(child):
        assert robot.spin(5, lambda: robot.transforms.can_transform('odom', child, rclpy.time.Time())), child
        moved = robot.transforms.lookup_transform('base_link', child, rclpy.time.Time()).transform.translation
        return pytest.approx((moved.x, moved.y, moved.z))
    radius, half = GEOMETRY['wheel_diameter'] / 2, GEOMETRY['wheel_separation'] / 2
    assert (GEOMETRY['lidar_x'], 0, GEOMETRY['lidar_z']) == where('lidar_link')
    assert (0, half, radius) == where('left_wheel_link')
    assert (0, -half, radius) == where('right_wheel_link')
    where('imu_link')


def test_only_gazebo_has_solid_walls(robot):
    """Backwards into the wall or bed behind the start."""
    lines = layouts.segments(robot.layout, GEOMETRY['lidar_z'])
    x, y, yaw = robot.place
    room = expected_range(lines, x, y, yaw + math.pi) - GEOMETRY['body_length'] / 2
    robot.drive(-0.12, (room + 0.4) / 0.12)
    moved = -movement((x, y, yaw), robot.place)[0]
    print('room behind', room, 'moved', moved)
    if robot.simulator == 'gazebo':
        assert room - 0.1 < moved < room + 0.02
    else:
        assert moved > room + 0.2


def test_it_goes_where_its_wheels_say(robot):
    """An S. The odometry of agv-platform is not exact in curves: see docs/simulation.md."""
    def wheels():
        left, right = robot.latest['joint_states'].position
        radius = GEOMETRY['wheel_diameter'] / 2
        return (left + right) / 2 * radius, (right - left) * radius / GEOMETRY['wheel_separation']

    def compare(name):
        robot.drive(0.0, 1.5)
        robot.spin(0.3)
        true, turned = movement(start, robot.place), [b - a for a, b in zip(start_wheels, wheels())]
        print(name, 'truth', true, 'wheels', turned, 'odometry', movement(start_odom, position(robot.odom)))
        assert turned[1] == pytest.approx(true[2], abs=0.05)
        return true, turned

    robot.spin(3)
    start, start_odom, start_wheels = robot.place, position(robot.odom), wheels()
    robot.drive(0.12, 5)
    true, turned = compare('straight')
    assert true[0] == pytest.approx(turned[0], abs=0.02) and true[0] > 0.4
    robot.spin(3)  # the odometry needs seconds to follow a change of speed
    assert movement(start_odom, position(robot.odom)) == pytest.approx(true, abs=0.05)
    robot.drive(0.12, 3, turn=0.2)
    assert robot.latest['imu'].angular_velocity.z == pytest.approx(0.2, abs=0.03)
    true, _ = compare('left')
    assert true[2] > 0.4
    robot.drive(0.12, 3, turn=-0.2)
    assert robot.latest['imu'].angular_velocity.z == pytest.approx(-0.2, abs=0.03)
    compare('right')
    assert not robot.stop


def test_letting_go_of_the_button_stops_it(robot):
    robot.drive(0.12, 2)
    assert robot.speed > 0.08
    assert robot.call('operator/hold_button', SetBool.Request(data=False)).success
    assert robot.spin(1, lambda: robot.stop)
    assert robot.stands_still()


def test_devices_fail_alone(robot):
    for device, topic in (('lidar', 'scan'), ('imu', 'imu')):
        assert robot.fault(device, 'unavailable')
        assert robot.silent() == [topic]
        assert robot.fault(device, 'none')
    robot.drive(0.12, 2)
    robot.stop = None
    assert robot.fault('drive', 'lost_connection')
    assert robot.spin(1, lambda: robot.stop)
    assert robot.stands_still()
    assert robot.silent() == ['joint_states']


def test_without_gazebo_the_drive_does_not_start():
    program = os.path.join(get_package_prefix('ultrabot_drivers'), 'lib', 'ultrabot_drivers', 'gazebo_robot')
    done = subprocess.run([program, '--ros-args', '-p', 'gazebo_timeout:=1.0', '-p', 'ethercat_interface:=virtual'],
                          capture_output=True, text=True, timeout=30,
                          env={name: value for name, value in os.environ.items() if 'ROS_SECURITY' not in name})
    assert done.returncode == 1 and 'The drive did not start' in done.stderr + done.stdout
