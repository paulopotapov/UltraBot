import os

from ament_index_python.packages import get_package_share_directory

from ultrabot_navigation import map_quality
from ultrabot_simulation import layout as layouts


def test_saved_map_is_the_clinic():
    path = os.path.join(get_package_share_directory('ultrabot_navigation'), 'maps', 'clinic.yaml')
    layout = layouts.load('clinic')
    points = map_quality.occupied_points(path)
    segments = layouts.segments(layout)
    assert map_quality.true_share(points, segments, layout['start']) > 0.95
    assert map_quality.seen_share(points, segments, layout['start']) > 0.8
