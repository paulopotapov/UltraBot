"""Compares a saved map with the layout it was made in."""
import math
import os

import yaml


def occupied_points(path):
    """Centres of the occupied cells of a map saved by map_saver, in the map frame."""
    with open(path) as file:
        info = yaml.safe_load(file)
    with open(os.path.join(os.path.dirname(path), info['image']), 'rb') as file:
        content = file.read()
    fields, position = [], 0
    while len(fields) < 4:  # P5, width, height, maximum; comments start with #
        end = content.index(b'\n', position)
        fields += content[position:end].split(b'#')[0].split()
        position = end + 1
    if fields[0] != b'P5':
        raise ValueError('not a binary PGM')
    width, height = int(fields[1]), int(fields[2])
    x0, y0, resolution = *info['origin'][:2], info['resolution']
    return [(x0 + (i % width + 0.5) * resolution, y0 + (height - i // width - 0.5) * resolution)
            for i, value in enumerate(content[position:position + width * height]) if value < 90]


def distance(point, segment):
    x, y = point
    x1, y1, x2, y2 = segment
    dx, dy = x2 - x1, y2 - y1
    t = max(0.0, min(1.0, ((x - x1) * dx + (y - y1) * dy) / (dx * dx + dy * dy)))
    return math.hypot(x - x1 - t * dx, y - y1 - t * dy)


def true_share(points, segments, start, tolerance=0.15):
    """Share of the occupied cells that lie on a real wall. `start`: the map frame in the layout."""
    x0, y0, yaw = start
    c, s = math.cos(yaw), math.sin(yaw)
    near = sum(
        min(distance((x0 + c * x - s * y, y0 + s * x + c * y), line) for line in segments) <= tolerance
        for x, y in points)
    return near / len(points)


def seen_share(points, segments, start, tolerance=0.15):
    """Share of the walls that the map shows."""
    x0, y0, yaw = start
    c, s = math.cos(yaw), math.sin(yaw)
    cells = {(round((x0 + c * x - s * y) / tolerance), round((y0 + s * x + c * y) / tolerance))
             for x, y in points}
    samples = [(x1 + (x2 - x1) * i / 20, y1 + (y2 - y1) * i / 20)
               for x1, y1, x2, y2 in segments for i in range(1, 20)]
    seen = sum(any((round(x / tolerance) + i, round(y / tolerance) + j) in cells
                   for i in (-1, 0, 1) for j in (-1, 0, 1)) for x, y in samples)
    return seen / len(samples)
