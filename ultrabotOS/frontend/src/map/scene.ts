import * as THREE from "three";
import { OrbitControls } from "three/addons/controls/OrbitControls.js";
import { RoomEnvironment } from "three/addons/environments/RoomEnvironment.js";
import { EffectComposer } from "three/addons/postprocessing/EffectComposer.js";
import { OutputPass } from "three/addons/postprocessing/OutputPass.js";
import { RenderPass } from "three/addons/postprocessing/RenderPass.js";
import { ShaderPass } from "three/addons/postprocessing/ShaderPass.js";
import { UnrealBloomPass } from "three/addons/postprocessing/UnrealBloomPass.js";
import { building } from "./building";
import { UvLight } from "./light";
import type { FloorPlan, Point } from "./plan";
import { EYE, RobotModel, robotShape, type RobotShape } from "./robot";
import { MAX_ROBOTS, Simulation, levelOf, type Robot, type Unit } from "./simulation";

export type View = "overview" | "above" | "follow" | "robot";

export interface Reading {
  id: string;
  activity: string;
  lamp: boolean;
  speed: number;
  /** How much of its round it has done, from 0 to 1. */
  progress: number;
}

interface Options {
  onSelect: (id: string) => void;
  onRead: (all: Reading[]) => void;
  /** Width in pixels that a panel covers on the right, so that the picture can move aside. */
  covered?: () => number;
}

const OVERVIEW_FOV = 34;
const RAYS = 240;
const REACH = 7;
export class MapScene {
  /** One for each floor: robots also move on the floors that are not shown. */
  private simulations: Simulation[] = [];
  private level = 0;
  private units: Unit[] = [];
  private middle = new THREE.Vector3();
  private renderer: THREE.WebGLRenderer;
  private scene = new THREE.Scene();
  private camera = new THREE.PerspectiveCamera(34, 1, 0.08, 400);
  private composer: EffectComposer;
  private bloom: UnrealBloomPass;
  private controls: OrbitControls;
  private uv: UvLight;
  private house = new THREE.Group();
  private route = new THREE.Mesh(new THREE.BufferGeometry(), new THREE.MeshBasicMaterial({ color: "#1f7fa8", transparent: true, opacity: 0.75, depthWrite: false }));
  private shape: RobotShape;
  private models = new Map<string, RobotModel>();
  private labels = new Map<string, HTMLElement>();
  private sun: THREE.DirectionalLight;
  private marks = new Marks();
  private labelLayer = document.createElement("div");
  private watcher: ResizeObserver;
  private selected = "";
  private view: View = "overview";
  private paused = false;
  private last = 0;
  private time = 0;
  private readAt = 0;
  private handledAt = -10;
  private flight: { from: THREE.Vector3; to: THREE.Vector3; target: THREE.Vector3; end: THREE.Vector3; t: number } | null = null;
  private ratio = Math.min(devicePixelRatio, 2);
  private slow = 0;
  private frames = 0;

  constructor(
    private host: HTMLElement,
    private floors: FloorPlan[],
    private options: Options,
  ) {
    this.renderer = new THREE.WebGLRenderer({ antialias: false, powerPreference: "high-performance" });
    const r = this.renderer;
    r.toneMapping = THREE.ACESFilmicToneMapping;
    r.toneMappingExposure = 1.12;
    r.shadowMap.enabled = true;
    r.shadowMap.type = THREE.PCFShadowMap;
    r.domElement.className = "map-canvas";
    r.domElement.setAttribute("aria-hidden", "true");
    this.labelLayer.className = "map-labels";
    this.labelLayer.setAttribute("aria-hidden", "true");
    host.append(r.domElement, this.labelLayer);

    const pmrem = new THREE.PMREMGenerator(r);
    this.scene.environment = pmrem.fromScene(new RoomEnvironment(), 0.04).texture;
    this.scene.environmentIntensity = 0.32;
    pmrem.dispose();
    this.scene.background = new THREE.Color("#0a1418");
    this.scene.fog = new THREE.Fog("#0a1418", 110, 260);

    this.sun = new THREE.DirectionalLight("#dcebff", 1.5);
    this.sun.castShadow = true;
    const s = this.sun.shadow;
    s.mapSize.set(4096, 4096);
    s.bias = -0.0004;
    s.normalBias = 0.025;
    s.radius = 3;
    this.scene.add(this.sun, this.sun.target, new THREE.HemisphereLight("#b9d6e6", "#26353c", 0.75), this.route, this.marks.group);
    this.shape = robotShape();
    this.populate();
    this.uv = new UvLight(this.simulation.floor);
    this.build();

    this.composer = new EffectComposer(r, new THREE.WebGLRenderTarget(4, 4, { type: THREE.HalfFloatType, samples: 4 }));
    this.bloom = new UnrealBloomPass(new THREE.Vector2(4, 4), 0.34, 0.5, 1.0);
    this.composer.addPass(new RenderPass(this.scene, this.camera));
    this.composer.addPass(this.bloom);
    this.composer.addPass(new OutputPass());
    this.composer.addPass(new ShaderPass(FINISH));

    this.controls = new OrbitControls(this.camera, r.domElement);
    Object.assign(this.controls, { enableDamping: true, dampingFactor: 0.07, maxPolarAngle: 1.45, minDistance: 1.4, maxDistance: 400, zoomToCursor: false });
    this.controls.addEventListener("start", () => {
      this.handledAt = this.time;
      this.flight = null;
    });
    this.controls.addEventListener("end", () => (this.handledAt = this.time));
    this.listen();
    this.watcher = new ResizeObserver(() => this.resize());
    this.watcher.observe(host);
    this.resize();
    this.home();
    r.setAnimationLoop((t) => this.frame(t));
  }

