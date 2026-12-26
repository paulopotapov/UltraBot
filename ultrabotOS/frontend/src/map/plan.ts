/** A floor as somebody draws it. Metres; x to the right, z downwards on the drawing. */
export interface Point {
  x: number;
  z: number;
}

export interface Segment {
  ax: number;
  az: number;
  bx: number;
  bz: number;
}

export interface Plan {
  walls: Segment[];
  /** Each lies on a wall, and opens it. */
  doors: Segment[];
  /** Each is a rectangle, given by two opposite corners. */
  lifts: Segment[];
  /** Where the robot drives. It is a loop when it ends where it starts; otherwise the robot turns around at the ends. */
  route: Point[];
  /** Where a robot can be sent. Without them, the lifts, the doors and the start of the route have that role. */
  places?: Place[];
}

export interface Place extends Point {
  name: string;
}

export interface FloorPlan {
  name: string;
  plan: Plan;
}

/** A plan made ready for the scene: moved so that it starts near (0, 0), its walls opened by its doors. */
export interface Floor {
  width: number;
  depth: number;
  walls: Segment[];
  doors: Segment[];
  lifts: Segment[];
  /** What a laser meets beside the walls: doors that the route leaves closed, and the sides of lifts. */
  shut: Segment[];
  /** One round of the robot, without its first point repeated at the end. */
  track: Point[];
  places: Place[];
}

export const WALL = 0.15;
const MARGIN = 1.5;

export const segment = (ax: number, az: number, bx: number, bz: number): Segment => ({ ax, az, bx, bz });
export const far = (a: Point, b: Point) => Math.hypot(a.x - b.x, a.z - b.z);
export const length = (s: Segment) => Math.hypot(s.bx - s.ax, s.bz - s.az);

/** The place on a segment that is closest to p: how far away, and how many metres from the start. */
export function closest(s: Segment, p: Point) {
  const l = length(s);
  if (l === 0) return { away: Math.hypot(p.x - s.ax, p.z - s.az), along: 0 };
  const dx = (s.bx - s.ax) / l;
  const dz = (s.bz - s.az) / l;
  const along = Math.max(0, Math.min(l, (p.x - s.ax) * dx + (p.z - s.az) * dz));
  return { away: Math.hypot(s.ax + dx * along - p.x, s.az + dz * along - p.z), along };
}

/** The part of a segment between two distances from its start. */
export function part(s: Segment, from: number, to: number): Segment {
  const l = length(s) || 1;
  const x = (t: number) => s.ax + ((s.bx - s.ax) * t) / l;
  const z = (t: number) => s.az + ((s.bz - s.az) * t) / l;
  return segment(x(from), z(from), x(to), z(to));
}

/** What is left of a wall when the parts under `gap` are taken out. A gap that is not on the wall changes nothing. */
export function open(wall: Segment, gap: Segment): Segment[] {
  const a = closest(wall, { x: gap.ax, z: gap.az });
  const b = closest(wall, { x: gap.bx, z: gap.bz });
  const [from, to] = a.along < b.along ? [a.along, b.along] : [b.along, a.along];
  const middle = closest(wall, { x: (gap.ax + gap.bx) / 2, z: (gap.az + gap.bz) / 2 });
  // Two walls that only touch meet in a point. A gap across a wall is not in it either.
  if (middle.away > 0.05 || to - from < 0.05 || Math.min(a.away, b.away) > 0.05) return [wall];
  const l = length(wall);
  return [[0, from] as const, [to, l] as const].filter(([p, q]) => q - p > 0.02).map(([p, q]) => part(wall, p, q));
}

/** Moves a line sideways, to the right of the direction of travel. */
function keepRight(line: Point[], by: number): Point[] {
  return line.map((p, i) => {
    const a = line[i - 1] ?? p;
    const b = line[i + 1] ?? p;
    const n = far(a, b) || 1;
    return { x: p.x - ((b.z - a.z) / n) * by, z: p.z + ((b.x - a.x) / n) * by };
  });
}

/** Cuts the corners of a line, by at most `cut` metres, so that a robot can drive it. */
export function round(line: Point[], loop: boolean, cut = 0.6): Point[] {
  let points = line;
  for (let pass = 0; pass < 3; pass++) {
    const all = points;
    points = all.flatMap((p, i) => {
      const a = loop ? all.at(i - 1) : all[i - 1];
      const b = loop ? all[(i + 1) % all.length] : all[i + 1];
      if (!a || !b) return [p];
      return [a, b].map((q) => {
        const d = far(p, q);
        const t = d > 0 ? Math.min(cut / 2 ** pass, d * 0.25) / d : 0;
        return { x: p.x + (q.x - p.x) * t, z: p.z + (q.z - p.z) * t };
      });
    });
  }
  return points;
}

