import type { Plan } from "../src/map/plan";

/** Keeps the drawing in the browser, and where the page runs as an artifact also in its database. */
interface Kept {
  at: number;
  plan: Plan;
}

interface Snapshot {
  exists: boolean;
  data(): unknown;
}

interface Doc {
  get(): Promise<Snapshot>;
  set(value: unknown): Promise<unknown>;
}

declare global {
  interface Window {
    claude?: { use(name: "db"): Promise<{ doc(path: string): Doc } | null> };
  }
}

export type Saved = "saved" | "saving" | "here" | "nowhere";

const KEY = "ultrabot-plan";
const PATH = "drawings/current";
export const EMPTY: Plan = { walls: [], doors: [], route: [] };

const number = (v: unknown): v is number => typeof v === "number" && Number.isFinite(v);

function read(value: unknown): Kept | null {
  const v = value as Partial<Kept> | null | undefined;
  const p = v?.plan;
  if (!p || !number(v.at) || ![p.walls, p.doors, p.route].every(Array.isArray)) return null;
  const lines = (s: Plan["walls"]) => s.filter((l) => [l.ax, l.az, l.bx, l.bz].every(number));
  return { at: v.at, plan: { walls: lines(p.walls), doors: lines(p.doors), route: p.route.filter((q) => number(q.x) && number(q.z)) } };
}

function readHere(): Kept | null {
  try {
    return read(JSON.parse(localStorage.getItem(KEY) ?? "null"));
  } catch {
    return null;
  }
}

export class Store {
  private doc: Doc | null = null;
  private kept = readHere();
  private busy = false;
  private wanted: Kept | null = null;
  private timer = 0;

  constructor(private onState: (s: Saved) => void) {}

  get plan(): Plan {
    return this.kept?.plan ?? EMPTY;
  }

  /** Calls back with a newer drawing, if another device or an earlier visit left one. */
  async connect(onPlan: (plan: Plan) => void) {
    try {
      const db = await window.claude?.use("db");
      if (!db) return;
      const doc = db.doc(PATH);
      const snapshot = await doc.get();
      this.doc = doc;
      const there = snapshot.exists ? read(snapshot.data()) : null;
      if (there && there.at > (this.kept?.at ?? 0)) {
        this.kept = there;
        onPlan(there.plan);
        this.onState("saved");
      } else if (this.kept && this.kept.at !== there?.at) void this.send(this.kept);
      else if (there) this.onState("saved");
    } catch (error) {
      console.warn("The drawing is kept only in this browser.", error);
    }
  }

  save(plan: Plan) {
    this.kept = { at: Date.now(), plan };
    let here = true;
    try {
      localStorage.setItem(KEY, JSON.stringify(this.kept));
    } catch {
      here = false;
    }
    this.onState(this.doc ? "saving" : here ? "here" : "nowhere");
    clearTimeout(this.timer);
    const kept = this.kept;
    this.timer = window.setTimeout(() => void this.send(kept), 700);
  }

  /** One write at a time; of those that wait, only the last matters. */
  private async send(kept: Kept) {
    if (!this.doc) return;
    if (this.busy) {
      this.wanted = kept;
      return;
    }
    this.busy = true;
    try {
      await this.doc.set(kept);
      if (kept === this.kept) this.onState("saved");
    } catch (error) {
      console.warn("The drawing could not be saved.", error);
      this.onState("here");
    }
    this.busy = false;
    const next = this.wanted;
    this.wanted = null;
    if (next) void this.send(next);
  }
}
