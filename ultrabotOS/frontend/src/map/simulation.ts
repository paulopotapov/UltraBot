import { Grid, metres, type Obstacle } from "./navigate";
import { far, prepare, type Floor, type Place, type Plan, type Point, type Segment } from "./plan";

/** What the server knows about a robot, reduced to what the map needs. */
export interface Unit {
  id: string;
  /** False: the software that would drive it is not running, so it stands still. */
  running: boolean;
  tone: "good" | "warn" | "bad" | "off";
}

export interface Robot extends Point {
  id: string;
  unit: Unit;
  heading: number;
  speed: number;
  /** The point of the track that it drives to. */
  next: number;
  /** 0 to 1, follows the lamp with a short fade. */
  glow: number;
  blocked: number;
  ghost: number;
  driven: number;
  /** Whether the lamp is lit: never with a person in sight. */
  lamp: boolean;
  /** The way to a place, in place of its round, and then the way back. */
  trip: Trip | null;
  /** Points around something that stands in the way, before it goes on. */
  detour: Point[];
  /** Seconds that it has waited for a person. */
  held: number;
  /** Where its wheels alone say that it is. The error grows with every metre. */
  odometry: Pose;
  /** Where it was, and where its wheels said that it was, in steps of 15 cm. */
  trail: { at: Pose; wheels: Pose }[];
}

export interface Pose extends Point {
  heading: number;
}

interface Trip {
  to: string;
  way: Point[];
  /** Seconds left at the place, once it is there. */
  stay: number;
  back: boolean;
}

export interface Person extends Point {
  name: string;
  way: Point[];
  speed: number;
  /** Seconds left before the next walk. */
  rest: number;
  blocked: number;
  /** Seconds without a step since it last got on, whatever it tried. */
  stuck: number;
}

/** What a robot did about a person that it saw close by. */
export interface Encounter {
  id: number;
  robot: string;
  person: string;
  place: string;
  /** Milliseconds, as Date.now gives them. */
  at: number;
  did: "went on" | "stopped" | "went around";
  waited: number;
}

export interface Way {
  line: Point[];
  metres: number;
  seconds: number;
  /** The same place along the round of the robot, where the round comes past it. */
  usual: { metres: number; seconds: number } | null;
}

export const MAX_ROBOTS = 14;
const TOP_SPEED = 0.8;
const WALK = 0.9;
const STAY = 6;
/** A robot keeps the middle of its body this far from a person, and from another robot. */
const PERSON_REACH = 0.9;
const ROBOT_REACH = 0.8;
/** How wrong the wheels are: a tyre that is 1.4% larger than it should be, and a robot that pulls to one side. */
const WHEEL_ERROR = 0.014;
const PULL = 0.011;
const TRAIL = 200;
/** From here on a person counts as met, and the lamp is off as long as the person is in sight. */
const MET = 2.5;
const LAMP_OFF = 6;

const wrap = (a: number) => Math.atan2(Math.sin(a), Math.cos(a));

export function near(lines: Segment[], p: Point, reach: number): Segment[] {
  return lines.filter((s) => {
    const dx = s.bx - s.ax;
    const dz = s.bz - s.az;
    const t = Math.max(0, Math.min(1, ((p.x - s.ax) * dx + (p.z - s.az) * dz) / (dx * dx + dz * dz || 1)));
    return Math.hypot(s.ax + dx * t - p.x, s.az + dz * t - p.z) < reach;
  });
}

/** Distance from p, in direction (dx, dz), to the first of the lines, or `reach`. */
export function cast(lines: Segment[], p: Point, dx: number, dz: number, reach: number): number {
  let best = reach;
  for (const s of lines) {
    const ex = s.bx - s.ax;
    const ez = s.bz - s.az;
    const det = dx * ez - dz * ex;
    if (Math.abs(det) < 1e-9) continue;
    const ax = s.ax - p.x;
    const az = s.az - p.z;
    const t = (ax * ez - az * ex) / det;
    const u = (ax * dz - az * dx) / det;
    if (t > 0 && t < best && u >= 0 && u <= 1) best = t;
  }
  return best;
}

