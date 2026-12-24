"""A whole coverage mission in Gazebo: refused, accepted, paused, stopped by the safety chain, resumed
and completed. The coverage that the robot reports is checked against its true path.
"""
import json
import math
import os
import tempfile
import unittest

import rclpy
from geometry_msgs.msg import Point32, Pose2D
from rclpy.qos import DurabilityPolicy, QoSProfile
from ultrabot_interfaces.msg import MissionStatus
from ultrabot_interfaces.srv import ControlMission, RequestMission
from ultrabot_navigation.testing import NavigationProbe, description

LOGS = tempfile.mkdtemp()
ROOM = ((1.5, 0.95), (3.9, 0.95), (3.9, 2.35), (1.5, 2.35))  # room A, beside the bed
LANE_WIDTH = 0.5


def generate_test_description():
    return description('ultrabot_missions', 'virtual_robot.launch.py', log_directory=LOGS)


class TestCompleteMission(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        rclpy.init()
        cls.probe = NavigationProbe()
        cls.status, cls.path = MissionStatus(), []
        cls.probe.create_subscription(
            MissionStatus, 'mission_status', lambda m: setattr(cls, 'status', m),
            QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL))
        cls.probe.wait_until_ready()

    @classmethod
    def tearDownClass(cls):
        rclpy.shutdown()

    def request(self, mission_id, corners=None, waypoints=()):
        x0, y0, _ = self.probe.start
        request = RequestMission.Request(
            mission_id=mission_id, requested_by='test', lane_width=LANE_WIDTH,
            type=RequestMission.Request.COVERAGE if corners else RequestMission.Request.WAYPOINTS)
        request.area.points = [Point32(x=x - x0, y=y - y0) for x, y in corners or ()]
        request.waypoints = [Pose2D(x=x - x0, y=y - y0) for x, y in waypoints]
        return self.probe.call(RequestMission, 'request_mission', request)

    def control(self, mission_id, command):
        return self.probe.call(ControlMission, 'control_mission', ControlMission.Request(
            mission_id=mission_id, command=getattr(ControlMission.Request, command)))

    def wait(self, seconds, condition):
        """Wait, and remember where the robot really was while it was treating."""
        def step():
            if self.status.treatment_simulated:
                self.path.append(self.probe.true_position()[:2])
            return condition()
        return self.probe.spin(seconds, step)

    def assert_still(self):
        self.assertTrue(self.probe.spin(3, lambda: abs(self.probe.speed) < 0.005))
        before = self.probe.true_position()
        self.probe.spin(3)
        after = self.probe.true_position()
        self.assertLess(math.hypot(after[0] - before[0], after[1] - before[1]), 0.02)

    def test_1_refuses(self):
        wall = self.request('into-the-wall', waypoints=[(4.0, 1.0)])
        self.assertFalse(wall.accepted)
        self.assertIn('does not fit', wall.reason)
        outside = self.request('outside', corners=((20, 20), (22, 20), (22, 22)))
        self.assertFalse(outside.accepted)
        self.assertIn('fits nowhere', outside.reason)

    def test_2_covers_a_room(self):
        self.assertTrue(self.request('room-a', corners=ROOM).accepted)
        self.assertFalse(self.request('second', corners=ROOM).accepted)

        self.assertTrue(self.wait(120, lambda: self.status.area_covered_ratio > 0.1))
        self.assertTrue(self.control('room-a', 'PAUSE').accepted)
        self.assert_still()
        self.assertEqual(self.status.state, 'PAUSED')
        self.assertFalse(self.status.treatment_simulated)
        self.assertTrue(self.control('room-a', 'RESUME').accepted)

        self.assertTrue(self.wait(120, lambda: self.status.area_covered_ratio > 0.3))
        self.probe.hold_deadman(False)
        self.assertTrue(self.probe.spin(3, lambda: self.status.state == 'INTERRUPTED'))
        self.assert_still()
        self.assertFalse(self.control('room-a', 'RESUME').accepted)
        self.probe.hold_deadman(True)
        self.assertTrue(self.probe.spin(10, lambda: self.probe.reset().success))
        self.assert_still()  # the operator released the stop, but nobody resumed the mission
        self.assertEqual(self.status.state, 'INTERRUPTED')
        self.assertTrue(self.control('room-a', 'RESUME').accepted)

        self.assertTrue(self.wait(400, lambda: self.status.state in ('COMPLETED', 'FAILED')))
        self.assertEqual(self.status.state, 'COMPLETED', self.status.detail)
        self.assertEqual(self.status.skipped, 0)
        self.assertGreater(self.status.area_covered_ratio, 0.85)
        self.check_record()

    def check_record(self):
        """What the robot calls covered must lie near where it really was."""
        with open(os.path.join(LOGS, 'coverage_room-a.json')) as file:
            record = json.load(file)
        x0, y0, _ = self.probe.start
        wrong = covered = 0
        for i, row in enumerate(record['rows_from_the_bottom']):
            for j, cell in enumerate(row):
                if cell != '#':
                    continue
                covered += 1
                x = record['origin'][0] + (j + 0.5) * record['resolution'] + x0
                y = record['origin'][1] + (i + 0.5) * record['resolution'] + y0
                near = min(math.hypot(x - a, y - b) for a, b in self.path)
                wrong += near > LANE_WIDTH / 2 + 0.1
        print(f'reported {self.status.area_covered_ratio:.3f}, {wrong} of {covered} cells not near the path')
        self.assertLess(wrong / covered, 0.03)

    def test_3_cancels(self):
        self.assertFalse(self.request('room-a', corners=ROOM).accepted, 'the same id twice')
        self.assertTrue(self.request('walk', waypoints=[(2.2, 3.2), (6.0, 3.2)]).accepted)
        self.assertTrue(self.probe.spin(60, lambda: self.probe.speed > 0.1))
        self.assertTrue(self.control('walk', 'CANCEL').accepted)
        self.assert_still()
        self.assertEqual(self.status.state, 'CANCELLED')
        self.assertFalse(self.control('walk', 'RESUME').accepted)

    def test_4_nothing_unexpected_publishes(self):
        from ultrabot_safety.graph_audit import read_graph
        from ultrabot_safety.topics import violations
        # The tests' own probe can publish on two of them
        graph = {topic: [name for name in names if name != 'navigation_probe']
                 for topic, names in read_graph(self.probe).items()}
        self.assertEqual(violations(graph), [])
        topics = [name for name, _ in self.probe.get_topic_names_and_types()]
        self.assertFalse([name for name in topics if 'uv' in name.lower() or 'emitter' in name.lower()])
