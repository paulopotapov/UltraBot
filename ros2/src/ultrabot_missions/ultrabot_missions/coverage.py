"""Plans and measures the coverage of an area. No ROS in here."""
import math

import numpy as np


def signed_area(polygon):
    return 0.5 * sum(x1 * y2 - x2 * y1 for (x1, y1), (x2, y2) in zip(polygon, polygon[1:] + polygon[:1]))


def crosses_itself(polygon):
    def side(a, b, c):
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])

    edges = list(zip(polygon, polygon[1:] + polygon[:1]))
    for i, (a, b) in enumerate(edges):
        for j in range(i + 1, len(edges)):
            if j == i + 1 or (i == 0 and j == len(edges) - 1):
                continue  # neighbours share a corner
            c, d = edges[j]
            if side(a, b, c) * side(a, b, d) <= 0 and side(c, d, a) * side(c, d, b) <= 0:
                return True
    return False


def dilate(mask, radius):
    """Grow the true cells by a disc of `radius` cells."""
    grown = mask.copy()
    reach = int(math.floor(radius))
    rows, columns = mask.shape
    for dy in range(-reach, reach + 1):
        for dx in range(-reach, reach + 1):
            if dx * dx + dy * dy > radius * radius or abs(dy) >= rows or abs(dx) >= columns:
                continue
            grown[max(dy, 0):rows + min(dy, 0), max(dx, 0):columns + min(dx, 0)] |= \
                mask[max(-dy, 0):rows + min(-dy, 0), max(-dx, 0):columns + min(-dx, 0)]
    return grown


class Map:
    """Free space of an occupancy grid, seen by a robot that needs `clearance` metres all round."""

    def __init__(self, data, width, height, resolution, origin, clearance):
        grid = np.asarray(data, dtype=np.int16).reshape(height, width)
        self.resolution, self.origin = resolution, origin
        self.free = (grid >= 0) & (grid < 50)  # what nobody has seen is not free
        # The edge of the map counts as blocked too
        blocked = np.pad(~self.free, 1, constant_values=True)
        self.standable = ~dilate(blocked, clearance / resolution)[1:-1, 1:-1]

    def cell(self, x, y):
        return (int(math.floor((y - self.origin[1]) / self.resolution)),
                int(math.floor((x - self.origin[0]) / self.resolution)))

    def can_stand(self, x, y):
        row, column = self.cell(x, y)
        inside = 0 <= row < self.free.shape[0] and 0 <= column < self.free.shape[1]
        return inside and bool(self.standable[row, column])

    def centres(self):
        rows, columns = np.indices(self.free.shape)
        return (self.origin[0] + (columns + 0.5) * self.resolution,
                self.origin[1] + (rows + 0.5) * self.resolution)

    def inside(self, polygon):
        """True for the cells whose centre is in the polygon."""
        x, y = self.centres()
        result = np.zeros(self.free.shape, dtype=bool)
        for (x1, y1), (x2, y2) in zip(polygon, polygon[1:] + polygon[:1]):
            if y1 != y2:
                result ^= ((y1 > y) != (y2 > y)) & (x < (x2 - x1) * (y - y1) / (y2 - y1) + x1)
        return result