/** Which floor each robot is on: one after the other in turn, as long as a floor has room for another. */
export function spread(robots: number, rooms: number[]): number[] {
  const left = [...rooms];
  const floors: number[] = [];
  for (let level = 0; floors.length < robots && left.some((n) => n > 0); level = (level + 1) % left.length) {
    if ((left[level] ?? 0) < 1) continue;
    left[level] = (left[level] ?? 0) - 1;
    floors.push(level);
  }
  return floors;
}

/** How many robots fit on the route of a floor without waiting for each other all the time. */
export function roomOn(plan: Plan): number {
  const { track } = prepare(plan);
  return track.length === 0 ? 0 : Math.max(1, Math.min(MAX_ROBOTS, Math.floor(metres([...track, ...track.slice(0, 1)]) / 20)));
}

/** How a robot stands to a place that somebody chose for it. */
export interface Goal {
  place: string;
  /** "open": it could go there. "going" and "there": it was sent. "none": no way leads there. */
  state: "open" | "going" | "there" | "none";
  way: Way | null;
}

/** How many people walk on a floor when they are shown: few enough that robots still get on. */
export function peopleOn(plan: Plan): number {
  return Math.min(4, Math.max(1, Math.round(metres(prepare(plan).track) / 45)));
}

interface Body extends Point {
  heading: number;
  speed: number;
}

/** One step of a robot towards a point: it turns on the spot for sharp corners, and slows down for others. */
function drive(r: Body, to: Point | undefined, wait: boolean, dt: number) {
  let wish = 0;
  if (to) {
    const turn = wrap(Math.atan2(to.x - r.x, to.z - r.z) - r.heading);
    r.heading = wrap(r.heading + Math.max(-1.5 * dt, Math.min(1.5 * dt, turn * 4 * dt)));
    wish = Math.abs(turn) > 0.9 || wait ? 0 : TOP_SPEED * Math.cos(turn) ** 2;
  }
  r.speed += Math.max(-2.2 * dt, Math.min(0.9 * dt, wish - r.speed));
  if (r.speed < 0.002 && wish === 0) r.speed = 0;
  r.x += Math.sin(r.heading) * r.speed * dt;
  r.z += Math.cos(r.heading) * r.speed * dt;
}

/** How long a robot needs for a way that is free, found by driving it. */
export function secondsFor(from: Body, way: Point[]): number {
  const r = { x: from.x, z: from.z, heading: from.heading, speed: from.speed };
  const dt = 1 / 30;
  let next = 0;
  let t = 0;
  for (; t < 3600; t += dt) {
    while (next < way.length && far(r, way[next] as Point) < 0.28) next++;
    if (next >= way.length) break;
    drive(r, way[next], false, dt);
  }
  return t;
}

/** Robots that drive along the route of a plan, one behind the other, and people who walk between its places. */
export class Simulation {
  robots: Robot[] = [];
  people: Person[] = [];
  /** The newest first. */
  encounters: Encounter[] = [];
  readonly floor: Floor;
  /** Metres from the start of the track to each of its points, and once around. */
  private marks: number[] = [];
  private round = 0;
  private rest = 0;
  private space: Grid | undefined;
  private near = new Map<string, Encounter>();
  private count = 0;
  private seed = 7;

  constructor(
    readonly plan: Plan,
    units: Unit[],
    people = 0,
  ) {
    this.floor = prepare(plan, units.length > 1);
    const { track } = this.floor;
    track.forEach((p, i) => {
      this.marks.push(this.round);
      this.round += far(p, track[(i + 1) % track.length] ?? p);
    });
    this.setUnits(units);
    this.setPeople(people);
  }

  private get grid(): Grid {
    return (this.space ??= new Grid(this.floor));
  }

  /** The same people at every start, so that a test can rely on them. */
  private random() {
    this.seed = (this.seed * 16807) % 2147483647;
    return this.seed / 2147483647;
  }

  setUnits(units: Unit[]) {
    if (this.round === 0) return;
    const shown = units.slice(0, MAX_ROBOTS);
    const known = new Map(this.robots.map((r) => [r.id, r]));
    this.robots = shown.map((unit, i) => {
      const robot = known.get(unit.id);
      if (!robot) return this.create(unit, i / shown.length);
      robot.unit = unit;
      return robot;
    });
  }

