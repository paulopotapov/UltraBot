import * as THREE from "three";
import { Kit } from "./kit";
import { CORRIDOR, CROSS, DEPTH, DOOR, FOOTPRINT, FURNITURE, LONG, ROOMS, ROOM_DEPTH, WALL, WALLS, WIDTH, place, roomBox, turnOf, type Furniture, type Room, type RoomKind } from "./layout";
import { lightUniforms, lit } from "./light";

type Part = "wall" | "matt" | "soft" | "gloss" | "steel" | "glow" | "glass";
type K = Kit<Part>;

export const WALL_HEIGHT = 1.25;
const GLASS_TOP = 2.25;
const TEAL = "#1d6a70";
const WHITE = "#e9ecee";
const GREY = "#a9b1b6";
const DARK = "#2b3138";

/** Floor colour, light colour and light strength of each kind of room. */
const LOOK: Record<RoomKind, [string, string, number]> = {
  ward: ["#b9c7c4", "#ffd7a6", 0.42],
  icu: ["#a9bccb", "#a8d4ff", 0.4],
  single: ["#c3c4bb", "#ffcf98", 0.4],
  theatre: ["#8fb3b0", "#d8f3ff", 0.6],
  imaging: ["#a3adbf", "#b9ccff", 0.42],
  lab: ["#c5cbd0", "#e6f1ff", 0.5],
  reception: ["#c8b9a2", "#ffc98c", 0.62],
  consultation: ["#c2bdb0", "#ffd9ac", 0.42],
  pharmacy: ["#b5c6b9", "#e9ffe9", 0.45],
  storage: ["#a7a9a8", "#ffe2b8", 0.26],
  charging: ["#8c9aa6", "#9dc4ff", 0.34],
};

const bed: (k: K) => void = (k) => {
  k.box("steel", [0.9, 0.07, 2], "#c5cbd0", [0, 0.36, 0]);
  k.box("matt", [0.55, 0.22, 1.2], "#8d969c", [0, 0.14, 0], [0, 0, 0], 0.03);
  for (const x of [-0.38, 0.38]) for (const z of [-0.85, 0.85]) k.rod("matt", 0.06, 0.05, DARK, [x + 0.025, 0.035, z], [0, 0, Math.PI / 2], 14);
  k.box("soft", [0.88, 0.15, 1.35], "#eef1f3", [0, 0.43, -0.33], [0, 0, 0], 0.06);
  k.box("soft", [0.88, 0.14, 0.72], "#eef1f3", [0, 0.53, 0.63], [-0.36, 0, 0], 0.06);
  k.box("soft", [0.93, 0.13, 1.12], "#6fa3a8", [0, 0.475, -0.4], [0, 0, 0], 0.06);
  k.box("soft", [0.93, 0.05, 0.16], "#f4f6f7", [0, 0.575, 0.18], [0, 0, 0], 0.025);
  k.box("soft", [0.55, 0.12, 0.34], "#ffffff", [0, 0.72, 0.72], [-0.36, 0, 0], 0.055);
  k.box("gloss", [0.94, 0.42, 0.05], WHITE, [0, 0.5, 1.03], [0, 0, 0], 0.025);
  k.box("gloss", [0.94, 0.36, 0.05], WHITE, [0, 0.38, -1.03], [0, 0, 0], 0.025);
  for (const x of [-0.47, 0.47]) k.box("gloss", [0.03, 0.2, 0.62], WHITE, [x, 0.6, 0.25], [0, 0, 0], 0.015);
};

const chair: (k: K) => void = (k) => {
  k.box("soft", [0.5, 0.08, 0.48], "#2e7c80", [0, 0.41, 0], [0, 0, 0], 0.035);
  k.box("soft", [0.5, 0.46, 0.07], "#2e7c80", [0, 0.46, -0.24], [-0.12, 0, 0], 0.03);
  for (const x of [-0.2, 0.2]) for (const z of [-0.18, 0.18]) k.rod("steel", 0.014, 0.42, "#c8ccd0", [x, 0, z], [0, 0, 0], 10);
};

const screen = (k: K, w: number, h: number, at: [number, number, number], turn: number, color: string) => {
  k.within(at[0], at[1], at[2], turn, () => {
    k.box("matt", [w, h, 0.035], "#16191d", [0, 0, 0], [0, 0, 0], 0.012);
    k.add("glow", new THREE.PlaneGeometry(w * 0.92, h * 0.86), "#0b2a33", [0, h / 2, 0.0185]);
    for (let i = 0; i < 3; i++) k.add("glow", new THREE.PlaneGeometry(w * (0.7 - i * 0.14), h * 0.045), i === 1 ? "#ffd27a" : color, [-w * 0.05 * i - 0.01, h * (0.72 - i * 0.22), 0.0195]);
  });
};

const boxes = (k: K, w: number, y: number, z: number, seed: number) => {
  let x = -w / 2;
  for (let i = 0; x < w / 2 - 0.14; i++) {
    const n = Math.abs(Math.sin(seed * 12.9 + i * 78.2)) % 1;
    const wide = 0.1 + n * 0.16;
    if (n > 0.18) k.box("matt", [wide - 0.02, 0.12 + n * 0.15, 0.24], ["#d8dcdf", "#5e9aa0", "#c9a77d", "#8ca6bd", "#e7e4da"][Math.floor(n * 50) % 5] ?? WHITE, [x + wide / 2, y, z], [0, 0, 0], 0.008);
    x += wide;
  }
};

