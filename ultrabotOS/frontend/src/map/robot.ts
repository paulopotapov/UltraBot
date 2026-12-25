import * as THREE from "three";
import { Kit, loft, type Cut } from "./kit";
import { lit } from "./light";

/**
 * The UltraBot, modelled after the product photo of MedRobots because no CAD file is available.
 * Only the wheel distance (0.5 m) and diameter (0.17 m) come from the robot's configuration.
 * All other sizes are estimated from the photo. Forward is +z.
 */
const WHEELS = 0.5;
const WHEEL_RADIUS = 0.085;
const COLUMN = { from: 0.6, to: 1.5, radius: 0.108, tube: 0.024 };
export const EYE = 1.56;

type Part = "paint" | "dark" | "metal" | "rubber";

const body = (cuts: Cut[]) => loft(cuts);
/** Rounds the edge at the top or bottom of a body: three narrow cuts instead of one. */
const edge = (c: Cut, by: number, up: 1 | -1): Cut[] =>
  [0, 0.35, 1].map((t) => {
    const a = (t * Math.PI) / 2;
    const inset = by * (1 - Math.cos(a));
    return { ...c, y: c.y - up * by * (1 - Math.sin(a)), w: c.w - 2 * inset, d: c.d - 2 * inset };
  });

function nameplate(): THREE.CanvasTexture {
  const canvas = document.createElement("canvas");
  canvas.width = 1024;
  canvas.height = 200;
  const g = canvas.getContext("2d");
  if (g) {
    g.fillStyle = "#23262c";
    g.textBaseline = "middle";
    g.font = "500 128px 'Helvetica Neue', Arial, sans-serif";
    g.fillText("Med", 40, 104);
    const w = g.measureText("Med").width;
    g.font = "400 128px 'Helvetica Neue', Arial, sans-serif";
    g.letterSpacing = "6px";
    g.fillText("ROBOTS", 56 + w, 104);
  }
  const t = new THREE.CanvasTexture(canvas);
  t.colorSpace = THREE.SRGBColorSpace;
  t.anisotropy = 8;
  return t;
}

/** A slot with round ends, lying in the plane z = 0. */
function slot(length: number, width: number, lean = 0): THREE.BufferGeometry {
  const s = new THREE.Shape();
  const r = width / 2;
  const h = length / 2 - r;
  s.absarc(0, h, r, 0, Math.PI, false);
  s.absarc(0, -h, r, Math.PI, Math.PI * 2, false);
  const g = new THREE.ShapeGeometry(s, 8);
  return g.applyMatrix4(new THREE.Matrix4().makeShear(0, 0, lean, 0, 0, 0));
}

export interface RobotShape {
  body: THREE.Group;
  caster: THREE.Group;
  wheel: THREE.Group;
  tubes: THREE.BufferGeometry;
  strip: THREE.BufferGeometry;
  halo: THREE.Texture;
}

function materials(): Record<Part, THREE.MeshStandardMaterial> {
  // The hull stands under its own lamp, which would otherwise wash it out.
  const own = (m: THREE.MeshStandardMaterial) => lit(m, undefined, 0.16);
  return {
    paint: own(new THREE.MeshPhysicalMaterial({ vertexColors: true, roughness: 0.34, clearcoat: 0.7, clearcoatRoughness: 0.12 })),
    dark: own(new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.55, metalness: 0.1 })),
    metal: own(new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.32, metalness: 0.85 })),
    rubber: own(new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.75 })),
  };
}

