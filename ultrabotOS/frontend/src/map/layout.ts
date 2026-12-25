/**
 * An invented hospital floor. It is not a copy of a real place.
 * Metres; x runs along the corridors, z across them, y up.
 */
export interface Point {
  x: number;
  z: number;
}

export type RoomKind = "ward" | "icu" | "single" | "theatre" | "imaging" | "lab" | "reception" | "consultation" | "pharmacy" | "storage" | "charging";

export interface Room {
  name: string;
  kind: RoomKind;
  /** Middle of the door, on the wall towards the corridor. */
  door: Point;
  width: number;
  /** 0: north corridor, 1: south corridor. */
  corridor: 0 | 1;
  /** Which way the room extends from its door: 1 towards larger z, -1 towards smaller z. */
  side: 1 | -1;
}

export interface Segment {
  ax: number;
  az: number;
  bx: number;
  bz: number;
}

export interface Item {
  kind: Furniture;
  /** Across the room from the middle of the door. */
  u: number;
  /** Into the room, away from the door. */
  v: number;
  turn?: number;
}

export type Furniture =
  | "bed" | "bedside" | "monitor" | "drip" | "ventilator" | "chair" | "sofa" | "sink" | "wardrobe" | "table" | "lamp" | "anaesthesia"
  | "scanner" | "bench" | "island" | "shelf" | "desk" | "couch" | "counter" | "plant" | "trolley" | "dock" | "curtain";

export const WIDTH = 44;
export const DEPTH = 27.8;
export const ROOM_DEPTH = 7;
export const DOOR = 1.6;
export const WALL = 0.14;
/** Middle line of the two long corridors, and of the three that join them. */
export const LONG = [8.7, 19.1] as const;
export const CROSS = [1.7, 22, 42.3] as const;
export const CORRIDOR = 3.4;

const row = (names: [string, RoomKind][], from: number, width: number, z: number, corridor: 0 | 1, side: 1 | -1): Room[] =>
  names.map(([name, kind], i) => ({ name, kind, door: { x: from + width * (i + 0.5), z }, width, corridor, side }));

const OUTER = WIDTH / 6;
const INNER = 8.45;

export const ROOMS: Room[] = [
  ...row([["Ward 1", "ward"], ["Ward 2", "ward"], ["Charging bay", "charging"], ["Intensive care", "icu"], ["Isolation 1", "single"], ["Isolation 2", "single"]], 0, OUTER, 7, 0, -1),
  ...row([["Theatre 1", "theatre"]], 3.4, INNER, 10.4, 0, 1),
  ...row([["Theatre 2", "theatre"]], 3.4 + INNER, INNER, 17.4, 1, -1),
  ...row([["Imaging", "imaging"]], 23.7, INNER, 10.4, 0, 1),
  ...row([["Laboratory", "lab"]], 23.7 + INNER, INNER, 17.4, 1, -1),
  ...row([["Reception", "reception"], ["Consultation", "consultation"], ["Ward 3", "ward"], ["Ward 4", "ward"], ["Pharmacy", "pharmacy"], ["Storage", "storage"]], 0, OUTER, 20.8, 1, 1),
];

export const CHARGING = ROOMS.findIndex((r) => r.kind === "charging");

/** From the frame of a room (u, v) to the floor. Rooms on the far side are turned, not mirrored. */
export const place = (room: Room, u: number, v: number): Point => ({ x: room.door.x + u * room.side, z: room.door.z + v * room.side });

export function roomBox(room: Room) {
  const far = room.door.z + ROOM_DEPTH * room.side;
  return { x0: room.door.x - room.width / 2, x1: room.door.x + room.width / 2, z0: Math.min(room.door.z, far), z1: Math.max(room.door.z, far) };
}

export function roomAt(p: Point): Room | undefined {
  return ROOMS.find((r) => {
    const b = roomBox(r);
    return p.x > b.x0 && p.x < b.x1 && p.z > b.z0 && p.z < b.z1;
  });
}

