"""The whole chain without hardware, with keys: it moves, it stops, and devices fail."""
import math
import os
import pathlib
import signal
import subprocess
import sys
import time

import pytest
import rclpy
from ament_index_python.packages import get_package_prefix
from nav_msgs.msg import Odometry
from rclpy.qos import qos_profile_sensor_data
from sensor_msgs.msg import Imu, JointState, LaserScan
from std_msgs.msg import Bool
from std_srvs.srv import SetBool, Trigger
from ultrabot_bringup.simulation_certificate import make_overlay
from ultrabot_interfaces.srv import InjectFault
from ultrabot_safety.keystore import make_keystore
from ultrabot_safety.preflight import check_certificate

SENSORS = {'joint_states': JointState, 'scan': LaserScan, 'imu': Imu}

NAVIGATION = """
import select, sys, rclpy
from geometry_msgs.msg import Twist
rclpy.init(args=['--ros-args', '--enclave', '/ultrabot/navigation'])
node = rclpy.create_node('navigation')
publisher = node.create_publisher(Twist, 'cmd_vel_auto', 10)
speed = 'nothing'
while True:
    if select.select([sys.stdin], [], [], 0.05)[0]:
        line = sys.stdin.readline()
        if not line:
            break
        speed = line.strip()
    if speed != 'nothing':
        command = Twist()
        command.linear.x = float(speed)
        publisher.publish(command)
"""


def launch(log, *arguments):
    return subprocess.Popen(
        ['ros2', 'launch', 'ultrabot_bringup', 'virtual_robot.launch.py', *arguments],
        stdout=log, stderr=subprocess.STDOUT, start_new_session=True)


def end(process):
    if process.poll() is None:
        os.killpg(process.pid, signal.SIGINT)
        try:
            process.wait(20)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()


class Robot:
    def __init__(self, keystore):
        os.environ.update(ROS_SECURITY_KEYSTORE=str(keystore), ROS_SECURITY_ENABLE='true',
                          ROS_SECURITY_STRATEGY='Enforce')
        rclpy.init(args=['--ros-args', '--enclave', '/ultrabot/simulation_panel'])
        self.node = panel = rclpy.create_node('simulation_panel')
        # A process has one key, so the commands come from another one
        self.navigation = subprocess.Popen([sys.executable, '-c', NAVIGATION], stdin=subprocess.PIPE, text=True)
        self.stop = self.truth = None
        self.seen = dict.fromkeys(SENSORS, 0)
        self.latest = {}
        panel.create_subscription(Bool, 'safety_stop', lambda m: setattr(self, 'stop', m.data), 10)
        panel.create_subscription(Odometry, 'sim/ground_truth', lambda m: setattr(self, 'truth', m), 10)
        for topic, kind in SENSORS.items():
            panel.create_subscription(kind, topic, lambda m, t=topic: self.on_sensor(t, m),
                                      qos_profile_sensor_data)
        self.clients = {name: panel.create_client(kind, name) for name, kind in {
            'operator/reset': Trigger, 'operator/hold_button': SetBool, 'sim/inject_fault': InjectFault}.items()}

    def close(self):
        self.navigation.kill()
        self.navigation.wait()
        rclpy.shutdown()

    def on_sensor(self, topic, message):
        self.seen[topic] += 1
        self.latest[topic] = message

    def spin(self, seconds, until=lambda: False):
        end = time.monotonic() + seconds
        while time.monotonic() < end and not until():
            rclpy.spin_once(self.node, timeout_sec=0.02)
        return bool(until())

    def drive(self, linear, seconds, until=lambda: False):
        """Ask for a speed for some seconds, then ask for nothing."""
        print(linear, file=self.navigation.stdin, flush=True)
        done = self.spin(seconds, until)
        print('nothing', file=self.navigation.stdin, flush=True)
        return done

    def call(self, name, request):
        client = self.clients[name]
        assert client.wait_for_service(20), name
        future = client.call_async(request)
        assert self.spin(5, future.done), name
        return future.result()

    def reset(self):
        return self.call('operator/reset', Trigger.Request()).success

    def fault(self, device, name):
        return self.call('sim/inject_fault', InjectFault.Request(device=device, fault=name)).success

    def ready(self, seconds=30):
        """Repair everything, release the stop, and see that the robot moves again."""
        assert self.call('operator/hold_button', SetBool.Request(data=True)).success
        for device in ('drive', 'lidar', 'imu'):
            assert self.fault(device, 'none')
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if self.reset() and self.drive(0.05, 1, lambda: self.speed > 0.02):
                self.drive(0.0, 0.5)
                self.stop = False
                return
            self.spin(0.5)
        raise AssertionError('the robot does not become ready')

    @property
    def speed(self):
        return self.truth.twist.twist.linear.x if self.truth else 0.0

    @property
    def place(self):
        pose = self.truth.pose.pose
        return pose.position.x, pose.position.y, 2 * math.atan2(pose.orientation.z, pose.orientation.w)

    def silent(self):
        """Return the sensors that say nothing for half a second."""
        self.spin(0.3)
        self.seen = dict.fromkeys(SENSORS, 0)
        self.spin(0.5)
        return [topic for topic, count in self.seen.items() if not count]


