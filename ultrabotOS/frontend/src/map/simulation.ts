import { CHARGING, DOCKS, DOCK_V, OBSTACLES, ROOMS, SWEEPS, WALLS, keepRight, place, roomAt, roomBox, round, route, type Point, type Room, type Segment } from "./layout";

/** What the server knows about a robot, reduced to what the map needs. */
export interface Unit {
  id: string;
  /** False: the software that would drive it is not running, so it stands still. */
  running: boolean;
  tone: "good" | "warn" | "bad" | "off";
}

export type Lamp = "on" | "person" | "off";

export interface Robot extends Point {
  id: string;
  unit: Unit;
  heading: number;
  speed: number;
  path: Point[];
  next: number;
  /** From this point of the path on, the robot is inside its target. */
  inside: number;
  target: Room;
  dock: number;
  docked: number;
  roomsDone: number;
  lamp: Lamp;
  /** 0 to 1, follows the lamp with a short fade. */
  glow: number;
  blocked: number;
  ghost: number;
  driven: number;
}

export interface Person extends Point {
  heading: number;
  speed: number;
  pace: number;
  stride: number;
  path: Point[];
  next: number;
  wait: number;
  room: Room;
}

export const MAX_ROBOTS = 14;
/** MedRobots states that the lamp goes off when a person is within 3 m. */
export const PERSON_LIMIT = 3;
export const UV_REACH = 5;
const TOP_SPEED = 0.8;
const CELL = 0.5;
const COVER = 1.9;
/** Closer than this, a person walks around. */
const ASIDE = 0.56;