  get simulation(): Simulation {
    return this.simulations[this.level] ?? (this.simulations[0] as Simulation);
  }

  /** Gives each floor its robots. A floor whose robots need one lane more, or one less, starts again. */
  private populate() {
    this.simulations = this.floors.map(({ plan }, level) => {
      const own = this.units.slice(0, MAX_ROBOTS).filter((_, i) => levelOf(i, this.floors.length) === level);
      const now = this.simulations.find((s) => s.plan === plan);
      if (!now || own.length > 1 !== now.robots.length > 1) return new Simulation(plan, own);
      now.setUnits(own);
      return now;
    });
  }

  /** Puts the chosen floor into the scene, in place of the one before. */
  private build() {
    const { floor } = this.simulation;
    this.uv.dispose();
    this.uv = new UvLight(floor);
    this.scene.remove(this.house);
    free(this.house);
    this.house = building(floor, this.renderer.capabilities.maxTextureSize, this.uv.trail.texture);
    this.scene.add(this.house);
    this.route.geometry.dispose();
    this.route.geometry = ribbon([...floor.track, ...floor.track.slice(0, 1)], 0.05, 0.008);
    this.middle.set(floor.width / 2, 0, floor.depth / 2);
    const reach = Math.hypot(floor.width, floor.depth) / 2;
    this.sun.position.set(this.middle.x - reach * 0.5, reach + 10, this.middle.z - reach * 0.45);
    this.sun.target.position.copy(this.middle);
    Object.assign(this.sun.shadow.camera, { left: -reach, right: reach, top: reach, bottom: -reach, near: 1, far: reach * 3 + 20 });
    this.sun.shadow.camera.updateProjectionMatrix();
  }

  setFloors(floors: FloorPlan[]) {
    if (floors === this.floors) return;
    this.floors = floors;
    this.populate();
    this.show();
  }

  setLevel(level: number) {
    if (level === this.level) return;
    this.level = level;
    this.show();
    if (this.view === "overview" || this.view === "above") this.home();
  }

  private show() {
    this.build();
    this.dress();
    if ((this.view === "overview" || this.view === "above") && this.time - this.handledAt > 5) this.home();
  }

  /** Far enough to see the whole floor, whatever its shape and that of the window. */
  private homePosition() {
    const { width, depth } = this.simulation.floor;
    const wide = Math.max(1, this.host.clientWidth - (this.options.covered?.() ?? 0)) / Math.max(1, this.host.clientHeight);
    const half = Math.tan(((OVERVIEW_FOV / 2) * Math.PI) / 180);
    const above = this.view === "above";
    const tall = above ? depth : depth * 0.8 + 2;
    const away = Math.max(width / wide, tall) / (2 * half) + (above ? 0 : depth * 0.3);
    return this.middle.clone().add(above ? new THREE.Vector3(0, away, 0.01) : new THREE.Vector3(0, 0.8, 0.6).normalize().multiplyScalar(away));
  }

  private home() {
    this.camera.position.copy(this.homePosition());
    this.controls.target.copy(this.middle);
  }

