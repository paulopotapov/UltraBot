"""One file describes a building, for Gazebo and for the light simulation."""
import xml.etree.ElementTree as ElementTree

import pytest
from ultrabot_simulation import layout as layouts

LIDAR_HEIGHT = 0.35


@pytest.mark.parametrize('name', ['clinic', 'corridor'])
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
