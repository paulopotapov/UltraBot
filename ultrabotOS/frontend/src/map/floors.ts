import { SAMPLES, type FloorPlan, type Plan, type Point, type Segment } from "./plan";

const number = (v: unknown): v is number => typeof v === "number" && Number.isFinite(v);

export function readPlan(value: unknown): Plan {
  const p = (value ?? {}) as Partial<Record<keyof Plan, unknown>>;
  const lines = (s: unknown) => (Array.isArray(s) ? (s as Segment[]).filter((l) => [l?.ax, l?.az, l?.bx, l?.bz].every(number)) : []);
  const route = Array.isArray(p.route) ? (p.route as Point[]).filter((q) => number(q?.x) && number(q?.z)) : [];
  return { walls: lines(p.walls), doors: lines(p.doors), lifts: lines(p.lifts), route };
}

/** The floors of a building, from a file. Floors that are not drawn yet are left out. */
export function readFloors(value: unknown): FloorPlan[] {
  if (!Array.isArray(value)) return [];
  return (value as Partial<FloorPlan>[]).map((f, i) => ({ name: typeof f?.name === "string" && f.name ? f.name : `Floor ${i + 1}`, plan: readPlan(f?.plan) })).filter((f) => f.plan.walls.length > 0);
}

/**
 * `floors.json` in the folder of the dashboard holds the plans of a real building. Git ignores it, because this
 * repository is public. Without it, the build has the invented floors.
 */
const own = readFloors(Object.values(import.meta.glob("../../floors.json", { eager: true, import: "default" }))[0]);

export const INVENTED = own.length === 0;
export const FLOORS: FloorPlan[] = INVENTED ? SAMPLES : own;