@pytest.fixture(scope='module')
def running(tmp_path_factory):
    folder = tmp_path_factory.mktemp('robot')
    make_keystore(folder / 'keys', simulation=True)
    with open(folder / 'log', 'w') as log:
        process = launch(log, f'keystore:={folder / "keys"}')
    robot = None
    try:
        robot = Robot(folder / 'keys')
        yield robot
    finally:
        end(process)
        if robot:
            robot.close()
        for name in ('ROS_SECURITY_KEYSTORE', 'ROS_SECURITY_ENABLE', 'ROS_SECURITY_STRATEGY'):
            os.environ.pop(name)
        print((folder / 'log').read_text()[-6000:])


@pytest.fixture
def robot(running):
    running.ready()
    return running


def assert_stands_still(robot):
    assert robot.spin(2, lambda: abs(robot.speed) < 1e-3)
    before = robot.place
    robot.drive(0.1, 1.5)
    assert robot.place[0] == pytest.approx(before[0], abs=0.005)


def test_it_moves_and_the_sensors_agree(robot):
    assert robot.silent() == []
    start, wall = robot.place, robot.latest['scan'].ranges[180]  # straight ahead
    wheel = robot.latest['joint_states'].position[0]
    robot.drive(0.12, 4)
    robot.drive(0.0, 1)
    robot.spin(0.3)
    moved = robot.place[0] - start[0]
    assert moved > 0.3 and not robot.stop
    assert wall - robot.latest['scan'].ranges[180] == pytest.approx(moved, abs=0.06)
    assert (robot.latest['joint_states'].position[0] - wheel) * 0.085 == pytest.approx(moved, abs=0.03)


def test_letting_go_of_the_button_stops_until_a_reset(robot):
    robot.drive(0.12, 1.5)
    assert robot.speed > 0.05
    assert robot.call('operator/hold_button', SetBool.Request(data=False)).success
    assert robot.spin(1, lambda: robot.stop)
    assert_stands_still(robot)
    assert not robot.reset(), 'reset without the button'
    assert robot.call('operator/hold_button', SetBool.Request(data=True)).success
    assert_stands_still(robot)


def test_a_lost_drive_stops_the_robot(robot):
    robot.drive(0.12, 1.5)
    robot.stop = None
    assert robot.fault('drive', 'lost_connection')
    assert robot.spin(1, lambda: robot.stop)
    assert_stands_still(robot)
    assert robot.silent() == ['joint_states'], 'only the encoders are gone'


@pytest.mark.parametrize('device, topic', [('lidar', 'scan'), ('imu', 'imu')])
def test_a_lost_sensor_is_silent_and_comes_back(robot, device, topic):
    assert robot.fault(device, 'unavailable')
    assert robot.silent() == [topic]
    assert robot.fault(device, 'none')
    assert robot.silent() == []


def test_a_stuck_wheel_turns_the_robot(robot):
    before = robot.place
    assert robot.fault('drive', 'left_wheel_stuck')
    robot.drive(0.08, 1.5)
    assert robot.place[2] - before[2] > 0.05
    assert robot.latest['joint_states'].velocity[0] == 0


def test_unknown_faults_are_refused(robot):
    assert not robot.fault('drive', 'nothing_like_this')
    assert not robot.fault('lamp', 'none')


def test_a_drive_that_does_not_start_ends_everything(tmp_path):
    with open(tmp_path / 'log', 'w') as log:
        process = launch(log, 'drive_fault_at_start:=refuse_initialize')
    try:
        process.wait(40)
    finally:
        end(process)
    text = (tmp_path / 'log').read_text()
    assert 'The drive did not start' in text
    assert 'exit code 1' in text, text


def test_no_ethercat_in_the_virtual_robot():
    """The name of a function of SOEM is in the driver for the real drives, and not in this one."""
    def has_soem(package, program):
        return b'ecx_config_init' in pathlib.Path(get_package_prefix(package), 'lib', package, program).read_bytes()
    assert has_soem('somanet', 'main')
    assert not has_soem('ultrabot_drivers', 'virtual_robot')


def test_preflight_refuses_the_simulation_certificate(tmp_path):
    config = pathlib.Path(make_overlay(str(tmp_path / 'p'))) / 'share/somanet/config'
    assert any('SIMULATION-ONLY' in line for line in check_certificate(config))
