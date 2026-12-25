"""Things that are not on the map, with keys and all safety nodes. One robot at a time."""
import math
import os
import subprocess

import pytest
from ultrabot_navigation.testing import SIMULATORS, go, navigating, room, start_moving
from ultrabot_simulation import layout as layouts


@pytest.fixture(scope='module')
def folder(tmp_path_factory):
    return tmp_path_factory.mktemp('robot')


@pytest.mark.parametrize('simulator', SIMULATORS)
def test_it_goes_round_something_new_and_gives_up_at_a_closed_door(folder, simulator):
    with navigating(folder, simulator, 'clinic_changed') as robot:
        result, smallest = go(robot, 6.2, 3.2)
        assert result == 'succeeded' and 0.02 < smallest < 0.3
        result, smallest = go(robot, 6.2, 1.2, seconds=300)
        assert result == 'aborted' and robot.navigator.recoveries > 0 and smallest > 0.0
        assert robot.place[1] > 2.4  # on this side of the door
        result, smallest = go(robot, 4.0, 5.2)  # it still works
        assert result == 'succeeded' and smallest > 0.0
        assert not robot.stop


if 'gazebo' in SIMULATORS:
    def test_it_stops_for_something_that_appears_in_front(folder):
        with navigating(folder, 'gazebo', 'clinic') as robot:
            start_moving(robot)
            robot.spin(3)
            box = (robot.place[0] + 1.0, 3.2, 0.2, 1.4)  # across the corridor, 0.6 m in front of the body
            put_box(robot, *box)
            x, y, length, width = box
            robot.layout['boxes']['surprise'] = [x, y, length, width, 1.0]
            robot.lines = layouts.segments(robot.layout, 0.35)
            smallest = math.inf
            for _ in range(100):  # it brakes, then tries its recoveries
                robot.spin(0.2)
                smallest = min(smallest, room(robot))
            print('smallest room', smallest, 'at', robot.place, 'box at', box)
            assert 0.02 < smallest < 0.5 and robot.place[0] < x - length / 2
            assert not robot.stop


def put_box(robot, x, y, length, width):
    shape = f'<geometry><box><size>{length} {width} 1</size></box></geometry>'
    model = (f'<sdf version="1.9"><model name="surprise"><static>true</static><link name="l"><collision name="c">'
             f'{shape}</collision><visual name="v">{shape}</visual></link></model></sdf>')
    env = {name: value for name, value in os.environ.items() if 'ROS_SECURITY' not in name}
    env.setdefault('GZ_PARTITION', f'ultrabot_{robot.process.pid}')  # as in simulation.launch.py
    subprocess.run(['ros2', 'run', 'ros_gz_sim', 'create', '-world', 'ultrabot', '-string', model,
                    '-x', str(x), '-y', str(y), '-z', '0.5'], check=True, timeout=30, env=env)
