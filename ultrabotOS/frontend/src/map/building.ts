import * as THREE from "three";
import { Kit } from "./kit";
import { lit } from "./light";
import { WALL, length, type Floor, type Point } from "./plan";
import { cast, near } from "./simulation";

type Part = "wall" | "cap" | "door" | "lift" | "glass";

const WALL_HEIGHT = 1.2;
const DOOR_HEIGHT = 2.05;
const LIFT_HEIGHT = 2.3;
const UNKNOWN = "#0f1c22";
const FREE = "#41555f";
/** How far the scanner that makes the map sees, and the size of the cells it is kept in. */
const SEES = 12;
const CELL = 0.05;

/**
 * The floor as a mapping program shows it: light where a scanner on the route has seen that it is free,
 * dark where nothing is known, and a grid of one metre.
 */
function paintFloor(floor: Floor, maxTexture: number): THREE.CanvasTexture {
  const { width, depth, walls, track } = floor;
  const canvas = document.createElement("canvas");
  const scale = Math.min(1 / CELL, Math.min(maxTexture, 4096) / Math.max(width, depth));
  canvas.width = Math.ceil(width * scale);
  canvas.height = Math.ceil(depth * scale);
  const g = canvas.getContext("2d");
  if (!g) throw new Error("This browser cannot draw the floor plan.");
  g.scale(scale, scale);
  g.fillStyle = UNKNOWN;
  g.fillRect(0, 0, width, depth);

  g.fillStyle = FREE;
  let last: Point | undefined;
  for (const p of track) {
    if (last && Math.hypot(p.x - last.x, p.z - last.z) < 0.4) continue;
    const from = last ?? p;
    const steps = Math.max(1, Math.ceil(Math.hypot(p.x - from.x, p.z - from.z) / 0.8));
    for (let i = 1; i <= steps; i++) {
      const at = { x: from.x + ((p.x - from.x) * i) / steps, z: from.z + ((p.z - from.z) * i) / steps };
      const lines = near(walls, at, SEES);
      g.beginPath();
      for (let k = 0; k < 360; k++) {
        const a = (k / 180) * Math.PI;
        const d = cast(lines, at, Math.sin(a), Math.cos(a), SEES);
        g.lineTo(at.x + Math.sin(a) * d, at.z + Math.cos(a) * d);
      }
      g.fill();
    }
    last = p;
  }

  g.lineWidth = 0.05;
  for (const [every, color] of [[1, "rgba(170,205,215,.07)"], [5, "rgba(170,205,215,.11)"]] as const) {
    g.strokeStyle = color;
    g.beginPath();
    for (let x = every; x < width; x += every) {
      g.moveTo(x, 0);
      g.lineTo(x, depth);
    }
    for (let z = every; z < depth; z += every) {
      g.moveTo(0, z);
      g.lineTo(width, z);
    }
    g.stroke();
  }
  // A soft dark edge along the walls sets them on the floor.
  for (const [wide, alpha] of [[0.7, 0.1], [0.5, 0.14], [0.32, 0.2]] as const) {
    g.strokeStyle = `rgba(6,14,18,${alpha})`;
    g.lineWidth = wide;
    g.lineCap = "round";
    g.beginPath();
    for (const w of walls) {
      g.moveTo(w.ax, w.az);
      g.lineTo(w.bx, w.bz);
    }
    g.stroke();
  }
  const map = new THREE.CanvasTexture(canvas);
  map.colorSpace = THREE.SRGBColorSpace;
  map.anisotropy = 12;
  return map;
}

