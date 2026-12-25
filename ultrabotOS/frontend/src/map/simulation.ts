import { far, prepare, type Floor, type Plan, type Point, type Segment } from "./plan";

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
}

export const MAX_ROBOTS = 14;
export const UV_REACH = 5;
const TOP_SPEED = 0.8;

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

/** Robots are spread over the floors in turn. */
export const levelOf = (index: number, floors: number) => index % Math.max(1, floors);

/** Robots that drive along the route of a plan, one behind the other. */
export class Simulation {
  robots: Robot[] = [];
  readonly floor: Floor;
  /** Metres from the start of the track to each of its points, and once around. */
  private marks: number[] = [];
  private round = 0;
  private rest = 0;

  constructor(readonly plan: Plan, units: Unit[]) {
    this.floor = prepare(plan, units.length > 1);
    const { track } = this.floor;
    track.forEach((p, i) => {
      this.marks.push(this.round);
      this.round += far(p, track[(i + 1) % track.length] ?? p);
    });
    this.setUnits(units);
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
    return { id: unit.id, unit, x: from.x + Math.sin(heading) * on, z: from.z + Math.cos(heading) * on, heading, speed: 0, next: Math.max(0, next), glow: 0, blocked: 0, ghost: 0, driven: 0 };
  }

  /** Fixed steps, so that the movement does not depend on the speed of the display. */
  advance(seconds: number) {
    this.rest = Math.min(this.rest + seconds, 0.25);
    const dt = 1 / 60;
    while (this.rest >= dt) {
      this.rest -= dt;
      for (const r of this.robots) this.step(r, dt);
    }
  }

  private step(r: Robot, dt: number) {
    const { track } = this.floor;
    r.glow += ((r.unit.running ? 1 : 0) - r.glow) * Math.min(1, dt * (r.unit.running ? 2.5 : 9));
    let wish = 0;
    let to = track[r.next];
    if (r.unit.running && to) {
      // The points of a rounded corner are close together: several can be behind at once.
      for (let i = 0; i < track.length && far(r, to) < 0.28; i++) {
        r.next = (r.next + 1) % track.length;
        to = track[r.next] as Point;
      }
      const turn = wrap(Math.atan2(to.x - r.x, to.z - r.z) - r.heading);
      r.heading = wrap(r.heading + Math.max(-1.5 * dt, Math.min(1.5 * dt, turn * 4 * dt)));
      wish = Math.abs(turn) > 0.9 || this.mustWait(r, dt) ? 0 : TOP_SPEED * Math.cos(turn) ** 2;
    }
    r.speed += Math.max(-2.2 * dt, Math.min(0.9 * dt, wish - r.speed));
    if (r.speed < 0.002 && wish === 0) r.speed = 0;
    r.x += Math.sin(r.heading) * r.speed * dt;
    r.z += Math.cos(r.heading) * r.speed * dt;
    r.driven += r.speed * dt;
  }

  private mustWait(r: Robot, dt: number): boolean {
    if (r.ghost > 0) {
      r.ghost -= dt;
      return false;
    }
    const sin = Math.sin(r.heading);
    const cos = Math.cos(r.heading);
    const ahead = this.robots.some((o) => {
      const front = (o.x - r.x) * sin + (o.z - r.z) * cos;
      const d = far(r, o);
      return o !== r && front > 0.1 && front < 1.4 && Math.abs((o.x - r.x) * cos - (o.z - r.z) * sin) < 0.55 && cast(near(this.floor.walls, r, d), r, (o.x - r.x) / d, (o.z - r.z) / d, d) >= d;
    });
    // Two robots that wait for each other, or one that stopped for good: after a while the way is free again.
    r.blocked = ahead ? r.blocked + dt : 0;
    if (r.blocked > 6 + this.robots.indexOf(r) * 0.4) {
      r.blocked = 0;
      r.ghost = 5;
    }
    return ahead;
  }

  /** The way in front of a robot. */
  ahead(r: Robot, metres: number): Point[] {
    const { track } = this.floor;
    const way: Point[] = [{ x: r.x, z: r.z }];
    let left = metres;
    for (let i = 0; i < track.length && left > 0; i++) {
      const p = track[(r.next + i) % track.length] as Point;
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
    const lines = near(this.floor.walls, r, reach);
    for (const p of this.robots) {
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
    return r.speed === 0 && r.blocked > 0.5 ? "Waiting for another robot" : "Driving its route";
  }
}