  private create(unit: Unit, share: number): Robot {
    const { track } = this.floor;
    const at = share * this.round;
    const next = this.marks.findIndex((m) => m > at);
    const to = track[Math.max(0, next)] as Point;
    const from = track.at(next < 0 ? -1 : next - 1) as Point;
    const heading = Math.atan2(to.x - from.x, to.z - from.z);
    const on = at - (this.marks.at(next < 0 ? -1 : next - 1) ?? 0);
    return {
      ...{ id: unit.id, unit, x: from.x + Math.sin(heading) * on, z: from.z + Math.cos(heading) * on, heading, speed: 0, next: Math.max(0, next) },
      ...{ glow: 0, blocked: 0, ghost: 0, driven: 0, lamp: unit.running, trip: null, detour: [], held: 0, odometry: { x: 0, z: 0, heading: 0 }, trail: [] },
    };
  }

  setPeople(count: number) {
    if (this.floor.places.length < 2 || this.round === 0) return;
    this.people.length = Math.min(this.people.length, count);
    for (let i = this.people.length; i < count; i++) {
      // Far from every robot, so that nobody appears in front of one.
      const free = (p: Point) => Math.min(10, ...this.robots.map((r) => far(r, p)), ...this.people.map((q) => far(q, p)));
      const start = this.floor.places.reduce((a, b) => (free(b) > free(a) ? b : a));
      this.people.push({ name: `Person ${i + 1}`, x: start.x, z: start.z, way: [], speed: 0, rest: 1 + i * 2, blocked: 0, stuck: 0 });
    }
  }

  /** Fixed steps, so that the movement does not depend on the speed of the display. */
  advance(seconds: number) {
    this.rest = Math.min(this.rest + seconds, 0.25);
    const dt = 1 / 60;
    while (this.rest >= dt) {
      this.rest -= dt;
      for (const p of this.people) this.walk(p, dt);
      for (const r of this.robots) this.step(r, dt);
    }
  }

  private walk(p: Person, dt: number) {
    p.speed = 0;
    if (p.rest > 0) {
      p.rest -= dt;
      return;
    }
    const to = p.way[0];
    if (!to) {
      this.leave(p);
      return;
    }
    const d = far(p, to);
    if (d < 0.1) {
      p.way.shift();
      if (p.way.length === 0) p.rest = 3 + this.random() * 9;
      return;
    }
    const dx = (to.x - p.x) / d;
    const dz = (to.z - p.z) / d;
    const inWay = this.robots.filter((r) => {
      const on = (r.x - p.x) * dx + (r.z - p.z) * dz;
      return on > 0 && on < 1.05 && Math.abs((r.x - p.x) * dz - (r.z - p.z) * dx) < 0.55;
    });
    // With robots on every side there is no way around: after a while the person squeezes past them.
    if (inWay.length > 0 && p.stuck < 8) {
      p.stuck += dt;
      // A person looks for a moment, and then walks past the robot or somewhere else.
      p.blocked += dt;
      if (p.blocked > 1.2) this.leave(p, p.way.at(-1));
      return;
    }
    p.blocked = 0;
    p.stuck = inWay.length > 0 ? p.stuck : Math.max(0, p.stuck - dt * 4);
    p.speed = WALK;
    p.x += dx * Math.min(d, WALK * dt);
    p.z += dz * Math.min(d, WALK * dt);
  }

  /** A person sets off past the robots: to where it was going, or to a place or any point of the route, where robots come past. */
  private leave(p: Person, goal?: Point) {
    p.blocked = 0;
    const { places, track } = this.floor;
    const other = this.random() < 0.6 ? places[Math.floor(this.random() * places.length)] : track[Math.floor(this.random() * track.length)];
    const robots = this.robots.filter((r) => far(r, p) < 6).map((r) => ({ x: r.x, z: r.z, reach: 0.68 }));
    p.way = (goal && this.grid.find(p, goal, robots)) ?? (other && this.grid.find(p, other, robots)) ?? [];
    if (p.way.length === 0) p.rest = 1;
  }