  private listen() {
    const el = this.renderer.domElement;
    let down = { x: 0, y: 0 };
    el.addEventListener("pointerdown", (e) => (down = { x: e.clientX, y: e.clientY }));
    el.addEventListener("pointerup", (e) => {
      if (Math.hypot(e.clientX - down.x, e.clientY - down.y) > 5) return;
      const box = el.getBoundingClientRect();
      const ray = new THREE.Raycaster();
      ray.setFromCamera(new THREE.Vector2(((e.clientX - box.left) / box.width) * 2 - 1, 1 - ((e.clientY - box.top) / box.height) * 2), this.camera);
      let best: [string, number] | undefined;
      for (const r of this.simulation.robots) {
        const d = ray.ray.distanceSqToSegment(new THREE.Vector3(r.x, 0.1, r.z), new THREE.Vector3(r.x, 1.6, r.z));
        if (d < 0.36 && (!best || d < best[1])) best = [r.id, d];
      }
      if (best) this.options.onSelect(best[0]);
    });
  }

  private resize() {
    const w = Math.max(1, this.host.clientWidth);
    const h = Math.max(1, this.host.clientHeight);
    this.camera.aspect = w / h;
    this.camera.setViewOffset(w, h, (this.options.covered?.() ?? 0) / 2, 0, w, h);
    this.renderer.setPixelRatio(this.ratio);
    this.renderer.setSize(w, h);
    this.composer.setPixelRatio(this.ratio);
    this.composer.setSize(w, h);
    if ((this.view === "overview" || this.view === "above") && this.time - this.handledAt > 5 && !this.flight) this.home();
  }

  setUnits(units: Unit[]) {
    this.units = units;
    const before = this.simulation;
    this.populate();
    if (this.simulation !== before) this.build();
    this.dress();
  }

  /** One model and one label for each robot of the simulation. */
  private dress() {
    const alive = new Set(this.simulation.robots.map((r) => r.id));
    for (const [id, m] of this.models) {
      if (alive.has(id)) continue;
      this.scene.remove(m.group);
      m.dispose();
      this.models.delete(id);
      this.labels.get(id)?.remove();
      this.labels.delete(id);
    }
    for (const r of this.simulation.robots) {
      if (!this.models.has(r.id)) {
        const m = new RobotModel(this.shape);
        this.models.set(r.id, m);
        this.scene.add(m.group);
        const label = document.createElement("div");
        label.className = "map-label";
        label.append(document.createElement("i"), document.createTextNode(r.id));
        label.addEventListener("click", () => this.options.onSelect(r.id));
        this.labelLayer.append(label);
        this.labels.set(r.id, label);
      }
      const label = this.labels.get(r.id);
      if (label) label.dataset.tone = r.unit.tone;
    }
  }

  select(id: string) {
    this.selected = id;
    for (const [k, l] of this.labels) l.classList.toggle("map-label-on", k === id);
    if (this.view === "follow") this.flyBehind();
  }

  setPaused(paused: boolean) {
    this.paused = paused;
  }

  setView(view: View) {
    const before = this.view;
    this.view = view;
    this.controls.enabled = view !== "robot";
    this.controls.enableRotate = view !== "above";
    this.controls.mouseButtons.LEFT = view === "above" ? THREE.MOUSE.PAN : THREE.MOUSE.ROTATE;
    this.controls.touches.ONE = view === "above" ? THREE.TOUCH.PAN : THREE.TOUCH.ROTATE;
    this.controls.minDistance = view === "follow" ? 1.6 : 4;
    this.controls.maxDistance = view === "follow" ? 14 : 400;
    this.labelLayer.hidden = view === "robot";
    if (view === "overview" || view === "above") {
      if (before === view) this.home();
      else this.fly(this.homePosition(), this.middle);
    } else if (view === "follow") this.flyBehind();
    this.handledAt = -10;
  }

  private current(): Robot | undefined {
    return this.simulation.robots.find((r) => r.id === this.selected) ?? this.simulation.robots[0];
  }

  private behind(r: Robot, back = 3.6, height = 2.35, side = 0.9) {
    const sin = Math.sin(r.heading);
    const cos = Math.cos(r.heading);
    return new THREE.Vector3(r.x - sin * back + cos * side, height, r.z - cos * back - sin * side);
  }

  private flyBehind() {
    const r = this.current();
    if (r) this.fly(this.behind(r), new THREE.Vector3(r.x, 0.85, r.z));
  }