export function robotShape(): RobotShape {
  const mat = materials();
  const kit = new Kit<Part>();
  const white = "#f0f0f5";

  // Chassis: a full upper band, and below it a cross that leaves the corners free for the casters.
  kit.add("paint", body([{ y: 0.165, w: 0.62, d: 0.86, r: 0.075 }, { y: 0.29, w: 0.62, d: 0.86, r: 0.075 }, ...edge({ y: 0.305, w: 0.62, d: 0.86, r: 0.075 }, 0.012, 1)]), white);
  kit.add("paint", body([{ y: 0.062, w: 0.62, d: 0.56, r: 0.012 }, { y: 0.17, w: 0.62, d: 0.58, r: 0.012 }]), white);
  kit.add("paint", body([{ y: 0.05, w: 0.35, d: 0.875, r: 0.012 }, { y: 0.285, w: 0.35, d: 0.875, r: 0.012 }]), white);
  kit.add("dark", body([{ y: 0.052, w: 0.5, d: 0.5, r: 0.02 }, { y: 0.17, w: 0.55, d: 0.7, r: 0.02 }]), "#17191d");
  for (const x of [-1, 1]) for (const z of [-1, 1]) kit.box("dark", [0.0025, 0.235, 0.004], "#6d7078", [x * 0.1765, 0.05, z * 0.4372], [0, 0, 0], 0.001);

  // The dark gap, then the hood: a lip, the band with the front light, straight sides and four slopes.
  kit.add("dark", body([{ y: 0.3, w: 0.55, d: 0.78, r: 0.07 }, { y: 0.34, w: 0.55, d: 0.78, r: 0.07 }]), "#23242b");
  const lip = { w: 0.605, d: 0.85, r: 0.095 };
  kit.add("paint", body([...edge({ y: 0.33, ...lip }, 0.012, -1).reverse(), { y: 0.384, ...lip }, ...edge({ y: 0.392, ...lip }, 0.008, 1)]), white);
  kit.add("dark", body([{ y: 0.388, w: 0.575, d: 0.82, r: 0.085 }, { y: 0.408, w: 0.575, d: 0.82, r: 0.085 }]), "#d9d9ea");
  kit.add(
    "paint",
    body([
      { y: 0.404, w: 0.59, d: 0.835, r: 0.09 }, { y: 0.412, w: 0.605, d: 0.85, r: 0.095 }, { y: 0.468, w: 0.605, d: 0.85, r: 0.095 }, { y: 0.478, w: 0.6, d: 0.838, r: 0.095 },
      { y: 0.486, w: 0.588, d: 0.815, r: 0.095 }, { y: 0.572, w: 0.43, d: 0.42, r: 0.1 }, { y: 0.58, w: 0.405, d: 0.375, r: 0.1 }, { y: 0.583, w: 0.36, d: 0.33, r: 0.1 },
    ]),
    white,
  );
  kit.add("paint", new THREE.LatheGeometry([[0.185, 0.58], [0.182, 0.588], [0.165, 0.596], [0.15, 0.6], [0.146, 0.606], [0.138, 0.606], [0.136, 0.598], [0, 0.598]].map(([x, y]) => new THREE.Vector2(x, y)), 56), white);

  // Air slots in the front slope and the back slope.
  const slope = Math.atan2(0.0865, 0.2);
  for (const [end, count] of [[0, 6], [Math.PI, 5]] as const) {
    kit.within(0, 0, 0, end, () => {
      for (let i = 0; i < count; i++) {
        const x = (i - (count - 1) / 2) * 0.042;
        const lie: [number, number, number] = [slope - Math.PI / 2, 0, 0];
        kit.add("dark", slot(0.105, 0.021, 0.42), "#c9cad4", [x, 0.5318, 0.3115], lie);
        kit.add("dark", slot(0.1, 0.0165, 0.42), "#0c1020", [x, 0.5326, 0.3119], lie);
      }
    });
  }

  // Sensor windows, front and top.
  for (const [y, z, w] of [[0.358, 0.4256, 0.1], [EYE, 0.1512, 0.062]] as const) {
    kit.add("metal", slot(w, 0.021), "#a9abb2", [0, y, z], [0, 0, Math.PI / 2]);
    kit.add("dark", slot(w - 0.01, 0.012), "#14161a", [0, y, z + 0.0008], [0, 0, Math.PI / 2]);
  }

  // Lamp column: reflector core, dark fins, end sockets, and the cap.
  const { from, to, radius, tube } = COLUMN;
  kit.rod("metal", 0.062, to - from, "#7c7f86", [0, from, 0], [0, 0, 0], 8);
  for (let i = 0; i < 8; i++) {
    const a = ((i + 0.5) / 8) * Math.PI * 2;
    kit.box("metal", [0.034, to - from, 0.012], i % 2 ? "#5d6067" : "#24262b", [Math.sin(a) * 0.098, from, Math.cos(a) * 0.098], [0, a, 0], 0.003);
    const b = (i / 8) * Math.PI * 2;
    for (const y of [from, to - 0.022]) kit.rod("metal", tube + 0.003, 0.022, "#d6d8dd", [Math.sin(b) * radius, y, Math.cos(b) * radius], [0, 0, 0], 20);
  }
  kit.add("paint", new THREE.LatheGeometry([[0, 1.497], [0.143, 1.497], [0.15, 1.503], [0.15, 1.588], [0.147, 1.597], [0.138, 1.603], [0, 1.605]].map(([x, y]) => new THREE.Vector2(x, y)), 64), white);
  kit.rod("dark", 0.1505, 0.003, "#b9bbc4", [0, 1.572, 0], [0, 0, 0], 64);

  const shape = kit.build(mat);
  const plate = new THREE.MeshBasicMaterial({ map: nameplate(), transparent: true, polygonOffset: true, polygonOffsetFactor: -2, color: "#8b8b90" });
  for (const side of [-1, 1]) {
    const m = new THREE.Mesh(new THREE.PlaneGeometry(0.36, 0.0703), plate);
    m.position.set(side * 0.3112, 0.232, 0.02);
    m.rotation.y = (side * Math.PI) / 2;
    shape.add(m);
  }

  const caster = new Kit<Part>();
  for (const x of [-1, 1]) {
    caster.rod("rubber", 0.053, 0.02, "#6a6d73", [x * 0.029, -0.01, 0], [0, 0, Math.PI / 2], 28);
    caster.rod("paint", 0.038, 0.0215, "#c3c6cb", [x * 0.0292, -0.0107, 0], [0, 0, Math.PI / 2], 28);
  }
  caster.add("paint", new THREE.CylinderGeometry(0.05, 0.05, 0.04, 28), "#eceef2", [0, 0, 0], [0, 0, Math.PI / 2]);
  caster.rod("metal", 0.014, 0.09, "#8d9097", [0, 0.045, 0.012]);

  const wheel = new Kit<Part>();
  wheel.add("rubber", new THREE.CylinderGeometry(WHEEL_RADIUS, WHEEL_RADIUS, 0.04, 36), "#26282c", [0, 0, 0], [0, 0, Math.PI / 2]);
  wheel.add("rubber", new THREE.CylinderGeometry(0.06, 0.06, 0.043, 28), "#b5622a", [0, 0, 0], [0, 0, Math.PI / 2]);

  const tubes = new Kit<"t">();
  for (let i = 0; i < 8; i++) {
    const a = (i / 8) * Math.PI * 2;
    tubes.rod("t", tube, to - from - 0.04, "#ffffff", [Math.sin(a) * radius, from + 0.02, Math.cos(a) * radius], [0, 0, 0], 18);
  }
  const strip = loft([{ y: 0.3935, w: 0.594, d: 0.839, r: 0.09 }, { y: 0.4035, w: 0.594, d: 0.839, r: 0.09 }], false);
  const only = (g: THREE.Group) => (g.children[0] as THREE.Mesh).geometry;
  return { body: shape, caster: caster.build(mat), wheel: wheel.build(mat), tubes: only(tubes.build({ t: new THREE.MeshBasicMaterial() })), strip, halo: haloTexture() };
}