  private step(r: Robot, dt: number) {
    r.lamp = r.unit.running && !this.people.some((p) => far(p, r) < LAMP_OFF && this.visible(r, p));
    r.glow += ((r.lamp ? 1 : 0) - r.glow) * Math.min(1, dt * (r.lamp ? 2.5 : 9));
    let to: Point | undefined;
    let wait = false;
    if (r.unit.running) {
      to = this.target(r, dt);
      wait = this.mustWait(r, dt);
      this.meet(r, dt);
    }
    const before = r.heading;
    drive(r, to, wait, dt);
    r.driven += r.speed * dt;
    this.wheels(r, wrap(r.heading - before), r.speed * dt);
  }

  /** Adds up what the wheels turned, with their errors, as the odometry of a robot does. */
  private wheels(r: Robot, turned: number, metres: number) {
    const o = r.odometry;
    o.heading = wrap(o.heading + turned * (1 + WHEEL_ERROR) + metres * PULL);
    o.x += Math.sin(o.heading) * metres * (1 + WHEEL_ERROR);
    o.z += Math.cos(o.heading) * metres * (1 + WHEEL_ERROR);
    const last = r.trail.at(-1);
    if (last && far(last.at, r) < 0.15) return;
    r.trail.push({ at: { x: r.x, z: r.z, heading: r.heading }, wheels: { ...o } });
    if (r.trail.length > TRAIL) r.trail.shift();
  }

  /** The last 30 m of a robot by its wheels alone, set to start at the true place, and how far off they end. */
  drift(r: Robot): { line: Point[]; metres: number } {
    const first = r.trail[0];
    if (!first) return { line: [], metres: 0 };
    const turn = first.at.heading - first.wheels.heading;
    const place = (p: Point) => {
      const x = p.x - first.wheels.x;
      const z = p.z - first.wheels.z;
      return { x: first.at.x + x * Math.cos(turn) + z * Math.sin(turn), z: first.at.z - x * Math.sin(turn) + z * Math.cos(turn) };
    };
    const line = [...r.trail.map((t) => place(t.wheels)), place(r.odometry)];
    return { line, metres: far(line.at(-1) as Point, r) };
  }

  /** The point to drive to now. The points of a rounded corner are close together: several can be behind at once. */
  private target(r: Robot, dt: number): Point | undefined {
    const { track } = this.floor;
    while (r.detour[0] && far(r, r.detour[0]) < 0.28) r.detour.shift();
    if (r.detour[0]) return r.detour[0];
    const { trip } = r;
    if (trip) {
      while (trip.way[0] && far(r, trip.way[0]) < 0.28) trip.way.shift();
      if (trip.way[0]) return trip.way[0];
      if (trip.back) r.trip = null;
      else {
        trip.stay -= dt;
        if (trip.stay <= 0) this.release(r.id);
        return undefined;
      }
    }
    for (let i = 0; i < track.length && far(r, track[r.next] as Point) < 0.28; i++) r.next = (r.next + 1) % track.length;
    return track[r.next];
  }

  private visible(a: Point, b: Point) {
    const d = far(a, b);
    return d < 0.01 || cast(near(this.floor.walls, a, d), a, (b.x - a.x) / d, (b.z - a.z) / d, d) >= d;
  }

  private ahead(r: Robot, o: Point, front: number, side: number) {
    const sin = Math.sin(r.heading);
    const cos = Math.cos(r.heading);
    const on = (o.x - r.x) * sin + (o.z - r.z) * cos;
    return on > 0.1 && on < front && Math.abs((o.x - r.x) * cos - (o.z - r.z) * sin) < side && this.visible(r, o);
  }

  private mustWait(r: Robot, dt: number): boolean {
    // On its way around something it comes closer to it than it would by itself.
    const around = r.detour.length > 0;
    const person = this.people.filter((p) => this.ahead(r, p, around ? 1 : 1.8, around ? 0.5 : 0.65));
    r.held = person.length > 0 ? r.held + dt : 0;
    if (person.length > 0) {
      const standing = person.every((p) => p.speed === 0);
      if (this.every(r.held, standing ? 2.5 : 5, dt)) this.goAround(r);
      return true;
    }
    if (r.ghost > 0) r.ghost -= dt;
    // Robots that drive the same way queue up, always.
    const passes = (o: Robot) => r.ghost > 0 && Math.cos(o.heading - r.heading) < 0.5;
    const robots = this.robots.filter((o) => o !== r && !passes(o) && this.ahead(r, o, around ? 0.95 : 1.4, around ? 0.45 : 0.55));
    r.blocked = robots.length > 0 ? r.blocked + dt : 0;
    if (robots.length > 0) {
      const late = this.robots.indexOf(r) * 0.4;
      if (robots.every((o) => o.speed === 0) && this.every(r.blocked, 2 + late, dt)) this.goAround(r);
      // Two robots that wait for each other with no room to pass: after a while the way is free again.
      if (r.blocked > 9 + late) {
        r.blocked = 0;
        r.ghost = 5;
      }
    }
    return robots.length > 0;
  }

