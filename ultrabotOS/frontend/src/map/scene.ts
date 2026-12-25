import * as THREE from "three";
import { OrbitControls } from "three/addons/controls/OrbitControls.js";
import { RoomEnvironment } from "three/addons/environments/RoomEnvironment.js";
import { EffectComposer } from "three/addons/postprocessing/EffectComposer.js";
import { OutputPass } from "three/addons/postprocessing/OutputPass.js";
import { RenderPass } from "three/addons/postprocessing/RenderPass.js";
import { ShaderPass } from "three/addons/postprocessing/ShaderPass.js";
import { UnrealBloomPass } from "three/addons/postprocessing/UnrealBloomPass.js";
import { building, type Building } from "./building";
import { DEPTH, ROOMS, WALLS, WIDTH, roomBox } from "./layout";
import { UvLight } from "./light";
import { PersonModel } from "./people";
import { EYE, RobotModel, robotShape, type RobotShape } from "./robot";
import { Simulation, type Lamp, type Robot, type Unit } from "./simulation";

export type View = "overview" | "follow" | "robot" | "tour";

export interface Reading {
  id: string;
  activity: string;
  lamp: Lamp;
  speed: number;
  /** Share of the room it is in that the light has reached, or null outside its target. */
  covered: number | null;
}

interface Options {
  onSelect: (id: string) => void;
  onRead: (all: Reading[]) => void;
  /** Width in pixels that a panel covers on the right, so that the picture can move aside. */
  covered?: () => number;
}

const RAYS = 240;
const REACH = 7;
const MIDDLE = new THREE.Vector3(WIDTH / 2, 0, DEPTH / 2 + 0.4);
const SHOT_SECONDS = 9;
const LAYER_MAIN_ONLY = 1;

export class MapScene {
  readonly simulation = new Simulation();
  private renderer: THREE.WebGLRenderer;
  private scene = new THREE.Scene();
  private camera = new THREE.PerspectiveCamera(34, 1, 0.08, 400);
  private mirrorCamera = new THREE.PerspectiveCamera();
  private mirrorTarget = new THREE.WebGLRenderTarget(512, 512, { type: THREE.HalfFloatType, generateMipmaps: true, minFilter: THREE.LinearMipmapLinearFilter });
  private composer: EffectComposer;
  private bloom: UnrealBloomPass;
  private controls: OrbitControls;
  private uv = new UvLight();
  private house: Building;
  private shape: RobotShape;
  private models = new Map<string, RobotModel>();
  private labels = new Map<string, HTMLElement>();
  private people: PersonModel[];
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
  private shot = -1;
  private shotStart = 0;
  private flight: { from: THREE.Vector3; to: THREE.Vector3; target: THREE.Vector3; end: THREE.Vector3; t: number } | null = null;
  private ratio = Math.min(devicePixelRatio, 2);
  private slow = 0;
  private frames = 0;