/** Each piece stands on the origin and looks towards +z, away from the wall behind it. Beds have their head at +z. */
const DRAW: Record<Furniture, (k: K, seed: number) => void> = {
  bed,
  bedside: (k) => {
    k.box("gloss", [0.46, 0.68, 0.42], WHITE, [0, 0.06, 0]);
    k.box("matt", [0.48, 0.03, 0.44], "#b98f63", [0, 0.74, 0], [0, 0, 0], 0.012);
    for (const y of [0.24, 0.5]) k.box("steel", [0.16, 0.016, 0.02], GREY, [0, y, -0.215]);
    k.rod("soft", 0.035, 0.1, "#ffffff", [0.1, 0.77, 0]);
    k.rod("steel", 0.05, 0.02, "#c9a56a", [-0.12, 0.77, 0.05]);
    k.rod("glow", 0.075, 0.12, "#ffcf8a", [-0.12, 0.9, 0.05], [0, 0, 0], 20, 0.05);
  },
  monitor: (k) => {
    k.rod("steel", 0.018, 1.35, "#c8ccd0", [0, 0.05, 0]);
    for (let i = 0; i < 5; i++) k.box("matt", [0.04, 0.035, 0.27], DARK, [Math.sin(i * 1.257) * 0.13, 0.04, Math.cos(i * 1.257) * 0.13], [0, i * 1.257, 0]);
    k.within(0, 0, 0, Math.PI, () => screen(k, 0.42, 0.3, [0, 1.25, 0.03], 0, "#6ff0b0"));
  },
  drip: (k) => {
    k.rod("steel", 0.012, 1.85, "#d3d7da", [0, 0.04, 0], [0, 0, 0], 10);
    for (let i = 0; i < 5; i++) k.box("matt", [0.03, 0.03, 0.25], GREY, [Math.sin(i * 1.257) * 0.12, 0.03, Math.cos(i * 1.257) * 0.12], [0, i * 1.257, 0]);
    k.box("steel", [0.26, 0.014, 0.014], "#d3d7da", [0, 1.86, 0]);
    k.box("gloss", [0.11, 0.2, 0.04], "#dfeef2", [0.1, 1.62, 0], [0, 0, 0], 0.02);
    k.box("matt", [0.13, 0.2, 0.1], "#4a7f9a", [0, 1.05, 0.05]);
  },
  ventilator: (k) => {
    k.box("gloss", [0.4, 0.75, 0.42], WHITE, [0, 0.12, 0], [0, 0, 0], 0.04);
    k.box("matt", [0.46, 0.08, 0.48], DARK, [0, 0.04, 0]);
    k.within(0, 0, 0, Math.PI, () => screen(k, 0.38, 0.3, [0, 0.95, 0.1], 0, "#7cd3ff"));
    k.add("matt", new THREE.TorusGeometry(0.2, 0.018, 8, 24, Math.PI * 1.1), "#7fb4d8", [0.24, 0.8, -0.1], [0, 0.6, 0]);
  },
  chair,
  sofa: (k) => {
    k.box("soft", [1.65, 0.36, 0.72], "#c08a5a", [0, 0.08, 0.02], [0, 0, 0], 0.08);
    k.box("soft", [1.65, 0.5, 0.2], "#c08a5a", [0, 0.34, -0.3], [-0.08, 0, 0], 0.08);
    for (const x of [-0.76, 0.76]) k.box("soft", [0.16, 0.52, 0.74], "#ad7a4e", [x, 0.08, 0.02], [0, 0, 0], 0.07);
  },
  sink: (k) => {
    k.box("gloss", [0.9, 0.8, 0.48], "#d5dadc", [0, 0.05, 0]);
    k.box("gloss", [0.94, 0.05, 0.52], "#f6f8f9", [0, 0.85, 0], [0, 0, 0], 0.015);
    k.box("matt", [0.5, 0.012, 0.32], "#7d878d", [0, 0.892, 0.02], [0, 0, 0], 0.005);
    k.add("steel", new THREE.TorusGeometry(0.09, 0.012, 8, 18, Math.PI), "#dfe3e6", [0, 1.04, -0.08], [0, Math.PI / 2, 0]);
    k.rod("steel", 0.013, 0.15, "#dfe3e6", [0, 0.9, -0.17]);
  },
  wardrobe: (k) => {
    k.box("matt", [1.2, 1.95, 0.52], "#c9ab84", [0, 0, 0], [0, 0, 0], 0.015);
    k.box("matt", [0.008, 1.85, 0.01], "#7d6748", [0, 0.05, 0.26]);
    for (const x of [-0.07, 0.07]) k.box("steel", [0.016, 0.3, 0.02], GREY, [x, 0.9, 0.27]);
  },
  table: (k) => {
    k.box("steel", [0.5, 0.12, 0.8], "#b9bfc4", [0, 0.02, 0], [0, 0, 0], 0.04);
    k.box("steel", [0.26, 0.62, 0.34], "#d3d7da", [0, 0.12, 0], [0, 0, 0], 0.04);
    k.box("steel", [0.56, 0.05, 1.95], "#c5cbd0", [0, 0.76, 0]);
    for (const [z, l] of [[-0.62, 0.68], [0.08, 0.66], [0.73, 0.56]] as const) k.box("soft", [0.55, 0.09, l], "#22302f", [0, 0.81, z], [0, 0, 0], 0.035);
    for (const x of [-0.5, 0.5]) k.box("soft", [0.5, 0.05, 0.14], "#22302f", [x, 0.83, 0.35], [0, -0.25 * Math.sign(x), 0], 0.02);
  },
  lamp: (k) => {
    // Hangs from a slender boom, since the model has no ceiling.
    k.rod("steel", 0.045, 2.55, "#d3d7da", [1.55, 0, 1.75]);
    k.rod("steel", 0.22, 0.05, "#b9bfc4", [1.55, 0, 1.75]);
    k.box("steel", [0.06, 0.06, 2.35], "#d3d7da", [0.78, 2.5, 0.88], [0, 0.725, 0]);
    for (const [x, z, r] of [[0, 0, 0.36], [0.45, 0.75, 0.24]] as const) {
      k.rod("gloss", r, 0.09, "#f3f5f6", [x, 2.1, z], [0, 0, 0], 32, r * 0.75);
      k.rod("steel", 0.02, 0.36, "#d3d7da", [x, 2.17, z]);
      k.add("glow", new THREE.CircleGeometry(r * 0.86, 32), "#f3fbff", [x, 2.098, z], [Math.PI / 2, 0, 0]);
    }
  },
  anaesthesia: (k) => {
    k.box("gloss", [0.62, 0.85, 0.5], "#dfe6e8", [0, 0.1, 0], [0, 0, 0], 0.03);
    for (const y of [0.22, 0.45, 0.68]) k.box("matt", [0.54, 0.012, 0.01], "#8b969c", [0, y, 0.252]);
    k.box("gloss", [0.66, 0.05, 0.56], TEAL, [0, 0.95, 0]);
    k.box("matt", [0.6, 0.55, 0.16], "#cfd6d9", [0, 1, -0.16]);
    screen(k, 0.4, 0.28, [-0.08, 1.4, 0], 0.15, "#6ff0b0");
    for (const x of [-0.2, 0.2]) k.rod("steel", 0.05, 0.6, x < 0 ? "#3f7f4f" : "#e8ebed", [x, 0.12, -0.32]);
  },
  scanner: (k) => {
    const ring = new THREE.Shape();
    ring.absarc(0, 0, 1.02, 0, Math.PI * 2);
    ring.holes.push(new THREE.Path().absarc(0, 0, 0.4, 0, Math.PI * 2, true));
    const g = new THREE.ExtrudeGeometry(ring, { depth: 1.25, bevelEnabled: true, bevelSize: 0.07, bevelThickness: 0.09, bevelSegments: 5, curveSegments: 56 });
    k.add("gloss", g, "#eef1f4", [0, 1.12, -0.62]);
    k.add("glow", new THREE.TorusGeometry(0.47, 0.012, 8, 64), "#66c8ff", [0, 1.12, -0.72]);
    k.box("gloss", [1.7, 0.3, 1.3], "#dde2e6", [0, 0, 0], [0, 0, 0], 0.05);
    k.box("gloss", [0.5, 0.62, 1.5], "#dde2e6", [0, 0, -1.75], [0, 0, 0], 0.06);
    k.box("soft", [0.52, 0.08, 2.5], "#33506b", [0, 0.78, -1.35], [0, 0, 0], 0.035);
    k.box("soft", [0.4, 0.09, 0.3], "#e9edf0", [0, 0.86, -0.4], [0, 0, 0], 0.04);
    for (const x of [-0.78, 0.78]) screen(k, 0.24, 0.16, [x, 1.35, -0.74], Math.PI, "#66c8ff");
  },
  bench: (k, seed) => {
    k.box("gloss", [2.3, 0.82, 0.6], "#dfe3e5", [0, 0.05, 0]);
    for (let i = 1; i < 4; i++) k.box("matt", [0.008, 0.74, 0.006], "#8b969c", [-1.15 + i * 0.575, 0.09, 0.3]);
    k.box("matt", [2.36, 0.045, 0.68], "#30383f", [0, 0.87, 0], [0, 0, 0], 0.01);
    k.box("gloss", [0.55, 0.42, 0.42], "#eef1f3", [-0.75, 0.915, -0.05], [0, 0, 0], 0.04);
    screen(k, 0.46, 0.3, [0.1, 0.98, -0.1], 0, "#7cd3ff");
    k.box("matt", [0.06, 0.08, 0.06], DARK, [0.1, 0.915, -0.1]);
    if (seed % 2 < 1) microscope(k, 0.75, 0.915, 0);
    else for (let i = 0; i < 5; i++) k.rod("gloss", 0.02, 0.16, ["#7fc1d8", "#d88f7f", "#d9c56f"][i % 3] ?? WHITE, [0.6 + i * 0.075, 0.915, 0], [0, 0, 0], 12);
  },
  island: (k) => {
    k.box("gloss", [0.9, 0.82, 3.1], "#dfe3e5", [0, 0.05, 0]);
    k.box("matt", [1.02, 0.045, 3.22], "#30383f", [0, 0.87, 0], [0, 0, 0], 0.01);
    k.box("steel", [0.3, 0.03, 2.9], "#c5cbd0", [0, 1.28, 0]);
    for (const z of [-1.35, 0, 1.35]) k.box("steel", [0.03, 0.38, 0.03], "#c5cbd0", [0, 0.91, z]);
    for (let i = 0; i < 13; i++) k.rod("gloss", 0.035, 0.1 + (i % 3) * 0.05, ["#8fc7d6", "#d6a78f", "#e6e2c8", "#9fb6d9"][i % 4] ?? WHITE, [(i % 2) * 0.12 - 0.06, 1.31, -1.3 + i * 0.215], [0, 0, 0], 14);
    for (const z of [-1, 0.15, 1.05]) {
      microscope(k, 0.32, 0.915, z);
      k.box("gloss", [0.3, 0.2, 0.36], "#e6eaed", [-0.32, 0.915, z + 0.2], [0, 0, 0], 0.04);
    }
  },
  shelf: (k, seed) => {
    for (const x of [-0.78, 0.78]) k.box("steel", [0.03, 1.9, 0.36], "#c5cbd0", [x, 0, 0]);
    k.box("matt", [1.56, 1.88, 0.015], "#d7dcdf", [0, 0, -0.17], [0, 0, 0], 0.004);
    for (let i = 0; i < 5; i++) {
      const y = 0.08 + i * 0.4;
      k.box("steel", [1.56, 0.025, 0.36], "#d6dadd", [0, y, 0], [0, 0, 0], 0.005);
      if (i < 4) boxes(k, 1.5, y + 0.025, 0.02, seed + i);
    }
  },
  desk: (k) => {
    k.box("matt", [1.6, 0.045, 0.72], "#c39a6b", [0, 0.72, 0], [0, 0, 0], 0.012);
    for (const x of [-0.72, 0.72]) k.box("matt", [0.04, 0.72, 0.62], "#e6e9eb", [x, 0, 0]);
    screen(k, 0.58, 0.36, [0, 0.9, -0.15], 0, "#7cd3ff");
    k.box("matt", [0.05, 0.15, 0.05], DARK, [0, 0.76, -0.17]);
    k.box("matt", [0.42, 0.018, 0.14], "#dfe3e6", [0, 0.766, 0.14], [0, 0, 0], 0.006);
    k.box("matt", [0.22, 0.05, 0.3], "#f4f1e8", [0.52, 0.766, 0.05], [0, 0.2, 0], 0.006);
  },
  couch: (k) => {
    k.box("matt", [0.6, 0.5, 1.7], "#dfe3e5", [0, 0.03, 0], [0, 0, 0], 0.03);
    k.box("soft", [0.68, 0.11, 1.85], "#2f6f86", [0, 0.54, 0], [0, 0, 0], 0.045);
    k.box("soft", [0.5, 0.09, 0.3], "#f4f6f7", [0, 0.64, 0.72], [0, 0, 0], 0.04);
  },
  counter: (k) => {
    k.box("matt", [2.3, 1.05, 0.5], "#b88a5b", [0, 0, -0.06], [0, 0, 0], 0.04);
    k.box("gloss", [2.4, 0.05, 0.68], "#f3f5f6", [0, 1.05, 0], [0, 0, 0], 0.02);
    k.box("glow", [2.1, 0.02, 0.012], "#ffcf8a", [0, 0.16, -0.316], [0, 0, 0], 0.004);
    for (const x of [-0.55, 0.45]) screen(k, 0.46, 0.3, [x, 1.13, 0.1], 0.1, "#7cd3ff");
  },
  plant: (k, seed) => {
    k.rod("matt", 0.15, 0.36, "#e6e2da", [0, 0, 0], [0, 0, 0], 24, 0.2);
    k.rod("matt", 0.185, 0.01, "#3a2c22", [0, 0.352, 0], [0, 0, 0], 24);
    for (let i = 0; i < 26; i++) {
      const a = i * 2.4 + seed;
      const lean = 0.25 + (i / 26) * 0.95;
      const leaf = new THREE.SphereGeometry(1, 8, 6).scale(0.055, 0.3, 0.012).translate(0, 0.32, 0).rotateX(lean).rotateY(a);
      k.add("soft", leaf, i % 3 ? "#3f7d4c" : "#5b9a58", [0, 0.42 + (1 - i / 26) * 0.42, 0]);
    }
    k.rod("matt", 0.014, 0.55, "#5b4632", [0, 0.34, 0], [0, 0, 0], 8);
  },
  trolley: (k, seed) => {
    for (const y of [0.18, 0.55, 0.88]) k.box("steel", [0.8, 0.03, 0.48], "#d3d7da", [0, y, 0]);
    for (const x of [-0.38, 0.38]) for (const z of [-0.21, 0.21]) {
      k.rod("steel", 0.013, 0.86, "#c8ccd0", [x, 0.07, z], [0, 0, 0], 8);
      k.rod("matt", 0.035, 0.03, DARK, [x + 0.015, 0.02, z], [0, 0, Math.PI / 2], 12);
    }
    boxes(k, 0.7, 0.21, 0, seed);
    boxes(k, 0.7, 0.58, 0, seed + 3);
    k.box("soft", [0.5, 0.05, 0.32], "#4f8f96", [0, 0.91, 0], [0, 0, 0], 0.02);
  },
  dock: (k) => {
    k.box("gloss", [0.56, 0.62, 0.16], "#e6e9ec", [0, 0, 0.1], [0, 0, 0], 0.04);
    k.box("matt", [0.34, 0.1, 0.03], DARK, [0, 0.16, 0.01]);
    k.box("glow", [0.4, 0.018, 0.012], "#58e0a0", [0, 0.52, 0.018], [0, 0, 0], 0.004);
    k.box("matt", [0.7, 0.012, 1.05], "#46525c", [0, 0.001, -0.56], [0, 0, 0], 0.005);
  },
  curtain: (k) => {
    k.box("steel", [0.02, 0.02, 2.5], "#c8ccd0", [0, 2.02, 0]);
    k.rod("steel", 0.014, 2.02, "#c8ccd0", [0, 0, -1.24], [0, 0, 0], 8);
    // Pulled back to the wall, in folds.
    for (let i = 0; i < 12; i++) k.rod("soft", 0.042, 1.72, i % 2 ? "#8fbcbb" : "#7dabab", [i % 2 ? 0.022 : -0.022, 0.28, 0.35 + i * 0.072], [0, 0, 0], 10);
  },
};

