import { far, round, type Floor, type Point } from "./plan";

/** Something round that stands in the way: the middle of a robot must stay `reach` metres from its middle. */
export interface Obstacle extends Point {
  reach: number;
}

const CELL = 0.1;
/** The middle of a robot stays at least this far from a wall, and further where there is room. */
const CLEAR = 0.36;
const COMFORT = 0.62;

export const metres = (line: Point[]) => line.reduce((sum, p, i) => sum + far(p, line[i - 1] ?? p), 0);

/** The free space of a floor in cells of 10 cm, and the shortest way through it (A*). */
export class Grid {
  private columns: number;
  private rows: number;
  /** Metres from the middle of each cell to the nearest wall, up to 1. */
  private room: Float32Array;

  constructor(floor: Floor) {
    this.columns = Math.ceil(floor.width / CELL);
    this.rows = Math.ceil(floor.depth / CELL);
    this.room = new Float32Array(this.columns * this.rows).fill(1);
    for (const w of floor.walls) {
      const dx = w.bx - w.ax;
      const dz = w.bz - w.az;
      const square = dx * dx + dz * dz || 1;
      const [left, right] = [Math.min(w.ax, w.bx), Math.max(w.ax, w.bx)].map((x, i) => this.clamp((x + (i ? 1 : -1)) / CELL, this.columns)) as [number, number];
      const [top, bottom] = [Math.min(w.az, w.bz), Math.max(w.az, w.bz)].map((z, i) => this.clamp((z + (i ? 1 : -1)) / CELL, this.rows)) as [number, number];
      for (let row = top; row <= bottom; row++) {
        for (let column = left; column <= right; column++) {
          const x = (column + 0.5) * CELL;
          const z = (row + 0.5) * CELL;
          const t = Math.max(0, Math.min(1, ((x - w.ax) * dx + (z - w.az) * dz) / square));
          const i = row * this.columns + column;
          this.room[i] = Math.min(this.room[i] ?? 1, Math.hypot(w.ax + dx * t - x, w.az + dz * t - z));
        }
      }
    }
  }

  private clamp(v: number, size: number) {
    return Math.max(0, Math.min(size - 1, Math.floor(v)));
  }

  private cell(p: Point) {
    return this.clamp(p.z / CELL, this.rows) * this.columns + this.clamp(p.x / CELL, this.columns);
  }

  private middle(i: number): Point {
    return { x: ((i % this.columns) + 0.5) * CELL, z: (Math.floor(i / this.columns) + 0.5) * CELL };
  }

  private free(i: number, obstacles: Obstacle[]) {
    if ((this.room[i] ?? 0) < CLEAR) return false;
    if (obstacles.length === 0) return true;
    const p = this.middle(i);
    return obstacles.every((o) => far(o, p) >= o.reach);
  }

  /** The free cell nearest to p, at most a metre away. */
  private nearest(p: Point, obstacles: Obstacle[]) {
    const i = this.cell(p);
    if (this.free(i, obstacles)) return i;
    let best = -1;
    let away = 1;
    const reach = Math.ceil(1 / CELL);
    for (let z = -reach; z <= reach; z++) {
      for (let x = -reach; x <= reach; x++) {
        const q = { x: p.x + x * CELL, z: p.z + z * CELL };
        const d = Math.hypot(x, z) * CELL;
        if (d < away && this.free(this.cell(q), obstacles)) [best, away] = [this.cell(q), d];
      }
    }
    return best;
  }