  private fly(to: THREE.Vector3, end: THREE.Vector3) {
    this.flight = { from: this.camera.position.clone(), to, target: this.controls.target.clone(), end: end.clone(), t: 0 };
  }

  private moveCamera(dt: number) {
    const r = this.current();
    let fov = OVERVIEW_FOV;
    if (this.view === "overview" || this.view === "above") {
      if (this.flight) this.advanceFlight(dt, null);
      this.controls.update(dt);
    } else if (r && this.view === "follow") {
      fov = 46;
      const at = new THREE.Vector3(r.x, 0.85, r.z);
      if (this.flight) this.advanceFlight(dt, r);
      else {
        this.camera.position.add(at.clone().sub(this.controls.target));
        if (this.time - this.handledAt > 4) {
          // Swings back behind the robot, on a circle around it.
          const want = this.behind(r).sub(at);
          const now = this.camera.position.clone().sub(at);
          const a = new THREE.Spherical().setFromVector3(now);
          const b = new THREE.Spherical().setFromVector3(want);
          const k = 1 - Math.exp(-dt * 1.1);
          a.theta += Math.atan2(Math.sin(b.theta - a.theta), Math.cos(b.theta - a.theta)) * k;
          a.phi += (b.phi - a.phi) * k;
          a.radius += (b.radius - a.radius) * k;
          this.camera.position.setFromSpherical(a).add(at);
        }
      }
      this.controls.target.copy(at);
      this.controls.update(dt);
    } else if (r && this.view === "robot") {
      fov = 74;
      const sin = Math.sin(r.heading);
      const cos = Math.cos(r.heading);
      this.camera.position.set(r.x + sin * 0.18, EYE, r.z + cos * 0.18);
      this.camera.lookAt(r.x + sin * 4, EYE - 1.05, r.z + cos * 4);
    }
    if (Math.abs(this.camera.fov - fov) > 0.01) {
      this.camera.fov = this.view === "robot" ? fov : this.camera.fov + (fov - this.camera.fov) * (1 - Math.exp(-dt * 4));
      this.camera.updateProjectionMatrix();
    }
  }

  private advanceFlight(dt: number, r: Robot | null) {
    const f = this.flight;
    if (!f) return;
    f.t = Math.min(1, f.t + dt / 1.8);
    if (r) {
      f.to.copy(this.behind(r));
      f.end.set(r.x, 0.85, r.z);
    }
    const e = f.t < 0.5 ? 4 * f.t ** 3 : 1 - (-2 * f.t + 2) ** 3 / 2;
    this.camera.position.lerpVectors(f.from, f.to, e);
    this.controls.target.lerpVectors(f.target, f.end, e);
    if (f.t === 1) this.flight = null;
  }

  private frame(now: number) {
    const real = Math.min(0.25, (now - this.last) / 1000 || 0.016);
    this.last = now;
    this.tune(real);
    this.draw(real);
  }

  /** Lowers the resolution on slow computers until the movement is smooth, then drops the glow. */
  private tune(real: number) {
    // The first frames also prepare the shaders, and say little about the rest.
    if (this.frames++ < 5) return;
    // Without a graphics card a frame can take a second: do not wait for many of those.
    this.slow = real > 0.028 ? this.slow + (real > 0.15 ? 13 : 1) : Math.max(0, this.slow - 1);
    if (this.slow <= 24) return;
    this.slow = 0;
    if (real <= 0.15 && this.ratio > 0.75) {
      this.ratio = Math.max(0.75, this.ratio * 0.8);
      this.resize();
    } else if (this.bloom.enabled) {
      this.bloom.enabled = false;
      if (real > 0.15) this.ratio = 0.5;
      this.resize();
      this.sun.shadow.mapSize.set(2048, 2048);
      this.sun.shadow.map?.dispose();
      this.sun.shadow.map = null;
    }
  }

  draw(real: number) {
    const dt = this.paused ? 0 : real;
    this.time += real;
    for (const s of this.simulations) s.advance(dt);
    const { robots } = this.simulation;
    for (const r of robots) this.models.get(r.id)?.update(r, this.time, dt);
    this.moveCamera(real);
    const own = this.view === "robot" ? this.current()?.id : undefined;
    for (const [id, m] of this.models) m.group.visible = id !== own;
    const marked = robots.find((r) => r.id === this.selected);
    this.marks.update(marked, this.simulation, this.time, this.view !== "robot");

    this.uv.render(this.renderer, robots, dt);
    this.composer.render(real);
    this.placeLabels(robots);
    if (this.time - this.readAt > 0.2) {
      this.readAt = this.time;
      this.options.onRead(
        this.simulations.flatMap((s) => s.robots.map((r) => ({ id: r.id, activity: s.activity(r), lamp: r.unit.running, speed: r.speed, progress: s.progress(r) }))),
      );
    }
  }