function buildWalls(): Segment[] {
  const walls: Segment[] = [
    { ax: 0, az: 0, bx: WIDTH, bz: 0 },
    { ax: 0, az: DEPTH, bx: WIDTH, bz: DEPTH },
    { ax: 0, az: 0, bx: 0, bz: DEPTH },
    { ax: WIDTH, az: 0, bx: WIDTH, bz: DEPTH },
  ];
  for (const r of ROOMS) {
    const { x0, x1, z0, z1 } = roomBox(r);
    const z = r.door.z;
    walls.push({ ax: x0, az: z, bx: r.door.x - DOOR / 2, bz: z }, { ax: r.door.x + DOOR / 2, az: z, bx: x1, bz: z });
    if (x0 > 0.1) walls.push({ ax: x0, az: z0, bx: x0, bz: z1 });
    // The two blocks in the middle also need the walls that no neighbour or outer wall gives them.
    if (z0 > 10 && z1 < 18) {
      const back = z + ROOM_DEPTH * r.side;
      walls.push({ ax: x0, az: back, bx: x1, bz: back });
      if (Math.abs(x1 - 20.3) < 0.1 || Math.abs(x1 - 40.6) < 0.1) walls.push({ ax: x1, az: z0, bx: x1, bz: z1 });
    }
  }
  return walls;
}

export const WALLS = buildWalls();

const WARD: Item[] = [-2.2, 2.2].flatMap((u): Item[] => [
  { kind: "bed", u, v: 5.75 },
  { kind: "bedside", u: u + 0.85 * Math.sign(-u), v: 6.6 },
  { kind: "monitor", u: u + 0.8 * Math.sign(u), v: 6.55 },
  { kind: "curtain", u: u + 1.25 * Math.sign(u), v: 5.6 },
]);

/** Side furniture stays within 0.6 m of the walls, and the paths below stay clear of all of it. */
export const FURNITURE: Record<RoomKind, Item[]> = {
  ward: [...WARD, { kind: "sink", u: -3.3, v: 1.7, turn: Math.PI / 2 }, { kind: "wardrobe", u: 3.3, v: 1.8, turn: -Math.PI / 2 }, { kind: "chair", u: 3.2, v: 3.4, turn: -Math.PI / 2 }],
  icu: [-2.45, 0, 2.45].flatMap((u): Item[] => [
    { kind: "bed", u, v: 5.75 },
    { kind: "monitor", u: u + 0.75, v: 6.5 },
    { kind: "ventilator", u: u - 0.8, v: 6.4 },
    { kind: "drip", u: u + 0.7, v: 5.7 },
  ]).concat({ kind: "sink", u: -3.3, v: 1.7, turn: Math.PI / 2 }, { kind: "trolley", u: 3.2, v: 2.2, turn: Math.PI / 2 }),
  single: [
    { kind: "bed", u: 0, v: 5.75 }, { kind: "monitor", u: 0.85, v: 6.55 }, { kind: "drip", u: -0.8, v: 6.3 }, { kind: "sofa", u: 3.15, v: 5.2, turn: -Math.PI / 2 },
    { kind: "sink", u: -3.3, v: 1.8, turn: Math.PI / 2 }, { kind: "wardrobe", u: -3.3, v: 4.4, turn: Math.PI / 2 }, { kind: "plant", u: 3.2, v: 6.5 },
  ],
  theatre: [
    { kind: "table", u: 0, v: 3.7 }, { kind: "lamp", u: 0, v: 3.7 }, { kind: "anaesthesia", u: 1.15, v: 4.9, turn: -0.5 }, { kind: "trolley", u: -1.2, v: 3.2, turn: Math.PI / 2 },
    { kind: "monitor", u: -1.05, v: 4.8 }, { kind: "shelf", u: -3.85, v: 3.4, turn: Math.PI / 2 }, { kind: "shelf", u: 3.85, v: 3.4, turn: -Math.PI / 2 }, { kind: "sink", u: 3.8, v: 1.2, turn: -Math.PI / 2 },
  ],
  imaging: [{ kind: "scanner", u: 0.3, v: 4.5 }, { kind: "desk", u: -3.75, v: 2.2, turn: Math.PI / 2 }, { kind: "shelf", u: 3.85, v: 4.6, turn: -Math.PI / 2 }, { kind: "plant", u: 3.8, v: 1 }],
  lab: [
    { kind: "island", u: 0, v: 3.9 }, { kind: "bench", u: -3.8, v: 2.4, turn: Math.PI / 2 }, { kind: "bench", u: -3.8, v: 5, turn: Math.PI / 2 },
    { kind: "bench", u: 3.8, v: 2.4, turn: -Math.PI / 2 }, { kind: "shelf", u: 3.85, v: 5, turn: -Math.PI / 2 },
  ],
  reception: [
    { kind: "counter", u: 2.1, v: 5.2 }, { kind: "plant", u: 3.2, v: 0.6 }, { kind: "plant", u: -3.2, v: 6.5 },
    ...[1.5, 2.2, 2.9, 3.6, 4.3, 5].map((v): Item => ({ kind: "chair", u: -3.25, v, turn: Math.PI / 2 })),
    ...[-2.2, -1.5, -0.8].map((u): Item => ({ kind: "chair", u, v: 6.6 })),
  ],
  consultation: [
    { kind: "desk", u: -1.6, v: 5.6 }, { kind: "chair", u: -1.6, v: 4.5, turn: Math.PI }, { kind: "couch", u: 3.1, v: 4.6 }, { kind: "sink", u: 3.3, v: 1.8, turn: -Math.PI / 2 },
    { kind: "wardrobe", u: -3.3, v: 2, turn: Math.PI / 2 }, { kind: "plant", u: -3.2, v: 6.5 },
  ],
  pharmacy: [
    { kind: "shelf", u: -1.25, v: 3.1, turn: Math.PI / 2 }, { kind: "shelf", u: -1.25, v: 4.8, turn: Math.PI / 2 }, { kind: "shelf", u: 1.25, v: 3.1, turn: -Math.PI / 2 }, { kind: "shelf", u: 1.25, v: 4.8, turn: -Math.PI / 2 },
    ...[2, 3.7, 5.4].flatMap((v): Item[] => [{ kind: "shelf", u: -3.42, v, turn: Math.PI / 2 }, { kind: "shelf", u: 3.42, v, turn: -Math.PI / 2 }]),
  ],
  storage: [
    ...[2, 3.7, 5.4].map((v): Item => ({ kind: "shelf", u: -3.42, v, turn: Math.PI / 2 })), { kind: "trolley", u: 3.1, v: 2 }, { kind: "trolley", u: 3.1, v: 3.2 },
    { kind: "bed", u: 2.7, v: 5.6 }, { kind: "drip", u: 1.7, v: 6.5 }, { kind: "drip", u: 1.3, v: 6.6 }, { kind: "ventilator", u: 0.6, v: 6.5 },
  ],
  charging: [-3, -1.8, -0.6, 0.6, 1.8, 3].map((u): Item => ({ kind: "dock", u, v: 6.75 })),
};

