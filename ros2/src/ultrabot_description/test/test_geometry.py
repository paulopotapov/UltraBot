import os
import xml.etree.ElementTree as ElementTree

import xacro
import yaml
from ament_index_python.packages import get_package_share_directory

SHARE = get_package_share_directory('ultrabot_description')
with open(os.path.join(SHARE, 'config', 'geometry.yaml')) as file:
    GEOMETRY = yaml.safe_load(file)


def test_every_number_says_where_it_comes_from():
    for name, entry in GEOMETRY.items():
        assert set(entry) == {'value', 'source'}, name
    known = {name for name, entry in GEOMETRY.items() if entry['source'] != 'ASSUMED'}
    assert known == {'wheel_separation', 'wheel_diameter'}, 'update docs/simulation.md too'


def test_wheels_are_those_of_agv_platform():
    with open(os.path.join(get_package_share_directory('somanet'), 'config', 'robot_config.yaml')) as file:
        upstream = yaml.safe_load(file)['robot']
    assert upstream['distance_wheels'] == GEOMETRY['wheel_separation']['value']
    assert upstream['wheel_diameter'] == GEOMETRY['wheel_diameter']['value']


def test_model_is_valid_and_has_no_emitter():
    for gazebo in ('false', 'true'):
        document = xacro.process_file(
            os.path.join(SHARE, 'urdf', 'ultrabot.urdf.xacro'), mappings={'gazebo': gazebo})
        root = ElementTree.fromstring(document.toxml())
        links = {link.get('name') for link in root.iter('link')}
        assert links == {'base_link', 'body_link', 'left_wheel_link', 'right_wheel_link', 'front_caster_link',
                         'rear_caster_link', 'lidar_link', 'imu_link'}
        assert (len(list(root.iter('sensor'))) == 2) == (gazebo == 'true')