function haloTexture() {
  const c = document.createElement("canvas");
  c.width = c.height = 128;
  const g = c.getContext("2d");
  if (g) {
    const fade = g.createRadialGradient(64, 64, 0, 64, 64, 64);
    fade.addColorStop(0, "rgba(255,255,255,.55)");
    fade.addColorStop(0.3, "rgba(255,255,255,.18)");
    fade.addColorStop(1, "rgba(255,255,255,0)");
    g.fillStyle = fade;
    g.fillRect(0, 0, 128, 128);
  }
  return new THREE.CanvasTexture(c);
}

const TONES = { good: "#8f8cff", warn: "#ffa21f", bad: "#ff3b30", off: "#4b5560" } as const;
const OFF = new THREE.Color("#79bfe8");
const ON = new THREE.Color("#1a8dff");

export class RobotModel {
  readonly group = new THREE.Group();
  private hull = new THREE.Group();
  private tube: THREE.MeshStandardMaterial;
  private strip = new THREE.MeshBasicMaterial({ toneMapped: false });
  private halo: THREE.Sprite;
  private wheels: THREE.Group[] = [];
  private casters: THREE.Group[] = [];
  private lastHeading: number | null = null;

  constructor(shape: RobotShape) {
    this.tube = new THREE.MeshStandardMaterial({ color: "#7fc4ee", roughness: 0.22 });
    const tubes = new THREE.Mesh(shape.tubes, this.tube);
    tubes.castShadow = true;
    this.halo = new THREE.Sprite(new THREE.SpriteMaterial({ map: shape.halo, color: "#2b8cff", blending: THREE.AdditiveBlending, depthWrite: false, transparent: true }));
    this.halo.position.y = 1.05;
    this.halo.scale.set(1.5, 2.1, 1);
    this.hull.add(shape.body.clone(), tubes, new THREE.Mesh(shape.strip, this.strip));
    for (const x of [-1, 1]) {
      const w = shape.wheel.clone();
      w.position.set((x * WHEELS) / 2, WHEEL_RADIUS, 0);
      this.wheels.push(w);
      for (const z of [-1, 1]) {
        const c = shape.caster.clone();
        c.position.set(x * 0.268, 0.053, z * 0.372);
        this.casters.push(c);
      }
    }
    this.hull.add(...this.wheels, ...this.casters);
    this.group.add(this.hull, this.halo);
  }

