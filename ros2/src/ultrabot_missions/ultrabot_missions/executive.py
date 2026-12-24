"""Decides whether to accept a mission, and runs it.

A client asks for an objective; this node may refuse, and says why. It drives only by giving goals
to Nav2: it publishes no velocity, releases no safety stop and drives no emitter. After a stop it
waits for an explicit RESUME, even when the stop was released.
"""
import json
import math
import os
import re
import time

import rclpy
from geometry_msgs.msg import Pose2D
from nav_msgs.msg import OccupancyGrid
from rclpy.node import Node
from rclpy.qos import DurabilityPolicy, QoSProfile
from std_msgs.msg import Bool
from tf2_ros import Buffer, TransformException, TransformListener
from ultrabot_interfaces.msg import MissionStatus
from ultrabot_interfaces.srv import ControlMission, RequestMission
from ultrabot_navigation.client import Navigator

from ultrabot_missions import coverage
from ultrabot_missions.mission import IDLE, RUNNING, Mission, Stop

VALID_ID = re.compile(r'[A-Za-z0-9_-]{1,64}')  # it also names a file
LATCHED = QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL)


class Refused(Exception):
    pass


class MissionExecutive(Node):
    def __init__(self, navigator=None):
        super().__init__('mission_executive')
        self._clearance = self.declare_parameter('clearance', 0.42).value
        self._lane_width = self.declare_parameter('lane_width', 0.5).value
        self._lane_limits = self.declare_parameter('lane_width_limits', [0.2, 1.0]).value
        self._max_area = self.declare_parameter('max_area', 200.0).value
        self._max_waypoints = self.declare_parameter('max_waypoints', 100).value
        directory = self.declare_parameter('log_directory', '~/.ros/ultrabot_missions').value
        self._directory = os.path.expanduser(directory)
        os.makedirs(self._directory, exist_ok=True)
        self._log_path = os.path.join(self._directory, 'missions.jsonl')
        self._used_ids = self._read_used_ids()

        self._mission = self._coverage = self._map = self._pose = None
        self._ready = self._stopped = self._deadman = self._going = False
        self._deadman_time = self._pose_time = -math.inf
        self._reported = None
        self._navigator = navigator or Navigator(self)
        self._buffer = Buffer()
        self._listener = TransformListener(self._buffer, self)

        self.create_subscription(OccupancyGrid, 'map', self._on_map, LATCHED)
        self.create_subscription(Bool, 'stack_ready', self._on_ready, LATCHED)
        self.create_subscription(Bool, 'safety_stop', self._on_stop, 10)
        self.create_subscription(Bool, 'deadman_status', self._on_deadman, 10)
        self._status = self.create_publisher(MissionStatus, 'mission_status', LATCHED)
        self.create_service(RequestMission, 'request_mission', self._on_request)
        self.create_service(ControlMission, 'control_mission', self._on_control)
        self.create_timer(0.1, self._tick)
        self.create_timer(1.0, self._publish)
        self._publish()

    # What the robot knows

    def _on_map(self, message):
        info = message.info
        self._map = coverage.Map(
            message.data, info.width, info.height, info.resolution,
            (info.origin.position.x, info.origin.position.y), self._clearance)

    def _on_ready(self, message):
        self._ready = message.data

    def _on_stop(self, message):
        self._stopped = message.data
        self._check_safety()

    def _on_deadman(self, message):
        self._deadman, self._deadman_time = message.data, time.monotonic()
        if not message.data:
            self._check_safety()

    def _update_pose(self):
        try:
            transform = self._buffer.lookup_transform('map', 'base_link', rclpy.time.Time())
        except TransformException:
            return
        age = (self.get_clock().now() - rclpy.time.Time.from_msg(transform.header.stamp)).nanoseconds
        if abs(age) < 1e9:
            rotation, place = transform.transform.rotation, transform.transform.translation
            self._pose = Pose2D(
                x=place.x, y=place.y, theta=2.0 * math.atan2(rotation.z, rotation.w))
            self._pose_time = time.monotonic()

    def _why_not_move(self):
        now = time.monotonic()
        if not self._ready:
            return 'the safety chain is not ready'
        if self._stopped:
            return 'a safety stop is active'
        # agv-platform keeps the last deadman state for ever when its publisher dies
        if not self._deadman or now - self._deadman_time > 1.0:
            return 'the deadman is not held'
        if self._map is None:
            return 'there is no map'
        if now - self._pose_time > 2.0:
            return 'the robot does not know where it is'
        if not self._navigator.available():
            return 'navigation is not available'
        return ''

    # Requests

    def _on_request(self, request, response):
        try:
            self._accept(request)
            response.accepted = True
        except Refused as refusal:
            response.reason = str(refusal)
            self._log('refused', mission_id=request.mission_id[:64],
                      requested_by=request.requested_by[:64], reason=response.reason)
        return response

    def _accept(self, request):
        if not VALID_ID.fullmatch(request.mission_id):
            raise Refused('mission_id must be 1 to 64 letters, digits, - or _')
        if request.mission_id in self._used_ids:
            raise Refused('this mission_id was used before')
        if self._mission and self._mission.active:
            raise Refused(f'mission {self._mission.mission_id} is not finished')
        obstacle = self._why_not_move()
        if obstacle:
            raise Refused(obstacle)
        if request.type == RequestMission.Request.COVERAGE:
            stops, covered = self._plan_coverage(request)
        elif request.type == RequestMission.Request.WAYPOINTS:
            stops, covered = self._plan_waypoints(request), None
        else:
            raise Refused('unknown type of mission')
        self._used_ids.add(request.mission_id)
        self._mission = Mission(request.mission_id, request.requested_by[:64], stops)
        self._coverage, self._going = covered, False
        self._log('accepted', stops=len(stops))
        self._publish()

    def _plan_waypoints(self, request):
        points = [(p.x, p.y, p.theta) for p in request.waypoints]
        if not 1 <= len(points) <= self._max_waypoints:
            raise Refused(f'between 1 and {self._max_waypoints} waypoints are needed')
        if not all(math.isfinite(value) for point in points for value in point):
            raise Refused('a waypoint is not a number')
        for i, (x, y, _) in enumerate(points):
            if not self._map.can_stand(x, y):
                raise Refused(f'the robot does not fit at waypoint {i}, or it is not on the map')
        return [Stop(*point) for point in points]

    def _plan_coverage(self, request):
        polygon = [(float(p.x), float(p.y)) for p in request.area.points]
        if not 3 <= len(polygon) <= 100:
            raise Refused('the area needs 3 to 100 corners')
        if not all(math.isfinite(value) for point in polygon for value in point):
            raise Refused('a corner is not a number')
        if coverage.crosses_itself(polygon):
            raise Refused('the outline of the area crosses itself')
        size = abs(coverage.signed_area(polygon))
        if not 0.1 <= size <= self._max_area:
            raise Refused(f'the area must be 0.1 to {self._max_area:g} m2')
        width = float(request.lane_width) or self._lane_width
        if not self._lane_limits[0] <= width <= self._lane_limits[1]:  # NaN is refused here too
            raise Refused('lane_width must be {:g} to {:g} m'.format(*self._lane_limits))
        lanes = coverage.plan(self._map, polygon, width)
        if not lanes:
            raise Refused('the robot fits nowhere in this area')
        stops = []
        for (x1, y1), (x2, y2) in lanes:
            yaw = math.atan2(y2 - y1, x2 - x1)
            stops += [Stop(x1, y1, yaw), Stop(x2, y2, yaw, treat=True)]
        return stops, coverage.Coverage(self._map, polygon, width / 2)

    def _on_control(self, request, response):
        mission, commands = self._mission, ControlMission.Request
        if mission is None or mission.mission_id != request.mission_id:
            response.reason = 'this is not the current mission'
        elif request.command == commands.PAUSE:
            response.reason = mission.pause()
        elif request.command == commands.RESUME:
            response.reason = mission.resume(self._why_not_move())
        elif request.command == commands.CANCEL:
            response.reason = mission.cancel()
        else:
            response.reason = 'unknown command'
        response.accepted = not response.reason
        self._after_change()
        return response

    # Running

    def _check_safety(self):
        if self._mission and self._mission.active:
            obstacle = self._why_not_move()
            if obstacle:
                self._mission.interrupt(obstacle)
                self._after_change()

    def _tick(self):
        self._update_pose()
        self._check_safety()
        mission = self._mission
        if mission is None or mission.state != RUNNING:
            return
        if self._going and self._navigator.result is not None:
            self._going = False
            if self._navigator.result == 'succeeded':
                mission.arrived()
            else:
                mission.not_reached()
            if self._coverage:
                self._coverage.lift()
        elif self._going and self._coverage and mission.stop.treat:
            self._coverage.pass_over(self._pose.x, self._pose.y)
        if mission.state == RUNNING and not self._going:
            stop = mission.stop
            self._navigator.go(stop.x, stop.y, stop.yaw)
            self._going = True
        self._after_change()

    def _after_change(self):
        mission = self._mission
        if mission is None:
            return
        if mission.state != RUNNING and self._going:
            self._navigator.cancel()
            self._going = False
            if self._coverage:
                self._coverage.lift()
        now = (mission.mission_id, mission.state, mission.detail, mission.index)
        if now != self._reported:
            self._reported = now
            self._log('state')
            if not mission.active and self._coverage:
                self._write_coverage()
            self._publish()

    # Reports

    def _publish(self):
        status = MissionStatus(state=IDLE)
        status.stamp = self.get_clock().now().to_msg()
        mission = self._mission
        if mission:
            status.mission_id, status.state = mission.mission_id, mission.state
            status.detail, status.waypoint = mission.detail, mission.index
            status.waypoint_count, status.skipped = len(mission.stops), len(mission.skipped)
            status.area_covered_ratio = self._coverage.ratio if self._coverage else 0.0
            status.treatment_simulated = (
                mission.state == RUNNING and self._going and mission.stop.treat)
        self._status.publish(status)

    def _log(self, event, **more):
        entry = {'time': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()), 'event': event}
        if event != 'refused' and self._mission:
            mission = self._mission
            entry.update(
                mission_id=mission.mission_id, requested_by=mission.requested_by,
                state=mission.state, detail=mission.detail, waypoint=mission.index,
                skipped=mission.skipped)
            if self._coverage:
                entry['area_covered_ratio'] = round(self._coverage.ratio, 3)
        entry.update(more)
        with open(self._log_path, 'a') as file:
            file.write(json.dumps(entry) + '\n')
        self.get_logger().info(json.dumps(entry))

    def _write_coverage(self):
        path = os.path.join(self._directory, f'coverage_{self._mission.mission_id}.json')
        with open(path, 'w') as file:
            json.dump(self._coverage.record(), file, indent=1)

    def _read_used_ids(self):
        used = set()
        if os.path.exists(self._log_path):
            with open(self._log_path) as file:
                for line in file:
                    try:
                        entry = json.loads(line)
                    except ValueError:
                        continue  # half a line, from a loss of power
                    if entry.get('event') == 'accepted':
                        used.add(entry.get('mission_id'))
        return used


def main():
    rclpy.init()
    try:
        rclpy.spin(MissionExecutive())
    except (KeyboardInterrupt, rclpy.executors.ExternalShutdownException):
        pass