  /** True at the moment that a clock passes `first`, and every 2 seconds after it. */
  private every(clock: number, first: number, dt: number) {
    return clock >= first && (clock - first) % 2 < dt;
  }

  /** Finds a way past everybody who is close, back to the way of the robot. */
  private goAround(r: Robot) {
    const close = <T extends Point>(all: T[], reach: number): Obstacle[] => all.filter((o) => (o as unknown) !== r && far(o, r) < 5).map((o) => ({ x: o.x, z: o.z, reach }));
    const obstacles = [...close(this.people, PERSON_REACH), ...close(this.robots, ROBOT_REACH)];
    const main = r.trip ? r.trip.way : this.floor.track;
    const first = r.trip ? 0 : r.next;
    let from: Point = { x: r.x, z: r.z };
    let run = 0;
    for (let i = 0; i < main.length && run < 14; i++) {
      if (r.trip && first + i >= main.length) break;
      const index = (first + i) % main.length;
      const to = main[index] as Point;
      const d = far(from, to);
      for (let t = 0.5; t < d + 0.5; t += 0.5) {
        const share = d > 0 ? Math.min(1, t / d) : 1;
        const p = { x: from.x + (to.x - from.x) * share, z: from.z + (to.z - from.z) * share };
        if (run + share * d < 2.6 || obstacles.some((o) => far(o, p) < o.reach + 0.5)) continue;
        const way = this.grid.find(r, p, obstacles, run + share * d + 6);
        if (!way) return;
        r.detour = way;
        if (r.trip) r.trip.way = main.slice(index);
        else r.next = index;
        for (const o of this.people) {
          const met = this.near.get(`${r.id} ${o.name}`);
          if (met && far(o, r) < MET) met.did = "went around";
        }
        return;
      }
      run += d;
      from = to;
    }
  }

  /** Keeps the list of people that a robot came close to. */
  private meet(r: Robot, dt: number) {
    for (const p of this.people) {
      const key = `${r.id} ${p.name}`;
      const now = this.near.get(key);
      const d = far(p, r);
      if (now) {
        if (r.held > 0 && d < MET) {
          now.waited += dt;
          if (now.did === "went on" && now.waited > 0.5) now.did = "stopped";
        }
        if (d > 4) this.near.delete(key);
      } else if (d < MET && this.visible(r, p)) {
        const met: Encounter = { id: ++this.count, robot: r.id, person: p.name, place: this.placeOf(p), at: Date.now(), did: "went on", waited: 0 };
        this.near.set(key, met);
        this.encounters = [met, ...this.encounters].slice(0, 30);
      }
    }
  }

  /** The named place that is nearest, if possible without a wall in between. */
  private placeOf(p: Point): string {
    const all = [...this.floor.places].sort((a, b) => far(a, p) - far(b, p));
    return (all.find((q) => this.visible(p, q)) ?? all[0])?.name ?? "";
  }

  /** The fastest way for a robot to a place: every robot drives at the same speed, so it is the shortest that fits. */
  way(id: string, to: string): Way | null {
    const r = this.robots.find((x) => x.id === id);
    const place = this.floor.places.find((p) => p.name === to);
    if (!r || !place) return null;
    const line = this.grid.find(r, place, this.standing(r));
    if (!line) return null;
    return { line, metres: metres([r, ...line]), seconds: secondsFor(r, line), usual: this.usual(r, place) };
  }

  /** Robots that stopped for good are in the way of a new route. */
  private standing(r: Robot): Obstacle[] {
    return this.robots.filter((o) => o !== r && !o.unit.running).map((o) => ({ x: o.x, z: o.z, reach: ROBOT_REACH }));
  }

