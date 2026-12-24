"""The mission node against a pretended robot: what it refuses, and what it does on a stop."""
import json
import time

import pytest
import rclpy
from geometry_msgs.msg import Point32, Pose2D, TransformStamped
from nav_msgs.msg import OccupancyGrid
from rclpy.executors import SingleThreadedExecutor
from rclpy.qos import DurabilityPolicy, QoSProfile
from std_msgs.msg import Bool
from tf2_ros import TransformBroadcaster
from ultrabot_interfaces.srv import ControlMission, RequestMission

from ultrabot_missions.executive import MissionExecutive

PAUSE, RESUME, CANCEL = (
    ControlMission.Request.PAUSE, ControlMission.Request.RESUME, ControlMission.Request.CANCEL)


class FakeNavigator:
    def __init__(self):
        self.goals, self.cancelled, self.result = [], 0, 'idle'

    def available(self):
        return True

    def go(self, x, y, yaw):
        self.goals.append((x, y))
        self.result = None

    def cancel(self):
        self.cancelled += 1


class Robot:
    def __init__(self, directory):
        self.node = rclpy.create_node('pretended_robot')
        self.navigator = FakeNavigator()
        self.missions = MissionExecutive(self.navigator)
        self.missions._directory = str(directory)
        self.missions._log_path = str(directory / 'missions.jsonl')
        self.missions._used_ids = set()
        self.executor = SingleThreadedExecutor()
        for node in (self.node, self.missions):
            self.executor.add_node(node)
        latched = QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL)
        self.ready = self.node.create_publisher(Bool, 'stack_ready', latched)
        self.stop = self.node.create_publisher(Bool, 'safety_stop', 10)
        self.deadman = self.node.create_publisher(Bool, 'deadman_status', 10)
        self.map = self.node.create_publisher(OccupancyGrid, 'map', latched)
        self.tf = TransformBroadcaster(self.node)
        self.x, self.held, self.located = 1.0, True, True
        self.node.create_timer(0.05, self._live)
        grid = OccupancyGrid()
        grid.info.resolution, grid.info.width, grid.info.height = 0.05, 80, 60
        grid.info.origin.orientation.w = 1.0
        grid.data = [0] * (80 * 60)
        self.map.publish(grid)
        self.ready.publish(Bool(data=True))

    def _live(self):
        if self.held is not None:
            self.deadman.publish(Bool(data=self.held))
        if self.located:
            transform = TransformStamped()
            transform.header.stamp = self.node.get_clock().now().to_msg()
            transform.header.frame_id, transform.child_frame_id = 'map', 'base_link'
            transform.transform.translation.x = self.x
            transform.transform.translation.y = 1.5
            transform.transform.rotation.w = 1.0
            self.tf.sendTransform(transform)

    def spin(self, seconds, until=lambda: False):
        end = time.monotonic() + seconds
        while time.monotonic() < end and not until():
            self.executor.spin_once(timeout_sec=0.02)
        return until()

    @property
    def state(self):
        return self.missions._mission and self.missions._mission.state

    def request(self, mission_id='m1', **fields):
        fields.setdefault('type', RequestMission.Request.WAYPOINTS)
        if fields['type'] == RequestMission.Request.WAYPOINTS:
            fields.setdefault('waypoints', [Pose2D(x=1.0, y=1.5), Pose2D(x=3.0, y=1.5)])
        return self.missions._on_request(
            RequestMission.Request(mission_id=mission_id, **fields), RequestMission.Response())

    def cover(self, corners, mission_id='c1', **fields):
        request = {'type': RequestMission.Request.COVERAGE, **fields}
        request['area'] = request.get('area') or _polygon(corners)
        return self.request(mission_id, **request)

    def control(self, command, mission_id='m1'):
        return self.missions._on_control(
            ControlMission.Request(mission_id=mission_id, command=command), ControlMission.Response())


def _polygon(corners):
    from geometry_msgs.msg import Polygon
    return Polygon(points=[Point32(x=float(x), y=float(y)) for x, y in corners])


@pytest.fixture
def robot(tmp_path):
    rclpy.init()
    robot = Robot(tmp_path)
    assert robot.spin(10, lambda: not robot.missions._why_not_move())
    yield robot
    # Otherwise its latched messages reach the next test
    for node in (robot.node, robot.missions):
        node.destroy_node()
    rclpy.shutdown()


def test_runs_the_waypoints_in_order_and_logs(robot, tmp_path):
    assert robot.request().accepted
    for i in range(2):
        assert robot.spin(2, lambda: len(robot.navigator.goals) == i + 1)
        robot.navigator.result = 'succeeded'
    assert robot.spin(2, lambda: robot.state == 'COMPLETED')
    assert robot.navigator.goals == [(1.0, 1.5), (3.0, 1.5)]
    entries = [json.loads(line) for line in (tmp_path / 'missions.jsonl').read_text().splitlines()]
    assert entries[0]['event'] == 'accepted' and entries[-1]['state'] == 'COMPLETED'
    assert robot.missions._read_used_ids() == {'m1'}
    assert robot.request().reason == 'this mission_id was used before'


SQUARE = [(0.5, 0.5), (3.5, 0.5), (3.5, 2.5), (0.5, 2.5)]