function microscope(k: K, x: number, y: number, z: number) {
  k.box("matt", [0.16, 0.03, 0.2], DARK, [x, y, z]);
  k.box("matt", [0.05, 0.26, 0.05], "#e6eaed", [x, y + 0.02, z - 0.07]);
  k.rod("matt", 0.022, 0.2, DARK, [x, y + 0.18, z + 0.01], [0.5, 0, 0], 12);
  k.box("steel", [0.12, 0.012, 0.12], "#8b969c", [x, y + 0.12, z + 0.02]);
}

function canvasOf(scale: number): [HTMLCanvasElement, CanvasRenderingContext2D] {
  const c = document.createElement("canvas");
  c.width = Math.round(WIDTH * scale);
  c.height = Math.round(DEPTH * scale);
  const g = c.getContext("2d", { willReadFrequently: true });
  if (!g) throw new Error("This browser cannot draw the floor plan.");
  g.scale(scale, scale);
  return [c, g];
}

const line = (g: CanvasRenderingContext2D, ax: number, az: number, bx: number, bz: number) => {
  g.beginPath();
  g.moveTo(ax, az);
  g.lineTo(bx, bz);
  g.stroke();
};

const box = (g: CanvasRenderingContext2D, r: Room, inset = 0) => {
  const b = roomBox(r);
  g.beginPath();
  g.rect(b.x0 + inset, b.z0 + inset, b.x1 - b.x0 - 2 * inset, b.z1 - b.z0 - 2 * inset);
};