/** Walls, door frames, lifts and the floor of a plan. Nothing else: this is a map, not a place. */
export function building(floor: Floor, maxTexture: number, trail: THREE.Texture): THREE.Group {
  const kit = new Kit<Part>();
  const along = (s: Floor["walls"][number], draw: (l: number) => void) =>
    kit.within((s.ax + s.bx) / 2, 0, (s.az + s.bz) / 2, -Math.atan2(s.bz - s.az, s.bx - s.ax), () => draw(length(s)));
  for (const w of floor.walls) {
    along(w, (l) => {
      kit.box("wall", [l + WALL, WALL_HEIGHT, WALL], "#a9bac2", [0, 0, 0], [0, 0, 0], 0.004);
      kit.box("cap", [l + WALL, 0.04, WALL], "#f2f8fa", [0, WALL_HEIGHT, 0], [0, 0, 0], 0.004);
    });
  }
  for (const d of floor.doors) {
    along(d, (l) => {
      for (const side of [-1, 1]) kit.box("door", [0.1, DOOR_HEIGHT, 0.22], "#e0a23c", [side * (l / 2 - 0.02), 0, 0], [0, 0, 0], 0.01);
      kit.box("door", [l + 0.06, 0.1, 0.22], "#e0a23c", [0, DOOR_HEIGHT, 0], [0, 0, 0], 0.01);
      kit.box("door", [l, 0.012, WALL], "#7d6433", [0, 0, 0], [0, 0, 0], 0.004);
    });
  }
  // A lift is open on all sides here: the walls around it are drawn like any other.
  for (const s of floor.lifts) {
    const w = Math.abs(s.bx - s.ax);
    const d = Math.abs(s.bz - s.az);
    kit.within((s.ax + s.bx) / 2, 0, (s.az + s.bz) / 2, 0, () => {
      kit.box("lift", [w, 0.01, d], "#2b5c86", [0, 0, 0], [0, 0, 0], 0.004);
      for (const turn of [1, -1]) kit.box("lift", [Math.hypot(w, d) - 0.15, 0.008, 0.06], "#9fd0f5", [0, 0.008, 0], [0, turn * Math.atan2(d, w), 0], 0.003);
      for (const y of [0, LIFT_HEIGHT]) {
        for (const side of [-1, 1]) {
          kit.box("lift", [w, 0.07, 0.07], "#5aa9e6", [0, y, (side * d) / 2], [0, 0, 0], 0.01);
          kit.box("lift", [0.07, 0.07, d], "#5aa9e6", [(side * w) / 2, y, 0], [0, 0, 0], 0.01);
        }
      }
      for (const x of [-1, 1]) for (const z of [-1, 1]) kit.box("lift", [0.07, LIFT_HEIGHT, 0.07], "#5aa9e6", [(x * w) / 2, 0, (z * d) / 2], [0, 0, 0], 0.01);
      kit.add("glass", new THREE.BoxGeometry(w, LIFT_HEIGHT, d), "#ffffff", [0, LIFT_HEIGHT / 2, 0]);
    });
  }
  const group = kit.build({
    wall: lit(new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.75 }), (s) => {
      // Darker near the floor, as corners are.
      s.fragmentShader = s.fragmentShader.replace("#include <color_fragment>", "#include <color_fragment>\ndiffuseColor.rgb *= 0.6 + 0.4 * smoothstep(0.0, 0.8, vPlace.y);");
    }),
    cap: lit(new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.6 })),
    door: lit(new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.5 })),
    lift: lit(new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.5 })),
    glass: new THREE.MeshBasicMaterial({ color: "#5aa9e6", transparent: true, opacity: 0.12, depthWrite: false, side: THREE.DoubleSide }),
  });

  const material = lit(new THREE.MeshStandardMaterial({ map: paintFloor(floor, maxTexture), roughness: 0.7 }), (s) => {
    s.uniforms.trailMap = { value: trail };
    s.fragmentShader = s.fragmentShader.replace("#include <common>", "#include <common>\nuniform sampler2D trailMap;").replace(
      "#include <opaque_fragment>",
      `float seen = texture2D(trailMap, vPlace.xz / plan).r;
      outgoingLight += vec3(0.02, 0.13, 0.22) * smoothstep(0.02, 1.1, seen);
      #include <opaque_fragment>`,
    );
  });
  const ground = new THREE.Mesh(new THREE.PlaneGeometry(floor.width, floor.depth).rotateX(-Math.PI / 2), material);
  ground.position.set(floor.width / 2, 0, floor.depth / 2);
  ground.receiveShadow = true;
  group.add(ground);
  return group;
}