  private placeLabels(robots: Robot[]) {
    if (this.labelLayer.hidden) return;
    const w = this.host.clientWidth;
    const h = this.host.clientHeight;
    const crowded = this.view !== "follow" && w < 600;
    for (const r of robots) {
      const label = this.labels.get(r.id);
      if (!label) continue;
      const p = new THREE.Vector3(r.x, 1.78, r.z).project(this.camera);
      const away = this.camera.position.distanceTo(new THREE.Vector3(r.x, 1, r.z));
      const shown = p.z < 1 && Math.abs(p.x) < 1.05 && Math.abs(p.y) < 1.1 && !(this.view === "follow" && (r.id === this.selected || away > 16)) && !(crowded && r.id !== this.selected);
      label.style.visibility = shown ? "visible" : "hidden";
      if (shown) label.style.transform = `translate(${(((p.x + 1) / 2) * w).toFixed(1)}px, ${(((1 - p.y) / 2) * h).toFixed(1)}px) translate(-50%, -100%)`;
    }
  }

  dispose() {
    this.renderer.setAnimationLoop(null);
    this.watcher.disconnect();
    this.controls.dispose();
    this.uv.dispose();
    this.models.forEach((m) => m.dispose());
    free(this.scene);
    this.scene.environment?.dispose();
    this.composer.dispose();
    this.renderer.dispose();
    this.renderer.domElement.remove();
    this.labelLayer.remove();
  }
}

function free(group: THREE.Object3D) {
  group.traverse((o) => {
    if (!(o instanceof THREE.Mesh)) return;
    (o.geometry as THREE.BufferGeometry).dispose();
    for (const m of [o.material].flat() as THREE.Material[]) {
      for (const v of Object.values(m)) if (v instanceof THREE.Texture) v.dispose();
      m.dispose();
    }
  });
}

/** A flat strip along a line. `along` holds the metres from its start, and the side: 1 or -1. */
function ribbon(line: Point[], half: number, y: number): THREE.BufferGeometry {
  const position: number[] = [];
  const along: number[] = [];
  const index: number[] = [];
  let run = 0;
  line.forEach((p, i) => {
    const a = line[i - 1] ?? p;
    const b = line[i + 1] ?? p;
    const d = Math.hypot(b.x - a.x, b.z - a.z) || 1;
    const nx = (-(b.z - a.z) / d) * half;
    const nz = ((b.x - a.x) / d) * half;
    run += Math.hypot(p.x - a.x, p.z - a.z);
    position.push(p.x + nx, y, p.z + nz, p.x - nx, y, p.z - nz);
    along.push(run, 1, run, -1);
    // Wound so that the strip faces up.
    if (i > 0) index.push(i * 2 - 2, i * 2, i * 2 - 1, i * 2 - 1, i * 2, i * 2 + 1);
  });
  const g = new THREE.BufferGeometry();
  g.setAttribute("position", new THREE.Float32BufferAttribute(position, 3));
  g.setAttribute("along", new THREE.Float32BufferAttribute(along, 2));
  g.setIndex(index);
  return g;
}

/** What belongs to the chosen robot: a ring, the way ahead of it, and its laser scan. */
class Marks {
  readonly group = new THREE.Group();
  private ring: THREE.Mesh;
  private way: THREE.Mesh<THREE.BufferGeometry, THREE.ShaderMaterial>;
  private scan: THREE.Mesh<THREE.BufferGeometry, THREE.ShaderMaterial>;
  private hits: THREE.Points;