/**
 * Soft shade around walls and furniture, on a small picture of its own. The blur is done by hand:
 * Safari has no canvas filters, and without a graphics card they take most of a minute.
 */
function shade(scale: number, blur: number, strength: number, grow: number): HTMLCanvasElement {
  const [canvas, g] = canvasOf(scale);
  g.lineWidth = WALL + grow;
  g.lineCap = "round";
  for (const w of WALLS) line(g, w.ax, w.az, w.bx, w.bz);
  for (const r of ROOMS)
    for (const item of FURNITURE[r.kind]) {
      const size = FOOTPRINT[item.kind];
      if (!size) continue;
      const p = place(r, item.u, item.v);
      g.save();
      g.translate(p.x, p.z);
      g.rotate(-turnOf(r, item));
      g.fillRect(-size[0], -size[1], size[0] * 2, size[1] * 2);
      g.restore();
    }
  const { width, height } = canvas;
  const image = g.getImageData(0, 0, width, height);
  let from = new Float32Array(width * height);
  let to = new Float32Array(width * height);
  for (let i = 0; i < from.length; i++) from[i] = image.data[i * 4 + 3] ?? 0;
  const reach = Math.max(1, Math.round(blur * scale));
  // Two running averages in each direction come close to a round blur.
  for (const [lines, length, step, next] of [[height, width, 1, width], [width, height, width, 1], [height, width, 1, width], [width, height, width, 1]] as const) {
    for (let k = 0; k < lines; k++) {
      const at = (i: number) => from[k * next + Math.max(0, Math.min(length - 1, i)) * step] ?? 0;
      let sum = 0;
      for (let i = -reach; i <= reach; i++) sum += at(i);
      for (let i = 0; i < length; i++) {
        to[k * next + i * step] = sum / (2 * reach + 1);
        sum += at(i + reach + 1) - at(i - reach);
      }
    }
    [from, to] = [to, from];
  }
  for (let i = 0; i < from.length; i++) {
    image.data.set([8, 18, 24], i * 4);
    image.data[i * 4 + 3] = (from[i] ?? 0) * strength;
  }
  g.putImageData(image, 0, 0);
  return canvas;
}

