"""One file describes a building, for Gazebo and for the light simulation."""
import math
import xml.etree.ElementTree as ElementTree

import pytest
from ultrabot_simulation import layout as layouts

LIDAR_HEIGHT = 0.35


@pytest.mark.parametrize('name', ['clinic', 'corridor', 'clinic_changed'])
def test_the_world_has_every_wall_and_box(name):
    layout = layouts.load(name)
    models = {model.get('name') for model in ElementTree.fromstring(layouts.world(layout)).iter('model')}
    assert models == {'floor', *layout['boxes'], *(f'wall_{i}' for i in range(len(layout['walls'])))}


def test_a_flat_lidar_sees_only_what_is_at_its_height():
    layout = layouts.load('corridor')
    hidden = {name for name in layout['boxes']
              if len(layouts.segments({**layout, 'walls': [], 'boxes': {name: layout['boxes'][name]}},
                                      LIDAR_HEIGHT)) == 0}
    assert hidden == {'table_top', 'threshold_box'}
    assert layouts.segments({**layout, 'boxes': {}}, 2.0) == []  # above the walls


@pytest.mark.parametrize('name', ['clinic', 'corridor'])
def test_the_tour_keeps_away_from_everything(name):
    layout = layouts.load(name)
    # Also from what the lidar does not see. The body reaches 0.37 m from the middle when it turns
    boxes = {box: [*numbers[:4], 1.0] for box, numbers in layout['boxes'].items()}
    lines = layouts.segments({**layout, 'boxes': boxes}, LIDAR_HEIGHT)
    way = [layout['start'][:2], *layout['tour']]
    for (x1, y1), (x2, y2) in zip(way, way[1:]):
        for i in range(51):
            point = x1 + (x2 - x1) * i / 50, y1 + (y2 - y1) * i / 50
            assert min(distance(point, line) for line in lines) > 0.38, point


def distance(point, line):
    x1, y1, x2, y2 = line
    dx, dy = x2 - x1, y2 - y1
    t = max(0.0, min(1.0, ((point[0] - x1) * dx + (point[1] - y1) * dy) / (dx * dx + dy * dy)))
    return math.dist(point, (x1 + t * dx, y1 + t * dy))
