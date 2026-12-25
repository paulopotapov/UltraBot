"""The robot drives by itself in both simulators, with keys and all safety nodes."""
import math

import pytest
from std_srvs.srv import SetBool
from ultrabot_navigation.testing import SIMULATORS, go, navigating, off, start_moving


@pytest.fixture(scope='module')
def folder(tmp_path_factory):
    return tmp_path_factory.mktemp('robot')


@pytest.fixture(scope='module', params=SIMULATORS)
def clinic(request, folder):
    with navigating(folder, request.param, 'clinic') as robot:
        yield robot


def test_it_reaches_its_goals(clinic):
    for goal in ((2.2, 1.2, 1.57), (4.0, 5.2, 1.57), (3.0, 3.2, 0.0)):  # room A, the ward, the corridor
        result, smallest = go(clinic, *goal)
        distance, turn = off(clinic, *goal)
        print('off by', distance, turn)
        assert result == 'succeeded' and distance < 0.2 and turn < 0.2
        assert smallest > 0.05  # half a wall
    assert not clinic.stop


def test_it_refuses_places_where_it_cannot_be(clinic):
    before = clinic.place
    for place in ((0.8, 2.4), (20.0, 3.2)):  # in a wall, outside
        assert go(clinic, *place)[0] == 'aborted'
    assert math.dist(before[:2], clinic.place[:2]) < 0.6  # the recoveries move it a little


def test_it_stops_when_the_goal_is_cancelled(clinic):
    start_moving(clinic)
    clinic.navigator.cancel()
    assert clinic.spin(3, lambda: abs(clinic.speed) < 1e-3)
    assert clinic.navigator.result == 'canceled'


def test_it_stops_without_its_scanner(clinic):
    start_moving(clinic)
    assert clinic.fault('lidar', 'unavailable')
    assert clinic.spin(3, lambda: abs(clinic.speed) < 1e-3)
    before = clinic.place
    clinic.spin(3)
    assert math.dist(before[:2], clinic.place[:2]) < 0.01
    assert clinic.fault('lidar', 'none')
    clinic.navigator.cancel()
    clinic.spin(5, lambda: clinic.navigator.result)
    clinic.spin(3)  # until it knows its place again
    assert go(clinic, 3.0, 3.2)[0] == 'succeeded'


def test_after_a_stop_it_waits_for_a_new_goal(clinic):
    start_moving(clinic)
    assert clinic.call('operator/hold_button', SetBool.Request(data=False)).success
    assert clinic.spin(2, lambda: abs(clinic.speed) < 1e-3)
    assert clinic.stop
    assert clinic.spin(10, lambda: clinic.navigator.result) and clinic.navigator.result == 'canceled'
    assert clinic.call('operator/hold_button', SetBool.Request(data=True)).success
    before = clinic.place
    assert clinic.spin(10, lambda: clinic.reset() and not clinic.stop), 'the stop was not released'
    clinic.spin(5)
    assert math.dist(before[:2], clinic.place[:2]) < 0.01
    assert go(clinic, 3.0, 3.2)[0] == 'succeeded'


def test_only_one_node_speaks_to_the_arbitrator(clinic):
    names = {info.node_name for info in clinic.node.get_publishers_info_by_topic('cmd_vel_auto')}
    assert names == {'navigation'}