/** The floor as a painted plan: room colours, joints, guide lines, names, and shade next to walls and furniture. */
function paintFloor(scale: number): HTMLCanvasElement {
  const [canvas, g] = canvasOf(scale);
  g.fillStyle = "#b4bdc0";
  g.fillRect(0, 0, WIDTH, DEPTH);
  for (const r of ROOMS) {
    g.fillStyle = LOOK[r.kind][0];
    box(g, r);
    g.fill();
  }
  g.strokeStyle = "rgba(20,35,40,.10)";
  g.lineWidth = 0.012;
  for (let x = 0; x < WIDTH; x += 1.1) line(g, x, 0, x, DEPTH);
  for (let z = 0.35; z < DEPTH; z += 1.1) line(g, 0, z, WIDTH, z);

  // Guide lines along both sides of every corridor.
  g.lineWidth = 0.09;
  for (const [color, side] of [[TEAL, -1.35], ["#d39a43", 1.35]] as const) {
    g.strokeStyle = color;
    for (const z of LONG) line(g, 0.4, z + side, WIDTH - 0.4, z + side);
    for (const x of CROSS) line(g, x + side, LONG[0] + 1.35, x + side, LONG[1] - 1.35);
  }
  g.setLineDash([0.35, 0.35]);
  g.strokeStyle = "rgba(255,255,255,.35)";
  g.lineWidth = 0.05;
  for (const z of LONG) line(g, 0.6, z, WIDTH - 0.6, z);
  g.setLineDash([]);

  g.textAlign = "center";
  g.textBaseline = "middle";
  for (const r of ROOMS) {
    const b = roomBox(r);
    g.strokeStyle = "rgba(255,255,255,.28)";
    g.lineWidth = 0.05;
    box(g, r, 0.32);
    g.stroke();
    g.fillStyle = "#6c787d";
    g.fillRect(r.door.x - DOOR / 2, r.door.z - 0.09, DOOR, 0.18);
    // Names are read from the south, where the camera starts.
    g.fillStyle = "rgba(18,40,46,.62)";
    g.font = "650 0.62px 'Atkinson Hyperlegible Next Variable', system-ui, sans-serif";
    const z = r.side === 1 ? b.z0 + 1.05 : b.z1 - 2.1;
    g.fillText(r.name, r.door.x, z, r.width - 1);
  }

  g.imageSmoothingQuality = "high";
  g.drawImage(shade(12, 0.3, 0.5, 0.25), 0, 0, WIDTH, DEPTH);
  g.drawImage(shade(40, 0.07, 0.6, 0.02), 0, 0, WIDTH, DEPTH);
  return canvas;
}

