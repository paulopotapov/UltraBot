import pytest

from ultrabot_missions.mission import (CANCELLED, COMPLETED, FAILED, INTERRUPTED, PAUSED, RUNNING,
                                       Mission, Stop)


def mission(stops=3):
    return Mission('m', 'test', [Stop(i, 0, 0) for i in range(stops)], attempts_allowed=2)


def test_runs_to_the_end():
    m = mission()
    for _ in range(3):
        assert m.state == RUNNING
        m.arrived()
    assert (m.state, m.skipped) == (COMPLETED, [])


def test_place_that_cannot_be_reached_is_left_out_and_reported():
    m = mission()
    m.arrived()
    m.not_reached()
    assert m.index == 1
    m.not_reached()
    assert (m.index, m.skipped) == (2, [1])
    m.arrived()
    assert (m.state, m.detail) == (COMPLETED, '1 places not reached')


def test_most_places_missed_is_a_failure():
    m = mission(2)
    m.not_reached()
    m.not_reached()
    m.arrived()
    assert m.state == FAILED


def test_pause_and_resume_keep_the_place():
    m = mission()
    m.arrived()
    assert m.pause() == ''
    assert m.state == PAUSED
    assert m.resume('') == ''
    assert (m.state, m.index) == (RUNNING, 1)


@pytest.mark.parametrize('before', ['running', 'paused'])
def test_interruption_needs_a_resume_and_a_free_way(before):
    m = mission()
    if before == 'paused':
        m.pause()
    m.interrupt('stop')
    assert m.state == INTERRUPTED
    assert m.resume('a safety stop is active') == 'a safety stop is active'
    assert m.state == INTERRUPTED
    assert m.resume('') == ''
    assert m.state == RUNNING


def test_nothing_changes_after_the_end():
    m = mission()
    assert m.cancel() == ''
    m.interrupt('stop')
    assert m.pause() and m.resume('') and m.cancel()
    assert m.state == CANCELLED
