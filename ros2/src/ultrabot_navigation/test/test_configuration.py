"""The configuration of Nav2 fits the robot model and the limits of agv-platform."""
import json
import os

import yaml
from ament_index_python.packages import get_package_share_directory


def read(package, *path):
    with open(os.path.join(get_package_share_directory(package), *path)) as file:
        return yaml.safe_load(file)


NAV2 = {name: node['ros__parameters'] for name, node in read(
    'ultrabot_navigation', 'config', 'navigation.yaml').items() if 'ros__parameters' in node}
COSTMAPS = [read('ultrabot_navigation', 'config', 'navigation.yaml')[name][name]['ros__parameters']
            for name in ('local_costmap', 'global_costmap')]
GEOMETRY = {name: entry['value'] for name, entry in read(
    'ultrabot_description', 'config', 'geometry.yaml').items()}


def test_the_footprint_covers_the_body_and_the_wheels():
    length = GEOMETRY['body_length'] / 2
    width = max(GEOMETRY['body_width'], GEOMETRY['wheel_separation'] + GEOMETRY['wheel_width']) / 2
    for costmap in COSTMAPS:
        corners = json.loads(costmap['footprint'])
        assert {(x > 0, y > 0) for x, y in corners} == {(a, b) for a in (True, False) for b in (True, False)}
        assert all(length <= abs(x) < length + 0.05 and width <= abs(y) < width + 0.05 for x, y in corners)
        assert costmap['inflation_layer']['inflation_radius'] > max((x * x + y * y) ** 0.5 for x, y in corners)


def test_every_speed_stays_inside_what_the_supervisor_accepts():
    """From full reverse to full ahead: 0.2 m/s and 0.4 rad/s, see B5 in docs/blockers.md."""
    smoother = NAV2['velocity_smoother']
    ahead, _, left = smoother['max_velocity']
    back, _, right = smoother['min_velocity']
    assert ahead - back < 0.2 and left - right < 0.4
    assert NAV2['controller_server']['FollowPath']['desired_linear_vel'] <= ahead