  constructor(
    private host: HTMLElement,
    private plan: HTMLCanvasElement,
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
    this.scene.environmentIntensity = 0.2;
    pmrem.dispose();
    this.scene.background = new THREE.Color("#0a1418");
    this.scene.fog = new THREE.Fog("#0a1418", 110, 260);

    this.sun = new THREE.DirectionalLight("#bcd7ff", 0.7);
    this.sun.position.set(WIDTH / 2 - 15, 30, DEPTH / 2 - 13);
    this.sun.target.position.copy(MIDDLE);
    this.sun.castShadow = true;
    const s = this.sun.shadow;
    s.mapSize.set(4096, 4096);
    Object.assign(s.camera, { left: -27, right: 27, top: 20, bottom: -20, near: 5, far: 65 });
    s.bias = -0.0004;
    s.normalBias = 0.025;
    s.radius = 3;
    this.scene.add(this.sun, this.sun.target, new THREE.HemisphereLight("#9fc6dc", "#1c2a30", 0.24));

    this.house = building(r.capabilities.maxTextureSize, this.uv.trail.texture);
    this.house.mirror.texture.value = this.mirrorTarget.texture;
    this.scene.add(this.house.group, this.marks.group);
    this.shape = robotShape();
    this.people = this.simulation.people.map((_, i) => new PersonModel(i));
    this.scene.add(...this.people.map((p) => p.group));
    // Labels, lines and glass exist for the viewer only, not for the floor's reflection.
    this.camera.layers.enable(LAYER_MAIN_ONLY);

    this.composer = new EffectComposer(r, new THREE.WebGLRenderTarget(4, 4, { type: THREE.HalfFloatType, samples: 4 }));
    this.bloom = new UnrealBloomPass(new THREE.Vector2(4, 4), 0.34, 0.5, 1.0);
    this.composer.addPass(new RenderPass(this.scene, this.camera));
    this.composer.addPass(this.bloom);
    this.composer.addPass(new OutputPass());
    this.composer.addPass(new ShaderPass(FINISH));

    this.controls = new OrbitControls(this.camera, r.domElement);
    Object.assign(this.controls, { enableDamping: true, dampingFactor: 0.07, maxPolarAngle: 1.45, minDistance: 1.4, maxDistance: 160, zoomToCursor: false });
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

  /** Far enough to see the whole floor, whatever the shape of the window. */
  private homePosition() {
    const free = this.host.clientWidth - (this.options.covered?.() ?? 0);
    const narrow = Math.max(1, 1.8 / (free / Math.max(1, this.host.clientHeight)));
    return new THREE.Vector3(WIDTH / 2 + 5, 37 * narrow, DEPTH / 2 + 37 * narrow);
  }

  private home() {
    this.camera.position.copy(this.homePosition());
    this.controls.target.copy(MIDDLE);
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
    this.mirrorTarget.setSize(Math.round((w * this.ratio) / 2), Math.round((h * this.ratio) / 2));
    if (this.view === "overview" && this.time - this.handledAt > 5 && !this.flight) this.home();
  }

  setUnits(units: Unit[]) {
    this.simulation.setUnits(units);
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
    this.shot = -1;
    this.controls.enabled = view === "overview" || view === "follow";
    this.controls.minDistance = view === "follow" ? 1.6 : 4;
    this.controls.maxDistance = view === "follow" ? 14 : 160;
    this.labelLayer.hidden = view === "robot" || view === "tour";
    if (view === "overview") {
      const to = this.homePosition();
      if (before === "overview") this.home();
      else this.fly(to, MIDDLE);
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
    let fov = 34;
    if (this.view === "overview") {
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
    } else if (this.view === "tour") fov = this.film();
    if (Math.abs(this.camera.fov - fov) > 0.01) {
      this.camera.fov = this.view === "robot" || this.view === "tour" ? fov : this.camera.fov + (fov - this.camera.fov) * (1 - Math.exp(-dt * 4));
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

  /** A film without an end: each shot takes a robot that is moving, with a camera of its own. */
  private film(): number {
    const index = Math.floor((this.time - this.shotStart) / SHOT_SECONDS);
    if (this.shot < 0 || index > 0) {
      this.shotStart = this.time;
      this.shot = (this.shot + 1) % 5;
      const moving = this.simulation.robots.filter((r) => r.glow > 0.5 && r.speed > 0.2);
      const pick = moving[Math.floor(this.time) % Math.max(1, moving.length)];
      if (pick && this.shot !== 0) this.selected = pick.id;
    }
    const r = this.current();
    const t = (this.time - this.shotStart) / SHOT_SECONDS;
    if (!r) return 34;
    const at = new THREE.Vector3(r.x, 0.8, r.z);
    if (this.shot === 0) {
      const a = 0.35 + t * 0.35;
      this.camera.position.set(WIDTH / 2 + Math.sin(a) * 27, 17 - t * 3, DEPTH / 2 + Math.cos(a) * 25);
      this.camera.lookAt(WIDTH / 2, 0, DEPTH / 2);
      return 36;
    }
    if (this.shot === 1) {
      this.camera.position.copy(this.behind(r, -2.6 - t * 0.6, 1.0, 1.25));
      this.camera.lookAt(at);
      return 48;
    }
    if (this.shot === 2) {
      const a = 0.4 + t * 1.1;
      this.camera.position.set(r.x + Math.sin(a) * 6.5, 5.6 - t * 1.4, r.z + Math.cos(a) * 6.5);
      this.camera.lookAt(at);
      return 40;
    }
    if (this.shot === 3) {
      this.camera.position.set(r.x + 0.01, 15 - t * 4, r.z + 4);
      this.camera.lookAt(r.x, 0, r.z);
      return 40;
    }
    this.camera.position.copy(this.behind(r, 2.7 + t, 1.55 + t * 0.9, -0.95));
    this.camera.lookAt(at.setY(0.95));
    return 50;
  }

  private frame(now: number) {
    const real = Math.min(0.25, (now - this.last) / 1000 || 0.016);
    this.last = now;
    this.tune(real);
    this.draw(real);
  }

  /** Lowers the resolution on slow computers until the movement is smooth, then drops the reflections and the glow. */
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
    } else if (this.house.mirror.strength.value > 0) {
      this.house.mirror.strength.value = 0;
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
    this.simulation.advance(dt);
    const { robots, people } = this.simulation;
    for (const r of robots) this.models.get(r.id)?.update(r, this.time, dt);
    people.forEach((p, i) => this.people[i]?.update(p));
    this.moveCamera(real);
    const own = this.view === "robot" ? this.current()?.id : undefined;
    for (const [id, m] of this.models) m.group.visible = id !== own;
    const marked = this.view === "tour" ? undefined : robots.find((r) => r.id === this.selected);
    this.marks.update(marked, this.simulation, this.time, this.view !== "robot");

    this.uv.render(this.renderer, robots, dt);
    if (this.house.mirror.strength.value > 0) this.reflect();
    this.composer.render(real);
    this.placeLabels(robots);
    if (this.time - this.readAt > 0.2) {
      this.readAt = this.time;
      this.drawPlan(robots);
      this.options.onRead(
        robots.map((r) => ({ id: r.id, activity: this.simulation.activity(r), lamp: r.lamp, speed: r.speed, covered: r.dock < 0 && r.next >= r.inside ? this.simulation.coverage(r.target) : null })),
      );
    }
  }

  /** The scene seen from below the floor, for its reflection. */
  private reflect() {
    const c = this.camera;
    const m = this.mirrorCamera;
    c.updateMatrixWorld();
    const look = new THREE.Vector3(0, 0, -1).transformDirection(c.matrixWorld);
    const up = new THREE.Vector3(0, 1, 0).transformDirection(c.matrixWorld);
    m.position.set(c.position.x, -c.position.y, c.position.z);
    m.up.set(up.x, -up.y, up.z);
    m.lookAt(m.position.x + look.x, m.position.y - look.y, m.position.z + look.z);
    m.updateMatrixWorld();
    m.projectionMatrix.copy(c.projectionMatrix);
    m.projectionMatrixInverse.copy(c.projectionMatrixInverse);
    this.house.mirror.matrix.value
      .set(0.5, 0, 0, 0.5, 0, 0.5, 0, 0.5, 0, 0, 0.5, 0.5, 0, 0, 0, 1)
      .multiply(m.projectionMatrix)
      .multiply(m.matrixWorldInverse);
    const hide = [...this.house.hidden, this.marks.group];
    hide.forEach((o) => (o.visible = false));
    this.renderer.setRenderTarget(this.mirrorTarget);
    this.renderer.clear();
    this.renderer.render(this.scene, m);
    this.renderer.setRenderTarget(null);
    hide.forEach((o) => (o.visible = true));
    // The shadows were just drawn; the main picture can use them again.
    this.renderer.shadowMap.autoUpdate = false;
    queueMicrotask(() => (this.renderer.shadowMap.autoUpdate = true));
  }

  private placeLabels(robots: Robot[]) {
    if (this.labelLayer.hidden) return;
    const w = this.host.clientWidth;
    const h = this.host.clientHeight;
    const crowded = this.view === "overview" && w < 600;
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

  /** The small plan in the corner. */
  private drawPlan(robots: Robot[]) {
    const c = this.plan;
    const g = c.getContext("2d");
    if (!g || c.clientWidth === 0) return;
    const w = Math.round(c.clientWidth * Math.min(devicePixelRatio, 2));
    const h = Math.round((w * DEPTH) / WIDTH);
    if (c.width !== w || c.height !== h) Object.assign(c, { width: w, height: h });
    const k = w / WIDTH;
    g.setTransform(k, 0, 0, k, 0, 0);
    g.clearRect(0, 0, WIDTH, DEPTH);
    for (const r of ROOMS) {
      const b = roomBox(r);
      const done = this.simulation.coverage(r);
      g.fillStyle = `rgba(64,170,240,${(0.07 + done * 0.42).toFixed(3)})`;
      g.fillRect(b.x0, b.z0, b.x1 - b.x0, b.z1 - b.z0);
    }
    g.strokeStyle = "rgba(214,232,236,.75)";
    g.lineWidth = 0.22;
    g.beginPath();
    for (const s of WALLS) {
      g.moveTo(s.ax, s.az);
      g.lineTo(s.bx, s.bz);
    }
    g.stroke();
    const mine = this.current();
    if (mine && mine.id === this.selected) {
      g.strokeStyle = "rgba(120,215,255,.95)";
      g.lineWidth = 0.28;
      g.beginPath();
      g.moveTo(mine.x, mine.z);
      for (const p of mine.path.slice(mine.next)) g.lineTo(p.x, p.z);
      g.stroke();
    }
    const colors = { good: "#72d48c", warn: "#f0b64e", bad: "#ff938a", off: "#8b9a9d" };
    for (const r of robots) {
      const on = r === mine;
      g.fillStyle = colors[r.unit.tone];
      g.beginPath();
      g.moveTo(r.x + Math.sin(r.heading) * (on ? 1.5 : 1), r.z + Math.cos(r.heading) * (on ? 1.5 : 1));
      g.arc(r.x, r.z, on ? 0.85 : 0.55, Math.PI / 2 - r.heading + 0.7, Math.PI / 2 - r.heading - 0.7 + Math.PI * 2);
      g.fill();
    }
  }

  dispose() {
    this.renderer.setAnimationLoop(null);
    this.watcher.disconnect();
    this.controls.dispose();
    this.uv.dispose();
    this.models.forEach((m) => m.dispose());
    this.scene.traverse((o) => {
      if (!(o instanceof THREE.Mesh)) return;
      (o.geometry as THREE.BufferGeometry).dispose();
      for (const m of [o.material].flat() as THREE.Material[]) {
        for (const v of Object.values(m)) if (v instanceof THREE.Texture) v.dispose();
        m.dispose();
      }
    });
    this.scene.environment?.dispose();
    this.mirrorTarget.dispose();
    this.composer.dispose();
    this.renderer.dispose();
    this.renderer.domElement.remove();
    this.labelLayer.remove();
  }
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

    const line = [{ x: r.x, z: r.z }, ...r.path.slice(r.next)];
    const position: number[] = [];
    const along: number[] = [];
    const index: number[] = [];
    let run = 0;
    line.forEach((p, i) => {
      const a = line[i - 1] ?? p;
      const b = line[i + 1] ?? p;
      const d = Math.hypot(b.x - a.x, b.z - a.z) || 1;
      const nx = (-(b.z - a.z) / d) * 0.065;
      const nz = ((b.x - a.x) / d) * 0.065;
      run += Math.hypot(p.x - a.x, p.z - a.z);
      position.push(p.x + nx, 0.012, p.z + nz, p.x - nx, 0.012, p.z - nz);
      along.push(run, 1, run, -1);
      if (i > 0) index.push(i * 2 - 2, i * 2 - 1, i * 2, i * 2 - 1, i * 2 + 1, i * 2);
    });
    const g = new THREE.BufferGeometry();
    g.setAttribute("position", new THREE.Float32BufferAttribute(position, 3));
    g.setAttribute("along", new THREE.Float32BufferAttribute(along, 2));
    g.setIndex(index);
    this.way.geometry.dispose();
    this.way.geometry = g;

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
      // Rays that met nothing leave no dot.
      dots.setXYZ(i, x, d < REACH ? 0 : -50, z);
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