/** Warm and cool pools of light from lamps that are not drawn, kept inside their room. */
function paintLight(): HTMLCanvasElement {
  const [canvas, g] = canvasOf(12);
  g.fillStyle = "#000";
  g.fillRect(0, 0, WIDTH, DEPTH);
  g.globalCompositeOperation = "lighter";
  const pool = (x: number, z: number, radius: number, color: string, power: number) => {
    const c = new THREE.Color(color).convertLinearToSRGB();
    const f = g.createRadialGradient(x, z, 0, x, z, radius);
    for (let i = 0; i <= 8; i++) {
      const t = i / 8;
      const p = power * (1 - t * t) ** 2;
      f.addColorStop(t, `rgb(${[c.r, c.g, c.b].map((v) => Math.round(255 * Math.min(1, v * p))).join(",")})`);
    }
    g.fillStyle = f;
    g.fillRect(x - radius, z - radius, radius * 2, radius * 2);
  };
  for (const r of ROOMS) {
    const [, color, power] = LOOK[r.kind];
    const c = place(r, 0, ROOM_DEPTH / 2);
    g.save();
    box(g, r);
    g.clip();
    pool(c.x - 1.3, c.z, 4.6, color, power * 0.62);
    pool(c.x + 1.3, c.z, 4.6, color, power * 0.62);
    g.restore();
  }
  g.save();
  g.beginPath();
  for (const z of LONG) g.rect(0, z - CORRIDOR / 2, WIDTH, CORRIDOR);
  for (const x of CROSS) g.rect(x - CORRIDOR / 2, LONG[0], CORRIDOR, LONG[1] - LONG[0]);
  g.clip("nonzero");
  for (const z of LONG) for (let x = 2.75; x < WIDTH; x += 5.5) pool(x, z, 3.4, "#cfe0ff", 0.24);
  for (const x of CROSS) for (const z of [12.2, 15.6]) pool(x, z, 2.8, "#cfe0ff", 0.2);
  g.restore();
  return canvas;
}