export const DOCKS = FURNITURE.charging.map((d) => d.u);
export const DOCK_V = 6.12;

/** Where a robot goes inside each kind of room, in the frame of the room. Starts and ends at the door. */
export const SWEEPS: Record<RoomKind, [number, number][]> = {
  ward: [[0, 0.9], [-2.4, 1.3], [-2.4, 3.9], [-0.2, 4], [-0.2, 6], [0.3, 6], [0.3, 4], [2.4, 3.9], [2.4, 1.3], [0.9, 2.6], [0, 0.9]],
  icu: [[0, 0.9], [-2.4, 1.3], [-2.4, 3.9], [2.4, 3.9], [2.4, 2.6], [-1.2, 2.6], [-1, 1.6], [0, 0.9]],
  single: [[0, 0.9], [-1.9, 1.3], [-1.9, 5.8], [-1.7, 3.8], [1.8, 3.8], [1.8, 5.8], [2.2, 3.4], [2.2, 1.5], [0, 2.5], [0, 0.9]],
  theatre: [[0, 0.9], [-2.6, 1.3], [-2.6, 5.9], [0, 6.2], [2.6, 5.9], [2.6, 1.6], [0.2, 1.7], [0, 0.9]],
  imaging: [[0, 0.9], [-2.3, 1.3], [-2.3, 5.9], [-2.1, 3.4], [-1.7, 1.4], [2.5, 1.3], [2.5, 5.9], [2.4, 2.4], [0, 0.9]],
  lab: [[0, 0.9], [-1.9, 1.3], [-1.9, 6.1], [1.9, 6.1], [1.9, 1.3], [0, 0.9]],
  reception: [[0, 0.9], [-2, 1.3], [-2, 5.2], [-0.5, 5.4], [-0.5, 2.4], [0.9, 2.4], [0.9, 3.8], [2.4, 3.8], [2.4, 1.6], [0, 0.9]],
  consultation: [[0, 0.9], [-2.1, 1.4], [-2.1, 3.4], [0.6, 3.4], [0.6, 5.9], [1.7, 5.9], [1.7, 1.6], [0, 0.9]],
  pharmacy: [[0, 0.9], [-2.3, 1.3], [-2.35, 6.1], [0, 6.2], [0, 1.9], [0, 6.2], [2.35, 6.1], [2.3, 1.3], [0, 0.9]],
  storage: [[0, 0.9], [-2.3, 1.3], [-2.3, 6], [-0.8, 5.8], [-0.8, 1.8], [0.9, 1.9], [0.9, 5.4], [1.8, 3.6], [1.8, 1.5], [0, 0.9]],
  charging: [[0, 0.9]],
};

