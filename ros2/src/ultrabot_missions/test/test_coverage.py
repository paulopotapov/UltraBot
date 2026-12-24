import math

import numpy as np
import pytest

from ultrabot_missions import coverage


def make_map(width=80, height=60, clearance=0.4, blocks=()):
    """4 x 3 m, free, with a wall one cell thick around it."""
    grid = np.zeros((height, width), dtype=int)
    grid[0, :] = grid[-1, :] = grid[:, 0] = grid[:, -1] = 100
    for rows, columns, value in blocks:
        grid[slice(*rows), slice(*columns)] = value
    return coverage.Map(grid.ravel(), width, height, 0.05, (0.0, 0.0), clearance)


ROOM = [(0.0, 0.0), (4.0, 0.0), (4.0, 3.0), (0.0, 3.0)]


def drive(lanes, covered):
    for (x1, y1), (x2, y2) in lanes:
        for t in np.linspace(0, 1, 50):
            covered.pass_over(x1 + (x2 - x1) * t, y1 + (y2 - y1) * t)
        covered.lift()


def test_robot_keeps_its_distance():
    world = make_map()
    assert world.can_stand(2.0, 1.5)
    assert not world.can_stand(0.3, 1.5)
    assert not world.can_stand(-5.0, 1.5)


def test_unknown_is_not_free():
    world = make_map(blocks=[((20, 40), (30, 50), -1)])
    assert not world.can_stand(2.0, 1.5)


@pytest.mark.parametrize('lane_width', [0.3, 0.5, 0.8])
def test_empty_room_is_covered(lane_width):
    world = make_map()
    lanes = coverage.plan(world, ROOM, lane_width)
    covered = coverage.Coverage(world, ROOM, lane_width / 2)
    drive(lanes, covered)
    assert covered.ratio > 0.93
    for lane in lanes:
        assert all(world.can_stand(*end) for end in lane)


def test_lanes_go_back_and_forth():
    lanes = coverage.plan(make_map(), ROOM, 0.5)
    directions = [math.copysign(1, end[0] - start[0]) for start, end in lanes]
    assert directions == [(-1) ** i for i in range(len(lanes))]


def test_lanes_go_round_an_obstacle():
    world = make_map(blocks=[((25, 35), (35, 45), 100)])
    lanes = coverage.plan(world, ROOM, 0.5)
    for (x1, y1), (x2, y2) in lanes:
        for t in np.linspace(0, 1, 100):
            assert world.can_stand(x1 + (x2 - x1) * t, y1 + (y2 - y1) * t)
    covered = coverage.Coverage(world, ROOM, 0.25)
    drive(lanes, covered)
    assert covered.ratio > 0.8


def test_space_that_sticks_out_is_covered():
    # A wall 0.55 m thick at the top, with a gap of 1.2 m: too short a row for the last even lane
    world = make_map(blocks=[((49, 60), (0, 28), 100), ((49, 60), (52, 80), 100)])
    lanes = coverage.plan(world, ROOM, 0.5)
    covered = coverage.Coverage(world, ROOM, 0.25)
    drive(lanes, covered)
    assert covered.ratio > 0.93
    assert all(world.can_stand(*end) for lane in lanes for end in lane)


def test_slanted_area():
    c, s = math.cos(0.5), math.sin(0.5)
    area = [(2 + c * x - s * y, 1.5 + s * x + c * y) for x, y in
            ((-0.9, -0.4), (0.9, -0.4), (0.9, 0.4), (-0.9, 0.4))]
    world = make_map()
    lanes = coverage.plan(world, area, 0.4)
    covered = coverage.Coverage(world, area, 0.2)
    drive(lanes, covered)
    assert covered.ratio > 0.9


def test_no_room_for_the_robot():
    assert coverage.plan(make_map(), [(0, 0), (0.3, 0), (0.3, 0.3)], 0.5) == []


def test_ratio_counts_only_what_was_passed():
    world = make_map()
    covered = coverage.Coverage(world, ROOM, 0.25)
    assert covered.ratio == 0.0
    covered.pass_over(1.0, 1.5)
    covered.lift()
    covered.pass_over(1.4, 1.5)
    apart = covered.ratio
    covered.pass_over(1.0, 1.5)
    assert 0.0 < apart < covered.ratio < 0.2


def test_outline_that_crosses_itself():
    assert coverage.crosses_itself([(0, 0), (1, 1), (1, 0), (0, 1)])
    assert not coverage.crosses_itself(ROOM)
    assert not coverage.crosses_itself([(0, 0), (1, 0), (0, 1)])
