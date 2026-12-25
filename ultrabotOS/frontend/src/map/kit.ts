import * as THREE from "three";
import { RoundedBoxGeometry } from "three/addons/geometries/RoundedBoxGeometry.js";
import { mergeGeometries } from "three/addons/utils/BufferGeometryUtils.js";

type Triple = [number, number, number];

/** One horizontal cut through a body: a rounded rectangle at a height. */
export interface Cut {
  y: number;
  w: number;
  d: number;
  r: number;
  /** Moves the cut forwards or backwards. */
  z?: number;
}

const ARC = 7;

function outline(c: Cut) {
  const r = Math.min(c.r, c.w / 2, c.d / 2);
  const points: { x: number; z: number }[] = [];
  for (let corner = 0; corner < 4; corner++) {
    const sx = corner === 0 || corner === 3 ? 1 : -1;
    const sz = corner < 2 ? 1 : -1;
    for (let i = 0; i <= ARC; i++) {
      const a = ((corner + i / ARC) * Math.PI) / 2;
      points.push({ x: sx * (c.w / 2 - r) + Math.cos(a) * r, z: sz * (c.d / 2 - r) + Math.sin(a) * r + (c.z ?? 0) });
    }
  }
  return points;
}

/** A skin over a stack of cuts. Shallow edges between bands are shaded smooth, sharp ones stay sharp. */
export function loft(cuts: Cut[], closed = true): THREE.BufferGeometry {
  const rings = cuts.map(outline);
  const n = rings[0]?.length ?? 0;
  const at = (ring: number, i: number) => {
    const p = rings[ring]?.[(i + n) % n] ?? { x: 0, z: 0 };
    return new THREE.Vector3(p.x, cuts[ring]?.y ?? 0, p.z);
  };
  const bands: THREE.Vector3[][] = [];
  for (let b = 0; b + 1 < cuts.length; b++) {
    bands.push(
      Array.from({ length: n }, (_, i) => {
        const along = at(b, i + 1).sub(at(b, i - 1)).add(at(b + 1, i + 1)).sub(at(b + 1, i - 1));
        return at(b + 1, i).sub(at(b, i)).cross(along).normalize();
      }),
    );
  }
  const position: number[] = [];
  const normal: number[] = [];
  const push = (p: THREE.Vector3, v: THREE.Vector3) => {
    position.push(p.x, p.y, p.z);
    normal.push(v.x, v.y, v.z);
  };
  const shade = (band: number, neighbour: number, i: number) => {
    const own = bands[band]?.[i % n] ?? new THREE.Vector3(0, 1, 0);
    const other = bands[neighbour]?.[i % n];
    return other && own.dot(other) > 0.72 ? own.clone().add(other).normalize() : own;
  };
  for (let b = 0; b < bands.length; b++) {
    for (let i = 0; i < n; i++) {
      const j = i + 1;
      const corners: [number, number][] = [[b, i], [b + 1, i], [b + 1, j], [b, i], [b + 1, j], [b, j]];
      for (const [ring, k] of corners) push(at(ring, k), shade(b, ring === b ? b - 1 : b + 1, k));
    }
  }
  if (closed) {
    for (const [ring, up] of [[0, -1], [cuts.length - 1, 1]] as const) {
      const v = new THREE.Vector3(0, up, 0);
      const middle = new THREE.Vector3(0, cuts[ring]?.y ?? 0, cuts[ring]?.z ?? 0);
      for (let i = 0; i < n; i++) {
        push(middle, v);
        push(at(ring, up > 0 ? i + 1 : i), v);
        push(at(ring, up > 0 ? i : i + 1), v);
      }
    }
  }
  const g = new THREE.BufferGeometry();
  g.setAttribute("position", new THREE.Float32BufferAttribute(position, 3));
  g.setAttribute("normal", new THREE.Float32BufferAttribute(normal, 3));
  return g;
}

/** Collects many small parts and joins them into one mesh for each material. */
export class Kit<M extends string> {
  private parts = new Map<M, THREE.BufferGeometry[]>();
  private frame = new THREE.Matrix4();

  /** Everything `draw` adds is moved and turned with the frame. */
  within(x: number, y: number, z: number, turn: number, draw: () => void) {
    const before = this.frame.clone();
    this.frame.multiply(new THREE.Matrix4().makeRotationY(turn).setPosition(x, y, z));
    draw();
    this.frame.copy(before);
  }

  add(material: M, geometry: THREE.BufferGeometry, color: THREE.ColorRepresentation, at: Triple = [0, 0, 0], turn: Triple = [0, 0, 0]) {
    const g = geometry.index ? geometry.toNonIndexed() : geometry.clone();
    for (const name of Object.keys(g.attributes)) if (name !== "position" && name !== "normal") g.deleteAttribute(name);
    g.applyMatrix4(new THREE.Matrix4().makeRotationFromEuler(new THREE.Euler(...turn)).setPosition(...at));
    g.applyMatrix4(this.frame);
    const c = new THREE.Color(color);
    const count = g.getAttribute("position").count;
    const colors = new Float32Array(count * 3);
    for (let i = 0; i < count; i++) c.toArray(colors, i * 3);
    g.setAttribute("color", new THREE.BufferAttribute(colors, 3));
    const list = this.parts.get(material);
    if (list) list.push(g);
    else this.parts.set(material, [g]);
  }

  /** A box with soft edges. `at` is the middle of its underside. */
  box(material: M, [w, h, d]: Triple, color: THREE.ColorRepresentation, [x, y, z]: Triple, turn: Triple = [0, 0, 0], r = 0.02) {
    const soft = Math.min(r, w / 2.01, h / 2.01, d / 2.01);
    this.add(material, new RoundedBoxGeometry(w, h, d, 2, soft), color, [x, y + h / 2, z], turn);
  }

  /** `at` is the middle of its underside. */
  rod(material: M, radius: number, h: number, color: THREE.ColorRepresentation, [x, y, z]: Triple, turn: Triple = [0, 0, 0], sides = 16, top = radius) {
    this.add(material, new THREE.CylinderGeometry(top, radius, h, sides), color, [x, y + h / 2, z], turn);
  }

  build(materials: Record<M, THREE.Material>, shadows = true): THREE.Group {
    const group = new THREE.Group();
    for (const [name, list] of this.parts) {
      const merged = mergeGeometries(list);
      list.forEach((g) => g.dispose());
      const mesh = new THREE.Mesh(merged, materials[name]);
      mesh.name = name;
      mesh.castShadow = shadows && !materials[name].transparent;
      mesh.receiveShadow = shadows;
      group.add(mesh);
    }
    return group;
  }
}
