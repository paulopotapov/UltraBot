import { WALL, far, length, type Floor, type Point, type Segment } from "./plan";
import { cast, near } from "./simulation";

/** The side of a cell in metres. */
export const CELL = 0.15;
export const UNKNOWN = 0;
export const FREE = 128;
export const OCCUPIED = 255;
/** How far the laser scanner reaches, and the lamp. */
export const REACH = 8;
const LAMP = 2.4;

/**
 * An occupancy grid, as mapping programs for mobile robots keep it: the laser passes through free cells and ends
 * in occupied ones, and what it never met stays unknown. Four bytes for each cell: its state, its dose of UV-C light, and two spare.
 */
export class Occupancy {
  readonly columns: number;
  readonly rows: number;
  readonly cells: Uint8Array;
  /** Counts the changes of occupied cells, so that the walls are drawn again only then. */
  version = 0;

  private solid: Segment[];

  constructor(private floor: Floor) {
    this.solid = [...floor.walls, ...floor.shut];
    this.columns = Math.ceil(floor.width / CELL);
    this.rows = Math.ceil(floor.depth / CELL);
    this.cells = new Uint8Array(this.columns * this.rows * 4);
  }

  /** Fills the grid with the walls of the plan, and with what a scanner sees on one round of the route. */
  survey() {
    const { track } = this.floor;
    for (const w of this.solid) {
      const steps = Math.ceil(length(w) / (CELL / 2));
      for (let i = 0; i <= steps; i++) this.cells[this.index(w.ax + ((w.bx - w.ax) * i) / steps, w.az + ((w.bz - w.az) * i) / steps)] = OCCUPIED;
    }
    this.version++;
    let last = track.at(-1);
    for (const p of track) {
      const from = last ?? p;
      const steps = Math.max(1, Math.ceil(far(from, p) / 0.7));
      for (let i = 1; i <= steps; i++) this.sweep({ x: from.x + ((p.x - from.x) * i) / steps, z: from.z + ((p.z - from.z) * i) / steps }, 360, 0);
      last = p;
    }
  }

  clear() {
    this.cells.fill(0);
    this.version++;
  }

  private index(x: number, z: number) {
    const column = Math.floor(x / CELL);
    const row = Math.floor(z / CELL);
    return column < 0 || row < 0 || column >= this.columns || row >= this.rows ? -1 : (row * this.columns + column) * 4;
  }

  /** One turn of the scanner at p. `lamp` is the strength of the light, from 0 to 1. */
  sweep(p: Point, rays: number, lamp: number) {
    const walls = near(this.solid, p, REACH);
    for (let k = 0; k < rays; k++) {
      const a = (k / rays) * Math.PI * 2;
      const dx = Math.sin(a);
      const dz = Math.cos(a);
      const wall = cast(walls, p, dx, dz, REACH);
      const met = wall < REACH;
      for (let d = 0; d < (met ? wall - WALL / 2 : wall); d += CELL * 0.6) {
        const i = this.index(p.x + dx * d, p.z + dz * d);
        if (i < 0) break;
        if (this.cells[i] === UNKNOWN) this.cells[i] = FREE;
        if (lamp > 0 && d < LAMP) this.cells[i + 1] = Math.min(255, (this.cells[i + 1] ?? 0) + lamp * 14 * (1 - d / LAMP));
      }
      const end = met ? this.index(p.x + dx * wall, p.z + dz * wall) : -1;
      if (end >= 0 && this.cells[end] !== OCCUPIED) {
        this.cells[end] = OCCUPIED;
        this.cells[end + 1] = 0;
        this.version++;
      }
    }
  }

  /** The light that a place received counts for less as time passes. */
  fade() {
    for (let i = 1; i < this.cells.length; i += 4) if ((this.cells[i] ?? 0) > 0) this.cells[i] = (this.cells[i] ?? 0) - 1;
  }

  /** Whether the grid has something in or beside the cell of a point: how a scan is matched with the map. */
  holds(p: Point): boolean {
    for (let x = -1; x <= 1; x++) for (let z = -1; z <= 1; z++) if (this.cells[this.index(p.x + x * CELL, p.z + z * CELL)] === OCCUPIED) return true;
    return false;
  }

  /** The middle of every occupied cell. */
  occupied(): Point[] {
    const all: Point[] = [];
    for (let i = 0; i < this.cells.length; i += 4) {
      if (this.cells[i] === OCCUPIED) all.push({ x: (((i / 4) % this.columns) + 0.5) * CELL, z: (Math.floor(i / 4 / this.columns) + 0.5) * CELL });
    }
    return all;
  }
}