/** Half width and half depth of the footprint, for shadows on the floor and for the lidar. Not listed: too thin to matter. */
export const FOOTPRINT: Partial<Record<Furniture, [number, number]>> = {
  bed: [0.5, 1.08], bedside: [0.25, 0.22], ventilator: [0.24, 0.26], chair: [0.27, 0.27], sofa: [0.85, 0.4], sink: [0.45, 0.25], wardrobe: [0.6, 0.27],
  table: [0.3, 1], anaesthesia: [0.35, 0.3], scanner: [1.05, 0.85], bench: [1.15, 0.33], island: [0.5, 1.6], shelf: [0.8, 0.2], desk: [0.8, 0.36], couch: [0.36, 0.95],
  counter: [1.15, 0.35], plant: [0.2, 0.2], trolley: [0.42, 0.26], dock: [0.3, 0.12],
};

const rectangle = (c: Point, w: number, d: number, turn: number): Segment[] => {
  const cos = Math.cos(turn);
  const sin = Math.sin(turn);
  const at = (x: number, z: number): [number, number] => [c.x + x * cos + z * sin, c.z - x * sin + z * cos];
  const corners = [at(-w, -d), at(w, -d), at(w, d), at(-w, d)];
  return corners.map(([ax, az], i) => {
    const [bx, bz] = corners[(i + 1) % 4] ?? [ax, az];
    return { ax, az, bx, bz };
  });
};

export const turnOf = (room: Room, item: Item) => (item.turn ?? 0) + (room.side === 1 ? 0 : Math.PI);

export const OBSTACLES: Segment[] = ROOMS.flatMap((room) =>
  FURNITURE[room.kind].flatMap((item) => {
    const size = FOOTPRINT[item.kind];
    return size ? rectangle(place(room, item.u, item.v), size[0], size[1], turnOf(room, item)) : [];
  }),
);

/** The way between two doors along the middle of the corridors. */
export function route(from: Room, to: Room): Point[] {
  const a = { x: from.door.x, z: LONG[from.corridor] };
  const b = { x: to.door.x, z: LONG[to.corridor] };
  if (from.corridor === to.corridor) return Math.abs(a.x - b.x) < 0.5 ? [a] : [a, b];
  const cost = (x: number) => Math.abs(a.x - x) + Math.abs(b.x - x);
  const x = CROSS.reduce<number>((best, c) => (cost(c) < cost(best) ? c : best), CROSS[0]);
  return [a, { x, z: a.z }, { x, z: b.z }, b];
}

/** Moves a line sideways, to the right of the direction of travel. */
export function keepRight(line: Point[], by: number): Point[] {
  const dirs = line.slice(1).map((p, i) => {
    const q = line[i] ?? p;
    const n = Math.hypot(p.x - q.x, p.z - q.z) || 1;
    return { x: (p.x - q.x) / n, z: (p.z - q.z) / n };
  });
  return line.map((p, i) => {
    const before = dirs[i - 1] ?? dirs[i];
    const after = dirs[i] ?? dirs[i - 1];
    if (!before || !after) return p;
    const straight = Math.abs(before.x * after.z - before.z * after.x) < 0.01;
    const x = -before.z - (straight ? 0 : after.z);
    const z = before.x + (straight ? 0 : after.x);
    return { x: p.x + x * by, z: p.z + z * by };
  });
}

/** Cuts the corners of a line twice, by at most `cut` metres, so that a robot can drive it. */
export function round(line: Point[], cut = 0.6): Point[] {
  let points = line;
  for (let pass = 0; pass < 3; pass++) {
    const next: Point[] = [];
    points.forEach((p, i) => {
      const a = points[i - 1];
      const b = points[i + 1];
      if (!a || !b) return void next.push(p);
      for (const q of [a, b]) {
        const d = Math.hypot(q.x - p.x, q.z - p.z);
        const t = d > 0 ? Math.min(cut / 2 ** pass, d * 0.25) / d : 0;
        next.push({ x: p.x + (q.x - p.x) * t, z: p.z + (q.z - p.z) * t });
      }
    });
    points = next;
  }
  return points;
}