  private usual(r: Robot, place: Place) {
    if (r.trip) return null;
    const { track } = this.floor;
    const way: Point[] = [];
    let best = { away: 3, count: 0 };
    for (let i = 0; i < track.length; i++) {
      const p = track[(r.next + i) % track.length] as Point;
      way.push(p);
      const away = far(p, place);
      if (away < best.away && this.visible(p, place)) best = { away, count: way.length };
    }
    if (best.count === 0) return null;
    const line = [...way.slice(0, best.count), { x: place.x, z: place.z }];
    return { metres: metres([r, ...line]), seconds: secondsFor(r, line) };
  }

  /** Sends a robot of this simulation to a place. It stays there for a moment, and goes back to its round. */
  send(id: string, to: string): boolean {
    const r = this.robots.find((x) => x.id === id);
    const way = this.way(id, to);
    if (!r || !way) return false;
    r.detour = [];
    r.trip = { to, way: way.line, stay: STAY, back: false };
    return true;
  }

  /** What the map shows about a place that somebody chose for a robot. */
  goal(id: string, place: string): Goal | null {
    const r = this.robots.find((x) => x.id === id);
    if (!r || !this.floor.places.some((p) => p.name === place)) return null;
    if (r.trip && !r.trip.back && r.trip.to === place) {
      const line = [...r.trip.way];
      return { place, state: line.length > 0 ? "going" : "there", way: { line, metres: metres([r, ...line]), seconds: secondsFor(r, line), usual: null } };
    }
    const way = this.way(id, place);
    return { place, state: way ? "open" : "none", way };
  }

  /** Lets a robot go back to its round, by the shortest way. */
  release(id: string) {
    const r = this.robots.find((x) => x.id === id);
    if (!r?.trip) return;
    const { track } = this.floor;
    const next = track.reduce((best, p, i) => (far(p, r) < far(track[best] as Point, r) ? i : best), 0);
    r.detour = [];
    r.next = next;
    r.trip = { to: r.trip.to, way: this.grid.find(r, track[next] as Point, this.standing(r)) ?? [], stay: 0, back: true };
  }

  /** The way in front of a robot. On a trip it ends at the place. */
  course(r: Robot, most: number): Point[] {
    const { track } = this.floor;
    const own = r.trip && !r.trip.back ? [] : track.map((_, i) => track[(r.next + i) % track.length] as Point);
    const way: Point[] = [{ x: r.x, z: r.z }];
    let left = most;
    for (const p of [...r.detour, ...(r.trip?.way ?? []), ...own]) {
      if (left <= 0) break;
      left -= far(p, way.at(-1) as Point);
      way.push(p);
    }
    return way;
  }

  /** How much of its round a robot has done, from 0 to 1. */
  progress(r: Robot): number {
    const to = this.floor.track[r.next];
    if (!to) return 0;
    const at = (this.marks[r.next] || this.round) - far(r, to);
    return Math.max(0, Math.min(1, at / this.round));
  }

  /** What a flat laser scanner in the robot would see: distances all around it. */
  scan(r: Robot, rays: number, reach: number): Float32Array {
    const lines = near([...this.floor.walls, ...this.floor.shut], r, reach);
    for (const p of [...this.robots, ...this.people]) {
      const d = far(p, r);
      if (p === r || d > reach || d < 0.01) continue;
      const w = 0.24 / d;
      lines.push({ ax: p.x - (p.z - r.z) * w, az: p.z + (p.x - r.x) * w, bx: p.x + (p.z - r.z) * w, bz: p.z - (p.x - r.x) * w });
    }
    return Float32Array.from({ length: rays }, (_, i) => cast(lines, r, Math.sin((i / rays) * Math.PI * 2), Math.cos((i / rays) * Math.PI * 2), reach));
  }

  /** One line for a person: what this robot is doing, in the simulation. */
  activity(r: Robot): string {
    if (!r.unit.running) return "Stopped where it was";
    if (r.held > 0.5) return "Waiting for a person";
    if (r.speed === 0 && r.blocked > 0.5) return "Waiting for a robot";
    if (r.detour.length > 0) return "Going around";
    if (r.trip) return r.trip.back ? "Back to its round" : r.trip.way.length > 0 ? `To ${r.trip.to}` : `At ${r.trip.to}`;
    return "Driving its route";
  }
}