@pytest.mark.parametrize('ask, reason', [
    (lambda r: r.request(''), 'mission_id'),
    (lambda r: r.request('../../etc/passwd'), 'mission_id'),
    (lambda r: r.request(type=9), 'unknown type'),
    (lambda r: r.request(waypoints=[]), 'waypoints are needed'),
    (lambda r: r.request(waypoints=[Pose2D(x=1.0, y=1.5)] * 101), 'waypoints are needed'),
    (lambda r: r.request(waypoints=[Pose2D(x=float('nan'))]), 'not a number'),
    (lambda r: r.request(waypoints=[Pose2D(x=0.1, y=0.1)]), 'does not fit'),
    (lambda r: r.request(waypoints=[Pose2D(x=1e9, y=1.0)]), 'does not fit'),
    (lambda r: r.cover(SQUARE[:2]), 'corners'),
    (lambda r: r.cover([(0, 0), (float('inf'), 0), (1, 1)]), 'not a number'),
    (lambda r: r.cover([SQUARE[0], SQUARE[2], SQUARE[1], SQUARE[3]]), 'crosses itself'),
    (lambda r: r.cover([(0, 0), (1000, 0), (1000, 1000), (0, 1000)]), 'must be 0.1 to'),
    (lambda r: r.cover([(10, 10), (12, 10), (12, 12), (10, 12)]), 'fits nowhere'),
    (lambda r: r.cover(SQUARE, lane_width=-1.0), 'lane_width'),
    (lambda r: r.cover(SQUARE, lane_width=float('nan')), 'lane_width'),
])
def test_refuses_what_it_cannot_do(robot, ask, reason):
    response = ask(robot)
    assert not response.accepted
    assert reason in response.reason
    robot.spin(0.3)
    assert robot.navigator.goals == []


def test_one_mission_at_a_time(robot):
    assert robot.request('m1').accepted
    assert 'not finished' in robot.request('m2').reason
    assert not robot.control(CANCEL, 'm2').accepted


def test_stop_interrupts_and_releasing_it_does_not_resume(robot):
    assert robot.request().accepted
    assert robot.spin(2, lambda: len(robot.navigator.goals) == 1)
    robot.stop.publish(Bool(data=True))
    assert robot.spin(2, lambda: robot.state == 'INTERRUPTED')
    assert robot.navigator.cancelled == 1
    assert robot.control(RESUME).reason == 'a safety stop is active'
    robot.stop.publish(Bool(data=False))
    robot.spin(1.0)
    assert robot.state == 'INTERRUPTED' and len(robot.navigator.goals) == 1
    assert robot.control(RESUME).accepted
    assert robot.spin(2, lambda: len(robot.navigator.goals) == 2)


@pytest.mark.parametrize('lose, reason', [
    (lambda r: setattr(r, 'held', None), 'the deadman is not held'),  # its node died
    (lambda r: setattr(r, 'held', False), 'the deadman is not held'),
    (lambda r: setattr(r, 'located', False), 'the robot does not know where it is'),
    (lambda r: r.ready.publish(Bool(data=False)), 'the safety chain is not ready'),
])
def test_loss_of_a_condition_interrupts_and_prevents_new_missions(robot, lose, reason):
    assert robot.request().accepted
    robot.spin(0.3)
    lose(robot)
    assert robot.spin(5, lambda: robot.state == 'INTERRUPTED')
    assert robot.missions._mission.detail == reason
    assert robot.control(CANCEL).accepted
    assert robot.request('m2').reason == reason


def test_pause_resume_cancel(robot):
    assert robot.request().accepted
    robot.spin(0.3)
    assert robot.control(PAUSE).accepted
    assert robot.navigator.cancelled == 1
    robot.spin(0.5)
    assert len(robot.navigator.goals) == 1
    assert robot.control(RESUME).accepted
    robot.spin(0.3)
    assert len(robot.navigator.goals) == 2
    assert robot.control(CANCEL).accepted
    assert robot.navigator.cancelled == 2
    assert not robot.control(RESUME).accepted


def test_coverage_is_measured_and_recorded(robot, tmp_path):
    assert robot.cover(SQUARE).accepted
    assert robot.spin(2, lambda: robot.navigator.goals), robot.missions._mission
    robot.navigator.result = 'succeeded'  # at the start of the first lane
    assert robot.spin(2, lambda: len(robot.navigator.goals) == 2)
    for i in range(20):
        robot.x = 1.0 + 0.05 * i
        robot.spin(0.1)
    assert 0.05 < robot.missions._coverage.ratio < 0.5
    assert robot.control(CANCEL, 'c1').accepted
    record = json.loads((tmp_path / 'coverage_c1.json').read_text())
    assert any('#' in row for row in record['rows_from_the_bottom'])


def test_no_velocity_no_release_no_emitter(robot):
    """The node must have no way to move the robot directly, release a stop or drive an emitter."""
    topics = {name for name, _ in robot.missions.get_publisher_names_and_types_by_node(
        'mission_executive', '/')}
    # Whether /rosout is listed depends on the version of ROS
    assert topics - {'/rosout'} == {'/mission_status', '/parameter_events'}