/** With `apart`, robots that drive in opposite directions keep to their right. */
export function prepare(plan: Plan, apart = false): Floor {
  const ends = (s: Segment): Point[] => [{ x: s.ax, z: s.az }, { x: s.bx, z: s.bz }];
  const all = [...plan.walls.flatMap(ends), ...plan.doors.flatMap(ends), ...plan.lifts.flatMap(ends), ...plan.route];
  const xs = all.length ? all.map((p) => p.x) : [0, 14];
  const zs = all.length ? all.map((p) => p.z) : [0, 8];
  const x0 = Math.min(...xs) - MARGIN;
  const z0 = Math.min(...zs) - MARGIN;
  const move = (s: Segment) => segment(s.ax - x0, s.az - z0, s.bx - x0, s.bz - z0);

  const route = plan.route.filter((p, i) => i === 0 || far(p, plan.route[i - 1] as Point) > 0.05).map((p) => ({ x: p.x - x0, z: p.z - z0 }));
  const first = route[0];
  const last = route.at(-1);
  let track: Point[] = [];
  if (first && last && route.length > 3 && far(first, last) < 0.3) track = round(route.slice(0, -1), true);
  else if (route.length > 1) {
    const there = round(route, false);
    const back = [...there].reverse();
    track = apart ? [...keepRight(there, 0.36), ...keepRight(back, 0.36)] : [...there, ...back.slice(1, -1)];
  }
  const sides = plan.lifts.flatMap((s) => [segment(s.ax, s.az, s.bx, s.az), segment(s.bx, s.az, s.bx, s.bz), segment(s.bx, s.bz, s.ax, s.bz), segment(s.ax, s.bz, s.ax, s.az)]);
  return {
    shut: [...plan.doors, ...sides].map(move).filter((s) => !crossed(s, track)),
    width: Math.max(...xs) - x0 + MARGIN,
    depth: Math.max(...zs) - z0 + MARGIN,
    walls: plan.doors.reduce((walls, d) => walls.flatMap((w) => open(w, d)), plan.walls.filter((w) => length(w) > 0.05)).map(move),
    doors: plan.doors.map(move),
    lifts: plan.lifts.map(move),
    track,
    places: placesOf(plan).map((p) => ({ name: p.name, x: p.x - x0, z: p.z - z0 })),
  };
}

/** Whether the route passes through a door or a side of a lift. */
function crossed(s: Segment, track: Point[]): boolean {
  return track.some((p, i) => {
    const q = track[(i + 1) % track.length] ?? p;
    const steps = Math.ceil(far(p, q) / 0.1);
    for (let k = 0; k <= steps; k++) if (closest(s, { x: p.x + ((q.x - p.x) * k) / (steps || 1), z: p.z + ((q.z - p.z) * k) / (steps || 1) }).away < 0.12) return true;
    return false;
  });
}

function placesOf(plan: Plan): Place[] {
  if (plan.places?.length) return plan.places;
  const middle = (s: Segment) => ({ x: (s.ax + s.bx) / 2, z: (s.az + s.bz) / 2 });
  const several = (name: string, all: Segment[]) => all.map((s, i) => ({ name: all.length > 1 ? `${name} ${i + 1}` : name, ...middle(s) }));
  return [...plan.route.slice(0, 1).map((p) => ({ name: "Start of the route", ...p })), ...several("Lift", plan.lifts), ...several("Door", plan.doors)];
}

/** Walls from corner to corner: x and z of each. */
export const line = (...at: number[]): Segment[] => at.slice(0, -2).flatMap((_, i) => (i % 2 ? [] : [segment(at[i] ?? 0, at[i + 1] ?? 0, at[i + 2] ?? 0, at[i + 3] ?? 0)]));

/** In at a door, once around the room, and out again. `turn` is 1 when the corridor is driven towards larger x. */
const visit = (x: number, door: number, into: 1 | -1, turn: 1 | -1): Point[] =>
  [[-0.36, -1], [-0.36, 0.7], [-2.2, 1.8], [-2.2, 5], [2.2, 5], [2.2, 1.8], [0.36, 0.7], [0.36, -1]].map(([u = 0, v = 0]) => ({ x: x + u * turn, z: door + v * into }));