def plan(world, polygon, lane_width, shortest=0.2):
    """Return lanes ((x1, y1), (x2, y2)) in driving order, parallel to the longest side."""
    x1, y1, x2, y2 = max(
        ((*a, *b) for a, b in zip(polygon, polygon[1:] + polygon[:1])),
        key=lambda side: math.hypot(side[2] - side[0], side[3] - side[1]))
    angle = math.atan2(y2 - y1, x2 - x1)
    c, s = math.cos(angle), math.sin(angle)

    # u along the lanes, v across them. Only where the robot can stand.
    x, y = world.centres()
    allowed = world.standable & world.inside(polygon)
    if not allowed.any():
        return []
    u, v = c * x[allowed] + s * y[allowed], -s * x[allowed] + c * y[allowed]
    u_min, u_max = u.min(), u.max()
    # The edge is jagged when the lanes are not parallel to the grid: stay one cell in from it
    inset = 0.0 if abs(math.sin(2 * angle)) < 1e-6 else world.resolution
    v_min, v_max = v.min() + inset, max(v.max() - inset, v.min() + inset)
    # Lanes overlap by a tenth, for what the robot strays from them
    count = max(1, math.ceil((v_max - v_min) / (0.9 * lane_width)) + 1)
    offsets = np.linspace(v_min, v_max, count) if count > 1 else [(v_min + v_max) / 2]

    def allowed_at(along, across):
        row, column = world.cell(c * along - s * across, s * along + c * across)
        inside = 0 <= row < allowed.shape[0] and 0 <= column < allowed.shape[1]
        return inside and allowed[row, column]

    step = world.resolution / 2

    def pieces_at(across):
        """The stretches (across, from, to) that can be driven at this offset."""
        pieces, start, last = [], None, None
        for along in np.arange(u_min, u_max + step, step):
            if allowed_at(along, across):
                start = along if start is None else start
                last = along
            elif start is not None:
                pieces.append((across, start, last))
                start = None
        if start is not None:
            pieces.append((across, start, last))
        return [piece for piece in pieces if piece[2] - piece[1] >= shortest]

    chosen = [piece for across in offsets for piece in pieces_at(across)]

    # Evenly spaced lanes miss what sticks out of the area, such as the space in front of a door.
    # Add the stretch that covers most of what is left, until that is not worth a trip.
    radius = lane_width / 2
    target = Coverage(world, polygon, radius).target
    target_u, target_v = c * x[target] + s * y[target], -s * x[target] + c * y[target]

    def reach(piece):
        beyond = np.maximum(np.maximum(piece[1] - target_u, target_u - piece[2]), 0)
        return beyond ** 2 + (target_v - piece[0]) ** 2 <= radius ** 2

    left = np.ones(target_u.shape, dtype=bool)
    for piece in chosen:
        left &= ~reach(piece)
    others = [(piece, reach(piece)) for offset in np.arange(v_min, v_max + step, world.resolution)
              for piece in pieces_at(offset)]
    worth_it = 0.25 * math.pi * radius ** 2 / world.resolution ** 2
    while others:
        piece, cells = max(others, key=lambda other: int((other[1] & left).sum()))
        if (cells & left).sum() < worth_it:
            break
        chosen.append(piece)
        left &= ~cells

    lanes, forward = [], True
    for offset in sorted({piece[0] for piece in chosen}):
        row = sorted(piece[1:] for piece in chosen if piece[0] == offset)
        if not forward:
            row = [(b, a) for a, b in reversed(row)]
        for a, b in row:
            lanes.append(((float(c * a - s * offset), float(s * a + c * offset)),
                          (float(c * b - s * offset), float(s * b + c * offset))))
        forward = not forward
    return lanes


class Coverage:
    """Which part of the area the robot has passed over, within `radius` of its centre."""

    def __init__(self, world, polygon, radius):
        self._world, self._radius = world, radius
        self._x, self._y = world.centres()
        inside = world.inside(polygon)
        self.target = (dilate(world.standable & inside, radius / world.resolution)
                       & world.free & inside)
        self.covered = np.zeros_like(self.target)
        self._last = None

    def pass_over(self, x, y):
        """Mark a disc here, and in between when the last position was near."""
        points = [(x, y)]
        if self._last is not None:
            distance = math.hypot(x - self._last[0], y - self._last[1])
            if distance < 0.5:
                steps = int(distance / self._world.resolution)
                points += [(self._last[0] + (x - self._last[0]) * i / (steps + 1),
                            self._last[1] + (y - self._last[1]) * i / (steps + 1))
                           for i in range(1, steps + 1)]
        for px, py in points:
            self.covered |= (self._x - px) ** 2 + (self._y - py) ** 2 <= self._radius ** 2
        self._last = (x, y)

    def lift(self):
        """The next position does not connect to the last one."""
        self._last = None

    @property
    def ratio(self):
        total = int(self.target.sum())
        return float((self.covered & self.target).sum() / total) if total else 0.0

    def record(self):
        """The covered area as text: '#' covered, '.' missed, ' ' not part of the area."""
        rows = np.where(self.target, np.where(self.covered, '#', '.'), ' ')
        return {'resolution': self._world.resolution, 'origin': list(self._world.origin),
                'rows_from_the_bottom': [''.join(row) for row in rows]}
