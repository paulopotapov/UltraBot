import * as THREE from "three";
import { Kit } from "./kit";
import { CELL, FREE, type Occupancy } from "./occupancy";
import { WALL, length, type Floor } from "./plan";

/** The colours of the dashboard, read from its styles, so that the map follows the theme. */
export interface Palette {
  unknown: THREE.Color;
  free: THREE.Color;
  wall: THREE.Color;
  line: THREE.Color;
  accent: THREE.Color;
  laser: THREE.Color;
  odometry: THREE.Color;
  light: THREE.Color;
  person: THREE.Color;
  goal: THREE.Color;
}

export function paletteOf(host: HTMLElement): Palette {
  const style = getComputedStyle(host);
  const read = (name: string, fallback: string) => new THREE.Color(style.getPropertyValue(name).trim() || fallback);
  return {
    unknown: read("--map-unknown", "#c9d4d2"),
    free: read("--map-free", "#ffffff"),
    wall: read("--map-occupied", "#24403f"),
    line: read("--line-2", "#7d918d"),
    accent: read("--accent", "#0b6168"),
    laser: read("--bad", "#b3261e"),
    odometry: read("--series-2", "#c9561b"),
    light: read("--map-light", "#58b7ea"),
    person: read("--warn", "#8a5200"),
    goal: read("--series-1", "#257de0"),
  };
}

const HEIGHT = 0.6;
const DOOR = 0.95;
const LIFT = 1.1;

/** The cells of the grid as the ground, with a line between them, and a stronger one at every metre. */
export class Ground {
  readonly group = new THREE.Group();
  private texture: THREE.DataTexture;
  private walls: THREE.InstancedMesh | undefined;
  private box = new THREE.BoxGeometry(CELL * 0.94, HEIGHT, CELL * 0.94);
  private paint: THREE.MeshLambertMaterial;
  private drawn = -1;

  constructor(
    private grid: Occupancy,
    colors: Palette,
  ) {
    this.texture = new THREE.DataTexture(grid.cells, grid.columns, grid.rows);
    this.texture.magFilter = this.texture.minFilter = THREE.NearestFilter;
    this.paint = new THREE.MeshLambertMaterial({ color: colors.wall });
    const width = grid.columns * CELL;
    const depth = grid.rows * CELL;
    const material = new THREE.ShaderMaterial({
      uniforms: {
        cells: { value: this.texture },
        size: { value: new THREE.Vector2(grid.columns, grid.rows) },
        unknown: { value: colors.unknown },
        clear: { value: colors.free },
        line: { value: colors.line },
        light: { value: colors.light },
      },
      vertexShader: "varying vec2 at; void main() { at = position.xz; gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0); }",
      fragmentShader: `varying vec2 at; uniform sampler2D cells; uniform vec2 size; uniform vec3 unknown, clear, line, light;
        float grid(vec2 p, float wide) { vec2 w = fwidth(p); vec2 d = abs(fract(p - 0.5) - 0.5) / max(w, vec2(1e-5)); return (1.0 - clamp(min(d.x, d.y) / wide, 0.0, 1.0)) * (1.0 - smoothstep(0.16, 0.42, max(w.x, w.y))); }
        void main() {
          vec2 cell = at / ${CELL.toFixed(3)};
          vec4 c = texture2D(cells, (floor(cell) + 0.5) / size);
          bool inside = cell.x >= 0.0 && cell.y >= 0.0 && cell.x < size.x && cell.y < size.y;
          float known = inside ? step(${(FREE / 510).toFixed(3)}, c.r) : 0.0;
          vec3 color = mix(unknown, mix(clear, light, min(0.62, c.g * 0.8)), known);
          color = mix(color, line, grid(cell, 1.0) * mix(0.12, 0.5, known));
          color = mix(color, line, grid(at, 1.3) * mix(0.18, 0.42, known));
          gl_FragColor = vec4(color, 1.0);
          #include <colorspace_fragment>
        }`,
    });
    // The unknown goes on beyond the grid, so that the map has no edge.
    const sheet = (more: number) => new THREE.PlaneGeometry(width + more, depth + more).rotateX(-Math.PI / 2).translate(width / 2, 0, depth / 2);
    const ground = new THREE.Mesh(sheet(240), material);
    const shade = new THREE.Mesh(sheet(4), new THREE.ShadowMaterial({ opacity: 0.2 }));
    shade.position.y = 0.004;
    shade.receiveShadow = true;
    this.group.add(ground, shade);
    this.update();
  }

