import os

from ament_index_python.packages import get_package_share_directory
from ultrabot_localization import map_quality
from ultrabot_simulation import layout as layouts

LIDAR_HEIGHT = 0.35


def test_the_saved_map_is_the_clinic():
    path = os.path.join(get_package_share_directory('ultrabot_localization'), 'maps', 'clinic.yaml')
    layout = layouts.load('clinic')
    points, lines = map_quality.occupied_points(path), layouts.segments(layout, LIDAR_HEIGHT)
    assert map_quality.true_share(points, lines, layout['start']) > 0.95
    # No scanner sees the backs of the furniture against the walls, or the walls behind it
    assert map_quality.seen_share(points, lines, layout['start']) > 0.75


def test_a_shifted_map_is_noticed():
    path = os.path.join(get_package_share_directory('ultrabot_localization'), 'maps', 'clinic.yaml')
    layout = layouts.load('clinic')
    x, y, yaw = layout['start']
    points, lines = map_quality.occupied_points(path), layouts.segments(layout, LIDAR_HEIGHT)
    assert map_quality.true_share(points, lines, (x + 0.3, y + 0.3, yaw)) < 0.7