  constructor() {
    const glow = (o: THREE.ShaderMaterialParameters) => new THREE.ShaderMaterial({ transparent: true, depthWrite: false, blending: THREE.AdditiveBlending, side: THREE.DoubleSide, ...o });
    this.ring = new THREE.Mesh(new THREE.RingGeometry(0.62, 0.68, 64).rotateX(-Math.PI / 2), new THREE.MeshBasicMaterial({ color: new THREE.Color("#7fe3ff").multiplyScalar(1.6), transparent: true, opacity: 0.9, depthWrite: false }));
    this.ring.position.y = 0.014;
    this.way = new THREE.Mesh(
      new THREE.BufferGeometry(),
      glow({
        uniforms: { time: { value: 0 } },
        vertexShader: "attribute vec2 along; varying vec2 v; void main() { v = along; gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0); }",
        fragmentShader: `varying vec2 v; uniform float time;
          void main() { float edge = 1.0 - smoothstep(0.5, 1.0, abs(v.y)); float run = smoothstep(0.0, 1.0, fract(v.x * 0.9 - time * 0.8));
            float far = smoothstep(0.3, 1.2, v.x) * exp(-v.x * 0.045); gl_FragColor = vec4(vec3(0.25, 0.85, 1.0) * (0.35 + run * 0.9), edge * far); }`,
      }),
    );
    const g = new THREE.BufferGeometry();
    g.setAttribute("position", new THREE.BufferAttribute(new Float32Array((RAYS + 1) * 3), 3).setUsage(THREE.DynamicDrawUsage));
    g.setIndex(Array.from({ length: RAYS }, (_, k) => [0, k + 1, ((k + 1) % RAYS) + 1]).flat());
    this.scan = new THREE.Mesh(
      g,
      glow({
        uniforms: { time: { value: 0 } },
        vertexShader: "varying vec2 p; void main() { p = position.xz; gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0); }",
        fragmentShader: `varying vec2 p; uniform float time;
          void main() { float d = length(p); float sweep = fract((atan(p.x, p.y) / 6.2831853) - time * 0.55); 
            gl_FragColor = vec4(0.35, 1.0, 0.82, (0.018 + 0.13 * pow(sweep, 7.0)) * (1.0 - d / ${REACH.toFixed(1)})); }`,
      }),
    );
    this.scan.position.y = 0.335;
    const dots = new THREE.BufferGeometry();
    dots.setAttribute("position", new THREE.BufferAttribute(new Float32Array(RAYS * 3), 3).setUsage(THREE.DynamicDrawUsage));
    this.hits = new THREE.Points(dots, new THREE.PointsMaterial({ color: new THREE.Color("#5dffcf").multiplyScalar(1.5), size: 0.03, transparent: true, opacity: 0.9, depthWrite: false }));
    this.hits.position.y = 0.335;
    this.group.add(this.ring, this.way, this.scan, this.hits);
    this.group.traverse((o) => (o.frustumCulled = false));
  }

  update(r: Robot | undefined, simulation: Simulation, time: number, whole: boolean) {
    for (const o of this.group.children) o.visible = r !== undefined && (whole || o === this.way);
    if (!r) return;
    this.ring.position.x = r.x;
    this.ring.position.z = r.z;
    this.ring.scale.setScalar(1 + Math.sin(time * 3) * 0.02);
    for (const m of [this.way.material, this.scan.material]) if (m.uniforms.time) m.uniforms.time.value = time;

    this.way.geometry.dispose();
    this.way.geometry = ribbon(simulation.ahead(r, 60), 0.075, 0.012);

    const found = simulation.scan(r, RAYS, REACH);
    const fan = this.scan.geometry.getAttribute("position") as THREE.BufferAttribute;
    const dots = this.hits.geometry.getAttribute("position") as THREE.BufferAttribute;
    this.scan.position.x = this.hits.position.x = r.x;
    this.scan.position.z = this.hits.position.z = r.z;
    found.forEach((d, i) => {
      const a = (i / RAYS) * Math.PI * 2;
      const x = Math.sin(a) * d;
      const z = Math.cos(a) * d;
      fan.setXYZ(i + 1, x, 0, z);
      // Rays that met nothing leave no dot: it is out of sight.
      dots.setXYZ(i, x, d < REACH ? 0 : -1e5, z);
    });
    fan.needsUpdate = dots.needsUpdate = true;
  }
}

/** Darker corners and a little film grain. */
const FINISH = {
  uniforms: { tDiffuse: { value: null } },
  vertexShader: "varying vec2 vUv; void main() { vUv = uv; gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0); }",
  fragmentShader: `uniform sampler2D tDiffuse; varying vec2 vUv;
    float grain(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
    void main() { vec4 c = texture2D(tDiffuse, vUv); float d = distance(vUv, vec2(0.5));
      c.rgb *= 1.0 - smoothstep(0.42, 0.95, d) * 0.5; c.rgb += (grain(gl_FragCoord.xy) - 0.5) * 0.012; gl_FragColor = c; }`,
};