  /** Brings the picture up to date with the grid. */
  update() {
    this.texture.needsUpdate = true;
    if (this.drawn === this.grid.version) return;
    this.drawn = this.grid.version;
    const cells = this.grid.occupied();
    if (!this.walls || cells.length > this.walls.instanceMatrix.count) {
      if (this.walls) this.group.remove(this.walls);
      this.walls?.dispose();
      this.walls = new THREE.InstancedMesh(this.box, this.paint, Math.ceil(cells.length * 1.4) + 200);
      this.walls.castShadow = this.walls.receiveShadow = true;
      this.walls.frustumCulled = false;
      this.group.add(this.walls);
    }
    const m = new THREE.Matrix4();
    cells.forEach((c, i) => this.walls?.setMatrixAt(i, m.makeTranslation(c.x, HEIGHT / 2, c.z)));
    this.walls.count = cells.length;
    this.walls.instanceMatrix.needsUpdate = true;
  }

  dispose() {
    this.texture.dispose();
    this.walls?.dispose();
    this.box.dispose();
    this.paint.dispose();
  }
}

/** What a person adds to the map of a scanner: doors and lifts. */
export function notes(floor: Floor, colors: Palette): THREE.Group {
  const kit = new Kit<"door" | "lift" | "glass">();
  for (const s of floor.doors) {
    kit.within((s.ax + s.bx) / 2, 0, (s.az + s.bz) / 2, -Math.atan2(s.bz - s.az, s.bx - s.ax), () => {
      const l = length(s);
      for (const side of [-1, 1]) kit.box("door", [0.09, DOOR, WALL + 0.06], "#ffffff", [side * (l / 2 - 0.02), 0, 0], [0, 0, 0], 0.01);
      kit.box("door", [l + 0.05, 0.08, WALL + 0.06], "#ffffff", [0, DOOR, 0], [0, 0, 0], 0.01);
      kit.box("door", [l, 0.014, 0.09], "#ffffff", [0, 0, 0], [0, 0, 0], 0.004);
    });
  }
  for (const s of floor.lifts) {
    const w = Math.abs(s.bx - s.ax);
    const d = Math.abs(s.bz - s.az);
    kit.within((s.ax + s.bx) / 2, 0, (s.az + s.bz) / 2, 0, () => {
      for (const turn of [1, -1]) kit.box("lift", [Math.hypot(w, d) - 0.15, 0.012, 0.05], "#ffffff", [0, 0.004, 0], [0, turn * Math.atan2(d, w), 0], 0.003);
      for (const y of [0, LIFT]) {
        for (const side of [-1, 1]) {
          kit.box("lift", [w, 0.05, 0.05], "#ffffff", [0, y, (side * d) / 2], [0, 0, 0], 0.01);
          kit.box("lift", [0.05, 0.05, d], "#ffffff", [(side * w) / 2, y, 0], [0, 0, 0], 0.01);
        }
      }
      for (const x of [-1, 1]) for (const z of [-1, 1]) kit.box("lift", [0.05, LIFT, 0.05], "#ffffff", [(x * w) / 2, 0, (z * d) / 2], [0, 0, 0], 0.01);
      kit.add("glass", new THREE.BoxGeometry(w, LIFT, d), "#ffffff", [0, LIFT / 2, 0]);
    });
  }
  return kit.build({
    door: new THREE.MeshLambertMaterial({ color: colors.accent }),
    lift: new THREE.MeshLambertMaterial({ color: colors.light }),
    glass: new THREE.MeshBasicMaterial({ color: colors.light, transparent: true, opacity: 0.16, depthWrite: false, side: THREE.DoubleSide }),
  });
}
