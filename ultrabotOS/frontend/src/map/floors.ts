import { MAX_ROBOTS, roomOn } from "./simulation";
import type { FloorPlan, Place, Plan, Point, Segment } from "./plan";
import { invented, real } from "./plans";

const number = (v: unknown): v is number => typeof v === "number" && Number.isFinite(v);

export function readPlan(value: unknown): Plan {
  const p = (value ?? {}) as Partial<Record<keyof Plan, unknown>>;
  const lines = (s: unknown) => (Array.isArray(s) ? (s as Segment[]).filter((l) => [l?.ax, l?.az, l?.bx, l?.bz].every(number)) : []);
  const route = Array.isArray(p.route) ? (p.route as Point[]).filter((q) => number(q?.x) && number(q?.z)) : [];
  const places = Array.isArray(p.places) ? (p.places as Place[]).filter((q) => number(q?.x) && number(q?.z) && typeof q.name === "string" && q.name !== "") : [];
  return { walls: lines(p.walls), doors: lines(p.doors), lifts: lines(p.lifts), route, ...(places.length ? { places } : {}) };
}

/** The floors of a building, from a file. Floors that are not drawn yet are left out. */
export function readFloors(value: unknown): FloorPlan[] {
  if (!Array.isArray(value)) return [];
  return (value as Partial<FloorPlan>[]).map((f, i) => ({ name: typeof f?.name === "string" && f.name ? f.name : `Floor ${i + 1}`, plan: readPlan(f?.plan) })).filter((f) => f.plan.walls.length > 0);
}

const own = readFloors(real);

export const INVENTED = own.length === 0;
export const FLOORS: FloorPlan[] = INVENTED ? invented : own;

/** How many robots each floor has room for, and all of them together. */
export const ROOM = FLOORS.map((f) => roomOn(f.plan));
export const CAPACITY = Math.min(MAX_ROBOTS, ROOM.reduce((a, b) => a + b, 0));
