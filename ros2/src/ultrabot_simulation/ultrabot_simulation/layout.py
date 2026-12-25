"""Turns a layout file (worlds/*.yaml) into a Gazebo world or into walls for the virtual lidar."""
import math
import os

import yaml
from ament_index_python.packages import get_package_share_directory


def load(name):
    path = os.path.join(get_package_share_directory('ultrabot_simulation'), 'worlds', f'{name}.yaml')
    with open(path) as file:
        layout = yaml.safe_load(file)
    if 'like' in layout:  # another building with more in it
        other = load(layout['like'])
        return {**other, 'boxes': {**other['boxes'], **layout['more_boxes']}}
    return layout


def _box_of(numbers):
    """x, y of the centre, length, width, height, and the height of its underside."""
    x, y, length, width, height, *bottom = numbers
    return x, y, length, width, height, bottom[0] if bottom else 0.0


def segments(layout, lidar_height):
    """Lines that a flat lidar sees: the middle of each wall and the sides of the boxes at its height."""
    lines = []
    if lidar_height <= layout['wall_height']:
        lines += [tuple(map(float, wall)) for wall in layout['walls']]
    for x, y, length, width, height, bottom_z in map(_box_of, layout['boxes'].values()):
        if not bottom_z <= lidar_height <= bottom_z + height:
            continue
        left, right, bottom, top = x - length / 2, x + length / 2, y - width / 2, y + width / 2
        lines += [(left, bottom, right, bottom), (right, bottom, right, top),
                  (right, top, left, top), (left, top, left, bottom)]
    return lines


def _box(name, x, y, z, yaw, size, colour):
    size = ' '.join(f'{value:.3f}' for value in size)
    shape = f'<geometry><box><size>{size}</size></box></geometry>'
    return (f'<model name="{name}"><static>true</static><pose>{x:.3f} {y:.3f} {z:.3f} 0 0 {yaw:.5f}</pose>'
            f'<link name="link"><collision name="c">{shape}</collision><visual name="v">{shape}'
            f'<material><ambient>{colour} 1</ambient><diffuse>{colour} 1</diffuse></material>'
            '</visual></link></model>')


def world(layout):
    height, thickness = layout['wall_height'], layout['wall_thickness']
    models = []
    for i, (x1, y1, x2, y2) in enumerate(layout['walls']):
        length = math.hypot(x2 - x1, y2 - y1) + thickness
        models.append(_box(f'wall_{i}', (x1 + x2) / 2, (y1 + y2) / 2, height / 2,
                           math.atan2(y2 - y1, x2 - x1), (length, thickness, height), '0.8 0.8 0.75'))
    for name, box in layout['boxes'].items():
        x, y, length, width, box_height, bottom = _box_of(box)
        models.append(_box(name, x, y, bottom + box_height / 2, 0.0, (length, width, box_height), '0.4 0.5 0.7'))
    plugins = ''.join(
        f'<plugin filename="gz-sim-{file}-system" name="gz::sim::systems::{name}">{body}</plugin>'
        for file, name, body in (
            ('physics', 'Physics', ''), ('user-commands', 'UserCommands', ''),
            ('scene-broadcaster', 'SceneBroadcaster', ''), ('imu', 'Imu', ''),
            ('sensors', 'Sensors', '<render_engine>ogre2</render_engine>')))
    return f"""<?xml version="1.0"?>
<sdf version="1.9"><world name="ultrabot">
<physics name="step" type="ignored"><max_step_size>0.004</max_step_size>
<real_time_factor>1.0</real_time_factor></physics>
{plugins}
<light name="sun" type="directional"><pose>0 0 10 0 0 0</pose><cast_shadows>false</cast_shadows>
<direction>-0.4 0.2 -0.9</direction></light>
<model name="floor"><static>true</static><link name="link">
<collision name="c"><geometry><plane><normal>0 0 1</normal></plane></geometry></collision>
<visual name="v"><geometry><plane><normal>0 0 1</normal><size>40 40</size></plane></geometry></visual>
</link></model>
{chr(10).join(models)}
</world></sdf>
"""