  /** The shortest way from one point to another that a robot fits through, or null when there is none of about `most` metres. */
  find(from: Point, to: Point, obstacles: Obstacle[] = [], most = Infinity): Point[] | null {
    const start = this.nearest(from, obstacles);
    const goal = this.nearest(to, obstacles);
    if (start < 0 || goal < 0) return null;
    const end = this.middle(goal);
    const cost = new Float64Array(this.room.length).fill(Infinity);
    const done = new Uint8Array(this.room.length);
    const before = new Int32Array(this.room.length).fill(-1);
    const open = new Heap();
    cost[start] = 0;
    open.push(start, 0);
    for (let i = open.pop(); i !== undefined && i !== goal; i = open.pop()) {
      if (done[i]) continue;
      done[i] = 1;
      const own = cost[i] ?? 0;
      const column = i % this.columns;
      const row = Math.floor(i / this.columns);
      for (let z = -1; z <= 1; z++) {
        for (let x = -1; x <= 1; x++) {
          if ((x === 0 && z === 0) || column + x < 0 || column + x >= this.columns || row + z < 0 || row + z >= this.rows) continue;
          const next = i + z * this.columns + x;
          if (done[next] || !this.free(next, obstacles)) continue;
          // Close to a wall is a little dearer, so that the way keeps its distance where it can.
          const tight = Math.max(0, COMFORT - (this.room[next] ?? 0));
          const sum = own + Math.hypot(x, z) * CELL * (1 + tight * 3);
          if (sum + far(this.middle(next), end) > most * 1.3 || sum >= (cost[next] ?? Infinity)) continue;
          cost[next] = sum;
          before[next] = i;
          open.push(next, sum + far(this.middle(next), end));
        }
      }
    }
    if (cost[goal] === Infinity) return null;
    const cells = [goal];
    for (let i = goal; i !== start; cells.push(i)) i = before[i] ?? start;
    return round(this.straighten(cells.reverse(), obstacles), false, 0.3);
  }

  /** Leaves out every point that a straight line can skip without coming closer to a wall than the cells did. */
  private straighten(cells: number[], obstacles: Obstacle[]): Point[] {
    const line = [this.middle(cells[0] ?? 0)];
    let from = 0;
    while (from < cells.length - 1) {
      let to = from + 1;
      let narrowest = COMFORT;
      for (let i = from + 1; i < cells.length; i++) {
        narrowest = Math.min(narrowest, this.room[cells[i] ?? 0] ?? 0);
        if (this.sees(line.at(-1) as Point, this.middle(cells[i] ?? 0), narrowest, obstacles)) to = i;
        else if (i > to + 40) break;
      }
      line.push(this.middle(cells[to] ?? 0));
      from = to;
    }
    return line;
  }

  private sees(a: Point, b: Point, clear: number, obstacles: Obstacle[]) {
    const steps = Math.ceil(far(a, b) / (CELL / 2));
    for (let i = 1; i < steps; i++) {
      const at = this.cell({ x: a.x + ((b.x - a.x) * i) / steps, z: a.z + ((b.z - a.z) * i) / steps });
      if ((this.room[at] ?? 0) < clear - 0.01 || !this.free(at, obstacles)) return false;
    }
    return true;
  }
}

/** The cheapest cell first. */
class Heap {
  private items: number[] = [];
  private costs: number[] = [];

  push(item: number, cost: number) {
    let i = this.items.length;
    while (i > 0) {
      const up = (i - 1) >> 1;
      if ((this.costs[up] ?? 0) <= cost) break;
      this.set(i, this.items[up] ?? 0, this.costs[up] ?? 0);
      i = up;
    }
    this.set(i, item, cost);
  }

  pop(): number | undefined {
    const top = this.items[0];
    const item = this.items.pop();
    const cost = this.costs.pop();
    const size = this.items.length;
    if (item === undefined || cost === undefined || size === 0) return top;
    let i = 0;
    for (let down = 1; down < size; down = 2 * i + 1) {
      if (down + 1 < size && (this.costs[down + 1] ?? 0) < (this.costs[down] ?? 0)) down++;
      if ((this.costs[down] ?? 0) >= cost) break;
      this.set(i, this.items[down] ?? 0, this.costs[down] ?? 0);
      i = down;
    }
    this.set(i, item, cost);
    return top;
  }

  private set(i: number, item: number, cost: number) {
    this.items[i] = item;
    this.costs[i] = cost;
  }
}