const COLUMN = 44 / 6;
const columns = [0, 1, 2, 3, 4, 5].map((i) => COLUMN * (i + 0.5));

/** An invented floor: two corridors with rooms on both sides, joined at three places. It is not a copy of a real one. */
export const SAMPLE: Plan = {
  walls: [
    ...line(0, 0, 44, 0, 44, 27.8, 0, 27.8, 0, 0),
    ...line(0, 7, 44, 7),
    ...line(0, 20.8, 44, 20.8),
    ...[1, 2, 3, 4, 5].flatMap((i) => [...line(COLUMN * i, 0, COLUMN * i, 7), ...line(COLUMN * i, 20.8, COLUMN * i, 27.8)]),
    ...[3.4, 23.7].flatMap((x) => [...line(x, 10.4, x + 16.9, 10.4, x + 16.9, 17.4, x, 17.4, x, 10.4), ...line(x + 8.45, 10.4, x + 8.45, 17.4)]),
  ],
  doors: [
    ...columns.flatMap((x) => [segment(x - 0.8, 7, x + 0.8, 7), segment(x - 0.8, 20.8, x + 0.8, 20.8)]),
    ...[7.625, 27.925].map((x) => segment(x - 0.8, 10.4, x + 0.8, 10.4)),
    ...[16.075, 36.375].map((x) => segment(x - 0.8, 17.4, x + 0.8, 17.4)),
  ],
  lifts: [segment(20.8, 12.4, 23.2, 14.8)],
  route: [
    { x: 1.7, z: 8.7 },
    ...visit(COLUMN * 1.5, 7, -1, 1), ...visit(COLUMN * 3.5, 7, -1, 1),
    { x: 42.3, z: 8.7 }, { x: 42.3, z: 19.1 },
    ...visit(COLUMN * 4.5, 20.8, 1, -1), ...visit(16.075, 17.4, -1, -1),
    { x: 1.7, z: 19.1 }, { x: 1.7, z: 8.7 },
  ],
  places: [
    ...[...columns.map((x) => [x, 3.5]), ...[7.625, 16.075, 27.925, 36.375].map((x) => [x, 13.9]), ...columns.map((x) => [x, 24.3])].map(([x = 0, z = 0], i) => ({ name: `Room ${i + 1}`, x, z })),
    { name: "Lift", x: 22, z: 13.6 },
    { name: "North corridor", x: 22, z: 8.7 },
    { name: "South corridor", x: 22, z: 19.1 },
    { name: "West corridor", x: 1.7, z: 13.9 },
    { name: "East corridor", x: 42.3, z: 13.9 },
  ],
};

/** A smaller invented floor around the same lift. The robot drives into the lift and back. */
const UPPER: Plan = {
  walls: [
    ...line(11, 7, 33, 7, 33, 20.8, 11, 20.8, 11, 7),
    ...line(11, 12.4, 20.8, 12.4, 20.8, 14.8, 11, 14.8),
    ...line(23.2, 7, 23.2, 12.4, 33, 12.4),
    ...line(23.2, 14.8, 23.2, 20.8),
    ...line(23.2, 14.8, 28.6, 14.8, 28.6, 20.8),
  ],
  doors: [segment(20.8, 12.8, 20.8, 14.4), segment(23.2, 12.8, 23.2, 14.4), segment(25, 12.4, 26.6, 12.4), segment(25, 14.8, 26.6, 14.8)],
  lifts: [segment(20.8, 12.4, 23.2, 14.8)],
  route: [{ x: 22, z: 13.6 }, { x: 25.8, z: 13.6 }, { x: 25.8, z: 9 }, { x: 31, z: 9 }, { x: 25.8, z: 9 }, { x: 25.8, z: 13.6 }, { x: 31, z: 13.6 }, { x: 31, z: 19 }],
  places: [
    { name: "Lift", x: 22, z: 13.6 },
    { name: "Corridor", x: 25.8, z: 13.6 },
    { name: "Room 21", x: 15, z: 9.7 },
    { name: "Room 22", x: 28, z: 9.7 },
    { name: "Room 23", x: 31, z: 18 },
    { name: "Room 24", x: 15, z: 17.8 },
    { name: "Room 25", x: 25.8, z: 17.8 },
    { name: "Store", x: 14, z: 13.6 },
  ],
};

export const SAMPLES: FloorPlan[] = [{ name: "Floor 1", plan: SAMPLE }, { name: "Floor 2", plan: UPPER }];