  update(r: { x: number; z: number; heading: number; speed: number; glow: number; driven: number; unit: { tone: keyof typeof TONES } }, time: number, dt: number) {
    this.group.position.set(r.x, 0, r.z);
    this.group.rotation.y = r.heading;
    const turning = this.lastHeading === null || dt <= 0 ? 0 : Math.atan2(Math.sin(r.heading - this.lastHeading), Math.cos(r.heading - this.lastHeading)) / dt;
    this.lastHeading = r.heading;
    this.wheels.forEach((w, i) => (w.rotation.x = (r.driven + ((i ? -1 : 1) * r.heading * WHEELS) / 2) / WHEEL_RADIUS));
    for (const c of this.casters) {
      // A caster points where its mounting moves, as on a trolley.
      const vx = turning * c.position.z;
      const vz = r.speed - turning * c.position.x;
      if (Math.hypot(vx, vz) > 0.03) {
        const want = Math.atan2(vx, vz) - c.rotation.y;
        c.rotation.y += Math.atan2(Math.sin(want), Math.cos(want)) * Math.min(1, dt * 7);
      }
    }
    this.tube.color.copy(OFF).lerp(ON, r.glow);
    this.tube.emissive.copy(ON);
    this.tube.emissiveIntensity = r.glow * 1.7;
    this.halo.material.opacity = r.glow * 0.34;
    this.halo.visible = r.glow > 0.02;
    const pulse = r.unit.tone === "bad" ? 0.55 + 0.45 * Math.sin(time * 6) : r.unit.tone === "warn" ? 0.75 + 0.25 * Math.sin(time * 3) : 1;
    this.strip.color.set(TONES[r.unit.tone]).multiplyScalar(r.unit.tone === "off" ? 0.5 : 1.9 * pulse);
  }

  dispose() {
    this.tube.dispose();
    this.strip.dispose();
    this.halo.material.dispose();
  }
}
