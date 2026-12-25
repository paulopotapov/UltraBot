"""For tests: starts a simulated robot with keys, and talks to it."""
import contextlib
import math
import os
import signal
import subprocess
import sys
import time

import rclpy
from nav_msgs.msg import Odometry
from rclpy.qos import qos_profile_sensor_data
from sensor_msgs.msg import Imu, JointState, LaserScan
from std_msgs.msg import Bool
from std_srvs.srv import SetBool, Trigger
from ultrabot_interfaces.srv import InjectFault
from ultrabot_safety.keystore import make_keystore

SENSORS = {'joint_states': JointState, 'scan': LaserScan, 'imu': Imu}

NAVIGATION = """
import os, select, sys, rclpy
from geometry_msgs.msg import Twist
rclpy.init(args=['--ros-args', '--enclave', '/ultrabot/navigation'])
node = rclpy.create_node('navigation')
publisher = node.create_publisher(Twist, 'cmd_vel_auto', 10)
speed = 'nothing'
while True:
    if select.select([sys.stdin], [], [], 0.05)[0]:
        lines = os.read(0, 4096).decode().split('\\n')  # not readline: select does not see what that buffers
        if lines == ['']:
            break
        speed = lines[-2]
    if speed != 'nothing':
        command = Twist()
        command.linear.x, command.angular.z = map(float, speed.split())
        publisher.publish(command)
"""


def launch(log, package, file, *arguments):
    return subprocess.Popen(
        ['ros2', 'launch', package, file, *arguments],
        stdout=log, stderr=subprocess.STDOUT, start_new_session=True)


def end(process):
    if process.poll() is None:
        os.killpg(process.pid, signal.SIGINT)
        try:
            process.wait(20)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()


def position(odometry):
    pose = odometry.pose.pose
    return pose.position.x, pose.position.y, 2 * math.atan2(pose.orientation.z, pose.orientation.w)


class Robot:
    def __init__(self, keystore, process):
        self.process = process
        os.environ.update(ROS_SECURITY_KEYSTORE=str(keystore), ROS_SECURITY_ENABLE='true',
                          ROS_SECURITY_STRATEGY='Enforce')
        rclpy.init(args=['--ros-args', '--enclave', '/ultrabot/simulation_panel'])
        self.node = panel = rclpy.create_node('simulation_panel')
        # A process has one key, so the commands come from another one
        self.navigation = subprocess.Popen([sys.executable, '-c', NAVIGATION], stdin=subprocess.PIPE, text=True)
        self.stop = self.truth = self.odom = None
        self.seen = dict.fromkeys(SENSORS, 0)
        self.latest = {}
        panel.create_subscription(Bool, 'safety_stop', lambda m: setattr(self, 'stop', m.data), 10)
        panel.create_subscription(Odometry, 'sim/ground_truth', lambda m: setattr(self, 'truth', m), 10)
        panel.create_subscription(Odometry, 'odom', lambda m: setattr(self, 'odom', m), 10)
        for topic, kind in SENSORS.items():
            panel.create_subscription(kind, topic, lambda m, t=topic: self.on_sensor(t, m),
                                      qos_profile_sensor_data)
        self.clients = {name: panel.create_client(kind, name) for name, kind in {
            'operator/reset': Trigger, 'operator/hold_button': SetBool, 'sim/inject_fault': InjectFault}.items()}

    def unheard(self):
        """Return the topics and services of the robot that do not reach this process."""
        def hold(button):
            return self.call('operator/hold_button', SetBool.Request(data=button))

        # The supervisor says something about the stop only when it changes: release it, and cause one
        for ask in (lambda: hold(True), lambda: self.fault('imu', 'none'), lambda: self.spin(1), self.reset,
                    lambda: hold(False), lambda: self.spin(1), lambda: hold(True)):
            try:
                ask()
            except AssertionError as error:
                assert self.process.poll() is None, 'the launch file ended'
                return [str(error)]

        def missing():
            return [topic for topic, count in self.seen.items() if not count] + [
                name for name in ('truth', 'odom', 'stop') if getattr(self, name) is None]
        self.spin(20, lambda: not missing())
        return missing()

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

    def drive(self, linear, seconds, until=lambda: False, turn=0.0):
        """Ask for a speed for some seconds, then ask for nothing."""
        print(linear, turn, file=self.navigation.stdin, flush=True)
        done = self.spin(seconds, until)
        print('nothing', file=self.navigation.stdin, flush=True)
        return done

    def call(self, name, request):
        client = self.clients[name]
        end = time.monotonic() + 60
        while not client.wait_for_service(1):
            assert self.process.poll() is None, 'the launch file ended'
            assert time.monotonic() < end, name
        future = client.call_async(request)
        assert self.spin(5, future.done), name
        return future.result()

    def reset(self):
        return self.call('operator/reset', Trigger.Request()).success

    def fault(self, device, name):
        return self.call('sim/inject_fault', InjectFault.Request(device=device, fault=name)).success

    def ready(self, seconds=60):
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
        return position(self.truth)

    def stands_still(self):
        """Ask for a movement, and return whether nothing happens."""
        if not self.spin(2, lambda: abs(self.speed) < 1e-3):
            return False
        before = self.place
        self.drive(0.1, 1.5)
        return math.dist(before[:2], self.place[:2]) < 0.005

    def silent(self):
        """Return the sensors that say nothing for half a second."""
        self.spin(0.3)
        self.seen = dict.fromkeys(SENSORS, 0)
        self.spin(0.5)
        return [topic for topic, count in self.seen.items() if not count]


@contextlib.contextmanager
def running(folder, package, file, *arguments):
    """Yield a Robot of this launch file, and end it afterwards.

    A process can use one keystore only: Cyclone DDS remembers the first one. Give every robot of a
    test file the same folder.
    """
    if not (folder / 'keys').exists():
        make_keystore(folder / 'keys', simulation=True)
    with open(folder / 'log', 'w') as log:
        process = launch(log, package, file, f'keystore:={folder / "keys"}', *arguments)
    robot = None
    try:
        # When the computer stalls while two processes exchange keys, Cyclone DDS can lose some of their
        # topics for good. Between this process and the robot that says nothing about the robot
        for _ in range(3):
            robot = Robot(folder / 'keys', process)
            unheard = robot.unheard()
            if not unheard:
                break
            print('The test connects again, because it did not hear', *unheard)
            robot.close()
            robot = None
        assert robot, 'the test cannot hear all of the robot'
        yield robot
    finally:
        end(process)
        if robot:
            robot.close()
        for name in ('ROS_SECURITY_KEYSTORE', 'ROS_SECURITY_ENABLE', 'ROS_SECURITY_STRATEGY'):
            os.environ.pop(name)
        print((folder / 'log').read_text()[-6000:])