/** The same start every time, so that a picture or a fault can be repeated. */
function randomFrom(seed: number) {
  return () => {
    seed = (seed + 0x6d2b79f5) | 0;
    let t = Math.imul(seed ^ (seed >>> 15), 1 | seed);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

const wrap = (a: number) => Math.atan2(Math.sin(a), Math.cos(a));
const far = (a: Point, b: Point) => Math.hypot(a.x - b.x, a.z - b.z);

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

export function sees(a: Point, b: Point): boolean {
  const d = far(a, b);
  return d < 0.01 || cast(near(WALLS, a, d), a, (b.x - a.x) / d, (b.z - a.z) / d, d) >= d;
}

/** One value for each half metre of a room: whether the light has reached it. */
interface Cover {
  cells: Uint8Array;
  columns: number;
  done: number;
}

export class Simulation {
  robots: Robot[] = [];
  people: Person[] = [];
  private covers = new Map<Room, Cover>();
  private random = randomFrom(20);
  private rest = 0;

  constructor(people = 5) {
    const rooms = ROOMS.filter((r) => r.kind !== "charging");
    for (let i = 0; i < people; i++) {
      const room = rooms[(i * 5 + 3) % rooms.length] as Room;
      const p: Person = { ...place(room, 0, 1.6), heading: 0, speed: 0, pace: 0.95 + this.random() * 0.35, stride: 0, path: [], next: 0, wait: 0, room };
      this.sendPerson(p);
      const start = p.path[Math.floor(p.path.length * this.random() * 0.8)];
      if (start) {
        p.next = p.path.indexOf(start);
        p.x = start.x;
        p.z = start.z;
      }
      this.people.push(p);
    }
  }

  setUnits(units: Unit[]) {
    const known = new Map(this.robots.map((r) => [r.id, r]));
    this.robots = units.slice(0, MAX_ROBOTS).map((unit) => {
      const robot = known.get(unit.id);
      if (!robot) return this.create(unit);
      robot.unit = unit;
      return robot;
    });
  }

  private create(unit: Unit): Robot {
    const target = this.freeRoom();
    const path = this.sweep(target);
    const next = Math.floor(path.length * (0.1 + this.random() * 0.75));
    const at = path[next - 1] ?? target.door;
    const to = path[next] ?? at;
    const robot: Robot = {
      id: unit.id, unit, x: at.x, z: at.z, heading: Math.atan2(to.x - at.x, to.z - at.z), speed: 0, path, next, inside: 0, target,
      dock: -1, docked: 0, roomsDone: Math.floor(this.random() * 3), lamp: "off", glow: 0, blocked: 0, ghost: 0, driven: 0,
    };
    this.robots.push(robot);
    return robot;
  }

  private sweep(room: Room): Point[] {
    return round(SWEEPS[room.kind].map(([u, v]) => place(room, u, v)));
  }

  /** A room that no robot has as its target, preferring the ones with the least light so far. */
  private freeRoom(): Room {
    const taken = new Set(this.robots.map((r) => r.target));
    const free = ROOMS.filter((r) => r.kind !== "charging" && !taken.has(r));
    const least = Math.min(...free.map((r) => Math.floor(this.coverage(r) * 4)));
    const best = free.filter((r) => Math.floor(this.coverage(r) * 4) === least);
    return best[Math.floor(this.random() * best.length)] ?? (ROOMS[0] as Room);
  }

  private assign(robot: Robot) {
    const from = robot.target;
    const out: Point[] = [{ x: robot.x, z: robot.z }];
    if (robot.dock >= 0) out.push(place(from, DOCKS[robot.dock] ?? 0, 3.6), place(from, 0, 1.6));
    out.push(place(from, 0, 0.5));
    robot.roomsDone++;
    const used = new Set(this.robots.filter((r) => r !== robot).map((r) => r.dock));
    const dock = DOCKS.findIndex((_, i) => !used.has(i));
    const charging = ROOMS[CHARGING] as Room;
    robot.dock = -1;
    let inside: Point[];
    if (robot.roomsDone % 3 === 0 && dock >= 0) {
      robot.dock = dock;
      robot.target = charging;
      const u = DOCKS[dock] ?? 0;
      inside = [place(charging, 0, 0.9), place(charging, 0, 1.8), place(charging, u, 3.6), place(charging, u, DOCK_V)];
    } else {
      robot.target = this.freeRoom();
      inside = SWEEPS[robot.target.kind].map(([u, v]) => place(robot.target, u, v));
      this.covers.delete(robot.target);
    }
    const way = [...out, ...keepRight(route(from, robot.target), 0.75), place(robot.target, 0, 0)];
    const driven = round(way);
    robot.path = [...driven, ...round(inside)];
    robot.inside = driven.length;
    robot.next = 1;
  }

  private sendPerson(p: Person) {
    const rooms = ROOMS.filter((r) => r !== p.room && r.kind !== "charging" && !this.robots.some((b) => b.target === r));
    const to = rooms[Math.floor(this.random() * rooms.length)] ?? p.room;
    p.path = round([{ x: p.x, z: p.z }, place(p.room, 0, 0.3), ...keepRight(route(p.room, to), 1.2), place(to, 0, 0.3), place(to, (this.random() - 0.5) * 1.2, 1.5 + this.random() * 0.6)], 0.4);
    p.next = 1;
    p.room = to;
  }

  coverage(room: Room): number {
    const c = this.covers.get(room);
    return c ? c.done / c.cells.length : 0;
  }

  private cover(robot: Robot) {
    const room = roomAt(robot);
    if (!room || room.kind === "charging") return;
    const box = roomBox(room);
    let c = this.covers.get(room);
    if (!c) {
      const columns = Math.floor(room.width / CELL);
      c = { columns, cells: new Uint8Array(columns * Math.floor((box.z1 - box.z0) / CELL)), done: 0 };
      this.covers.set(room, c);
    }
    for (let i = 0; i < c.cells.length; i++) {
      const x = box.x0 + ((i % c.columns) + 0.5) * CELL;
      const z = box.z0 + (Math.floor(i / c.columns) + 0.5) * CELL;
      if (!c.cells[i] && Math.hypot(x - robot.x, z - robot.z) < COVER) {
        c.cells[i] = 1;
        c.done++;
      }
    }
  }

  /** Fixed steps, so that the movement does not depend on the speed of the display. */
  advance(seconds: number) {
    this.rest = Math.min(this.rest + seconds, 0.25);
    const dt = 1 / 60;
    while (this.rest >= dt) {
      this.rest -= dt;
      for (const r of this.robots) this.stepRobot(r, dt);
      for (const p of this.people) this.stepPerson(p, dt);
    }
  }

  private stepRobot(r: Robot, dt: number) {
    const person = this.people.some((p) => far(p, r) < PERSON_LIMIT && sees(r, p));
    const working = r.unit.running && r.target.kind !== "charging";
    r.lamp = !working ? "off" : person ? "person" : "on";
    r.glow += ((r.lamp === "on" ? 1 : 0) - r.glow) * Math.min(1, dt * (r.lamp === "on" ? 2.5 : 9));
    if (r.glow > 0.5) this.cover(r);

    let wish = 0;
    if (r.unit.running) {
      if (r.docked > 0) {
        r.docked -= dt;
        if (r.docked <= 0) this.assign(r);
      } else {
        const last = r.next >= r.path.length - 1;
        const to = r.path[r.next];
        if (!to) this.assign(r);
        else if (far(r, to) < (last ? 0.1 : 0.28)) {
          r.next++;
          if (last && r.dock >= 0) r.docked = 18 + this.random() * 14;
        } else {
          const turn = wrap(Math.atan2(to.x - r.x, to.z - r.z) - r.heading);
          r.heading = wrap(r.heading + Math.max(-1.5 * dt, Math.min(1.5 * dt, turn * 4 * dt)));
          wish = Math.abs(turn) > 0.9 ? 0 : TOP_SPEED * Math.cos(turn) ** 2;
          if (last) wish = Math.min(wish, far(r, to) + 0.08);
          if (this.mustWait(r, dt)) wish = 0;
        }
      }
    }
    r.speed += Math.max(-2.2 * dt, Math.min(0.9 * dt, wish - r.speed));
    if (r.speed < 0.002 && wish === 0) r.speed = 0;
    r.x += Math.sin(r.heading) * r.speed * dt;
    r.z += Math.cos(r.heading) * r.speed * dt;
    r.driven += r.speed * dt;
  }

  private mustWait(r: Robot, dt: number): boolean {
    const ahead = (p: Point, reach: number) => {
      const d = far(r, p);
      return d < reach && Math.abs(wrap(Math.atan2(p.x - r.x, p.z - r.z) - r.heading)) < 0.75;
    };
    if (this.people.some((p) => ahead(p, 1.15))) return true;
    if (r.ghost > 0) {
      r.ghost -= dt;
      return false;
    }
    const other = this.robots.find((o) => o !== r && ahead(o, 1.35) && sees(r, o));
    if (!other) {
      r.blocked = 0;
      return false;
    }
    // Two robots that wait for each other: after a while one of them goes.
    r.blocked += dt;
    if (r.blocked > 3 + this.robots.indexOf(r) * 0.4) {
      r.blocked = 0;
      r.ghost = 4;
    }
    return true;
  }

  private stepPerson(p: Person, dt: number) {
    let wish = 0;
    if (p.wait > 0) {
      p.wait -= dt;
      if (p.wait <= 0) this.sendPerson(p);
    } else {
      const to = p.path[p.next];
      if (!to) p.wait = 5 + this.random() * 14;
      else if (far(p, to) < 0.3) p.next++;
      else {
        const turn = wrap(Math.atan2(to.x - p.x, to.z - p.z) - p.heading);
        p.heading = wrap(p.heading + Math.max(-4 * dt, Math.min(4 * dt, turn * 6 * dt)));
        wish = p.pace * Math.max(0.15, Math.cos(turn));
      }
    }
    p.speed += (wish - p.speed) * Math.min(1, dt * 5);
    p.x += Math.sin(p.heading) * p.speed * dt;
    p.z += Math.cos(p.heading) * p.speed * dt;
    p.stride += p.speed * dt;
    // People step aside, to their right, for whoever is in front of them; walls still win.
    for (const q of [...this.robots, ...this.people]) {
      const d = far(p, q);
      if (q === p || d > ASIDE || d < 0.01) continue;
      const away = { x: (p.x - q.x) / d, z: (p.z - q.z) / d };
      const push = Math.min(ASIDE - d, dt * 1.2);
      const slide = dt * 0.9 * Math.min(1, wish);
      this.shift(p, away.x * push, away.z * push);
      this.shift(p, -Math.cos(p.heading) * slide, Math.sin(p.heading) * slide);
    }
  }

  private shift(p: Person, dx: number, dz: number) {
    const to = { x: p.x + dx, z: p.z + dz };
    if (near(WALLS, to, 0.22).length === 0) Object.assign(p, to);
  }

  /** What a flat laser scanner in the robot would see: distances all around it. */
  scan(r: Robot, rays: number, reach: number): Float32Array {
    const lines = near(WALLS, r, reach).concat(near(OBSTACLES, r, reach));
    for (const p of [...this.people, ...this.robots]) {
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
    if (r.docked > 0) return "Charging";
    if (r.speed === 0 && r.blocked > 0.5) return "Waiting for another robot";
    const name = r.target.name;
    if (r.dock >= 0) return "Going to charge";
    return r.next >= r.inside ? `Disinfecting ${name}` : `On the way to ${name}`;
  }
}
