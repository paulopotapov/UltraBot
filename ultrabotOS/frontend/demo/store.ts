import type { Plan } from "../src/map/plan";

/** Keeps the drawings, one for each floor: in the browser, and where the page runs as an artifact also in its database. */
export interface Sheet {
  id: string;
  name: string;
  /** Floors are listed in the order in which they were made. */
  made: number;
  /** When it was last changed. The newer of two copies counts. */
  at: number;
  plan: Plan;
}

interface Snapshot {
  id: string;
  data(): unknown;
}

interface Database {
  doc(path: string): { set(value: unknown): Promise<unknown> };
  collection(path: string): { get(): Promise<{ docs: Snapshot[] }> };
}

declare global {
  interface Window {
    claude?: { use(name: "db"): Promise<Database | null> };
  }
}

export type Saved = "saved" | "saving" | "here" | "nowhere";

const KEY = "ultrabot-floors";
/** The page first had a single drawing: this key, and this name in the database. */
const OLD_KEY = "ultrabot-plan";
const FIRST = "current";
export const EMPTY: Plan = { walls: [], doors: [], lifts: [], route: [] };

const number = (v: unknown): v is number => typeof v === "number" && Number.isFinite(v);

function read(id: string, value: unknown): Sheet | null {
  const v = value as Partial<Sheet> | null | undefined;
  const p = v?.plan as Partial<Plan> | undefined;
  if (!v || !p || !number(v.at)) return null;
  const lines = (s: unknown) => (Array.isArray(s) ? (s as Plan["walls"]).filter((l) => [l.ax, l.az, l.bx, l.bz].every(number)) : []);
  const route = Array.isArray(p.route) ? p.route.filter((q) => number(q.x) && number(q.z)) : [];
  return {
    id,
    name: typeof v.name === "string" ? v.name : id === FIRST ? "Farmácia" : "Sem nome",
    made: number(v.made) ? v.made : 0,
    at: v.at,
    plan: { walls: lines(p.walls), doors: lines(p.doors), lifts: lines(p.lifts), route },
  };
}

function readHere(): Sheet[] {
  try {
    const all = JSON.parse(localStorage.getItem(KEY) ?? "[]") as Sheet[];
    const old = read(FIRST, JSON.parse(localStorage.getItem(OLD_KEY) ?? "null"));
    return merge(all.flatMap((s) => read(s.id, s) ?? []), old ? [old] : []);
  } catch {
    return [];
  }
}

function merge(a: Sheet[], b: Sheet[]): Sheet[] {
  const all = new Map(a.map((s) => [s.id, s]));
  for (const s of b) if (s.at > (all.get(s.id)?.at ?? -1)) all.set(s.id, s);
  return [...all.values()].sort((x, y) => x.made - y.made);
}

export const create = (name: string): Sheet => ({ id: `f${Date.now().toString(36)}`, name, made: Date.now(), at: 0, plan: EMPTY });

export class Store {
  private db: Database | null = null;
  private busy = false;
  private waiting = new Map<string, Sheet>();
  private timer = 0;
  private here = readHere();

  constructor(private onState: (s: Saved) => void) {}

  get sheets(): Sheet[] {
    return this.here;
  }

  /** Calls back with all floors, once those that another device or an earlier visit left are known. */
  async connect(onSheets: (sheets: Sheet[]) => void) {
    try {
      const db = await window.claude?.use("db");
      if (!db) return;
      const { docs } = await db.collection("drawings").get();
      const there = docs.flatMap((d) => read(d.id, d.data()) ?? []);
      this.db = db;
      this.here = merge(this.here, there);
      for (const s of this.here) if (s.at > (there.find((t) => t.id === s.id)?.at ?? 0)) this.waiting.set(s.id, s);
      onSheets(this.here);
      if (this.waiting.size > 0) void this.send();
      else if (there.length > 0) this.onState("saved");
    } catch (error) {
      console.warn("The drawings are kept only in this browser.", error);
    }
  }

  /** Keeps a changed floor, and returns all of them. */
  save(changed: Sheet): Sheet[] {
    const sheet = { ...changed, at: Date.now() };
    this.here = merge(this.here.filter((s) => s.id !== sheet.id), [sheet]);
    let kept = true;
    try {
      localStorage.setItem(KEY, JSON.stringify(this.here));
    } catch {
      kept = false;
    }
    this.waiting.set(sheet.id, sheet);
    this.onState(this.db ? "saving" : kept ? "here" : "nowhere");
    clearTimeout(this.timer);
    this.timer = window.setTimeout(() => void this.send(), 700);
    return this.here;
  }

  /** One write at a time; of several changes to a floor, only the last is written. */
  private async send() {
    if (!this.db || this.busy) return;
    this.busy = true;
    try {
      for (let next = this.waiting.values().next().value; next; next = this.waiting.values().next().value) {
        const { id, ...value } = next;
        await this.db.doc(`drawings/${id}`).set(value);
        if (this.waiting.get(id) === next) this.waiting.delete(id);
      }
      this.onState("saved");
    } catch (error) {
      console.warn("The drawing could not be saved.", error);
      this.onState("here");
    }
    this.busy = false;
  }
}