/** The ground around the building: a faint light that falls off to the colour of the sky. */
function halo(): THREE.CanvasTexture {
  const c = document.createElement("canvas");
  c.width = c.height = 512;
  const g = c.getContext("2d");
  if (g) {
    const f = g.createRadialGradient(256, 256, 0, 256, 256, 256);
    for (const [t, color] of [[0, "#2c444b"], [0.14, "#20343b"], [0.3, "#13242a"], [0.6, "#0c181d"], [1, "#0a1418"]] as const) f.addColorStop(t, color);
    g.fillStyle = f;
    g.fillRect(0, 0, 512, 512);
  }
  const t = new THREE.CanvasTexture(c);
  t.colorSpace = THREE.SRGBColorSpace;
  return t;
}

export interface Mirror {
  texture: { value: THREE.Texture | null };
  matrix: { value: THREE.Matrix4 };
  strength: { value: number };
}

export interface Building {
  group: THREE.Group;
  floor: THREE.Mesh;
  /** Not drawn in the reflection. */
  hidden: THREE.Object3D[];
  mirror: Mirror;
}

export function building(maxTexture: number, trail: THREE.Texture): Building {
  const standard = (o: THREE.MeshStandardMaterialParameters) => lit(new THREE.MeshStandardMaterial({ vertexColors: true, ...o }));
  const materials: Record<Part, THREE.Material> = {
    wall: lit(new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.7 }), (s) => {
      // Darker near the floor, as corners are.
      s.fragmentShader = s.fragmentShader.replace("#include <color_fragment>", "#include <color_fragment>\ndiffuseColor.rgb *= 0.55 + 0.45 * smoothstep(0.0, 0.7, vPlace.y);");
    }),
    matt: standard({ roughness: 0.62 }),
    soft: standard({ roughness: 0.92 }),
    gloss: standard({ roughness: 0.28 }),
    steel: standard({ roughness: 0.3, metalness: 0.75 }),
    glow: new THREE.MeshBasicMaterial({ vertexColors: true }),
    glass: new THREE.MeshPhysicalMaterial({ color: "#a9dbe6", transparent: true, opacity: 0.13, roughness: 0.04, metalness: 0, depthWrite: false, side: THREE.DoubleSide, specularIntensity: 1 }),
  };
  const kit: K = new Kit<Part>();

  for (const w of WALLS) {
    const length = Math.hypot(w.bx - w.ax, w.bz - w.az);
    const outer = (w.ax === w.bx && (w.ax === 0 || w.ax === WIDTH)) || (w.az === w.bz && (w.az === 0 || w.az === DEPTH));
    kit.within((w.ax + w.bx) / 2, 0, (w.az + w.bz) / 2, w.ax === w.bx ? Math.PI / 2 : 0, () => {
      const thick = outer ? 0.24 : WALL;
      const full = length + (outer ? thick : 0);
      kit.box("wall", [full, WALL_HEIGHT, thick], "#dfe4e4", [0, 0, 0], [0, 0, 0], 0.004);
      kit.box("matt", [full + 0.01, 0.045, thick + 0.03], "#f4f7f7", [0, WALL_HEIGHT, 0], [0, 0, 0], 0.012);
      kit.box("matt", [full, 0.1, thick + 0.025], "#4d5c61", [0, 0, 0], [0, 0, 0], 0.008);
      for (const side of [-1, 1]) {
        kit.box("wall", [full - 0.04, 0.34, 0.012], "#6f9d9e", [0, 0.56, (side * thick) / 2], [0, 0, 0], 0.004);
        kit.box("matt", [full - 0.1, 0.11, 0.035], "#c79a66", [0, 0.86, side * (thick / 2 + 0.03)], [0, 0, 0], 0.016);
      }
      const top = outer ? 1.95 : GLASS_TOP;
      const panes = Math.max(1, Math.round(length / 1.8));
      if (!outer && length > 1) {
        kit.add("glass", new THREE.PlaneGeometry(length, top - WALL_HEIGHT - 0.045), "#ffffff", [0, (top + WALL_HEIGHT + 0.045) / 2, 0]);
        kit.box("steel", [length, 0.03, 0.045], "#c9d0d3", [0, top, 0], [0, 0, 0], 0.006);
        for (let i = 0; i <= panes; i++) kit.box("steel", [0.028, top - WALL_HEIGHT, 0.04], "#c9d0d3", [-length / 2 + (length * i) / panes, WALL_HEIGHT, 0], [0, 0, 0], 0.005);
      }
    });
  }

  ROOMS.forEach((r, n) => {
    kit.within(r.door.x, 0, r.door.z, 0, () => {
      for (const x of [-1, 1]) kit.box("matt", [0.09, GLASS_TOP + 0.06, 0.2], TEAL, [x * (DOOR / 2 + 0.03), 0, 0], [0, 0, 0], 0.012);
      kit.box("matt", [DOOR + 0.15, 0.1, 0.2], TEAL, [0, GLASS_TOP - 0.02, 0], [0, 0, 0], 0.012);
      kit.box("glow", [DOOR * 0.5, 0.018, 0.012], "#bfe9ff", [0, GLASS_TOP + 0.02, -r.side * 0.106], [0, 0, 0], 0.004);
      // The sliding door, left open along the wall on the corridor side.
      kit.add("glass", new THREE.PlaneGeometry(1.1, 2.05), "#ffffff", [DOOR / 2 + 0.62, 1.07, -r.side * 0.14]);
      kit.box("steel", [0.03, 0.5, 0.05], "#c9d0d3", [DOOR / 2 + 0.16, 0.85, -r.side * 0.14]);
    });
    kit.within(r.door.x, 0, r.door.z, r.side === 1 ? 0 : Math.PI, () => {
      FURNITURE[r.kind].forEach((item, i) => kit.within(item.u, 0, item.v, item.turn ?? 0, () => DRAW[item.kind](kit, n * 3 + i)));
    });
  });
  for (const z of LONG) for (const x of [0.45, WIDTH - 0.45]) kit.within(x, 0, z + 1.25, 0, () => DRAW.plant(kit, x + z));

  const group = kit.build(materials);
  const glass = group.children.find((c) => c.name === "glass");

  const mirror: Mirror = { texture: { value: null }, matrix: { value: new THREE.Matrix4() }, strength: { value: 1 } };
  const scale = Math.min(maxTexture, 4096) / WIDTH;
  const map = new THREE.CanvasTexture(paintFloor(scale));
  map.colorSpace = THREE.SRGBColorSpace;
  map.anisotropy = 12;
  const light = new THREE.CanvasTexture(paintLight());
  light.colorSpace = THREE.SRGBColorSpace;
  // The plan is painted with z downwards, so the first row of the picture is z = 0.
  light.flipY = false;
  lightUniforms.roomLight.value = light;

  const floorMaterial = lit(new THREE.MeshStandardMaterial({ map, roughness: 0.42 }), (s) => {
    Object.assign(s.uniforms, { mirrorMap: mirror.texture, mirrorMatrix: mirror.matrix, mirrorStrength: mirror.strength, trailMap: { value: trail } });
    s.vertexShader = s.vertexShader
      .replace("#include <common>", "#include <common>\nuniform mat4 mirrorMatrix; varying vec4 vMirror;")
      .replace("#include <project_vertex>", "#include <project_vertex>\nvMirror = mirrorMatrix * modelMatrix * vec4(transformed, 1.0);");
    s.fragmentShader = s.fragmentShader
      .replace(
        "#include <common>",
        `#include <common>
        uniform sampler2D mirrorMap; uniform sampler2D trailMap; uniform float mirrorStrength; varying vec4 vMirror;
        float grain(vec2 p) { return fract(sin(dot(floor(p), vec2(127.1, 311.7))) * 43758.5453); }`,
      )
      .replace(
        "#include <map_fragment>",
        `#include <map_fragment>
        float close = 1.0 - smoothstep(4.0, 16.0, length(vViewPosition));
        diffuseColor.rgb *= 1.0 + close * 0.10 * (grain(vPlace.xz * 90.0) - 0.5) + close * 0.10 * (grain(vPlace.xz * 37.0) - 0.5);`,
      )
      .replace(
        "#include <opaque_fragment>",
        `vec2 at = vMirror.xy / vMirror.w;
        float facing = clamp(dot(normalize(vViewPosition), normal), 0.0, 1.0);
        float shine = mix(0.05, 0.62, pow(1.0 - facing, 3.0)) * mirrorStrength;
        vec3 back = vec3(0.0);
        for (int i = -2; i <= 2; i++) back += textureLod(mirrorMap, at + vec2(float(i) * 0.0022, abs(float(i)) * 0.0015), 2.2).rgb * (i == 0 ? 0.32 : (i == 1 || i == -1) ? 0.22 : 0.12);
        outgoingLight = mix(outgoingLight, back, shine);
        float seen = texture2D(trailMap, vPlace.xz / plan).r;
        vec2 dots = abs(fract(vPlace.xz * 2.5) - 0.5);
        float mark = 1.0 - smoothstep(0.05, 0.10, length(dots));
        outgoingLight += vec3(0.05, 0.40, 0.62) * smoothstep(0.02, 1.1, seen) * (0.055 + mark * 0.5);
        #include <opaque_fragment>`,
      );
  });
  const floor = new THREE.Mesh(new THREE.PlaneGeometry(WIDTH, DEPTH).rotateX(-Math.PI / 2), floorMaterial);
  floor.position.set(WIDTH / 2, 0, DEPTH / 2);
  floor.receiveShadow = true;

  const base = new THREE.Mesh(new THREE.BoxGeometry(WIDTH + 0.9, 0.5, DEPTH + 0.9), new THREE.MeshStandardMaterial({ color: "#26363c", roughness: 0.5, metalness: 0.2 }));
  base.position.set(WIDTH / 2, -0.262, DEPTH / 2);
  base.receiveShadow = true;
  const ground = new THREE.Mesh(new THREE.CircleGeometry(150, 64).rotateX(-Math.PI / 2), new THREE.MeshBasicMaterial({ map: halo(), fog: true }));
  ground.position.set(WIDTH / 2, -0.51, DEPTH / 2);
  group.add(floor, base, ground);
  return { group, floor, hidden: [floor, base, ground, ...(glass ? [glass] : [])], mirror };
}
