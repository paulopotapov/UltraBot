import * as THREE from "three";
import { OrbitControls } from "three/addons/controls/OrbitControls.js";
import { RoomEnvironment } from "three/addons/environments/RoomEnvironment.js";
import { Ground, notes, paletteOf, type Palette } from "./building";
import { Occupancy, REACH } from "./occupancy";
import type { FloorPlan, Point } from "./plan";
import { EYE, RobotModel, robotShape, type RobotShape } from "./robot";
import { Kit } from "./kit";
import { Simulation, peopleOn, roomOn, spread, type Encounter, type Goal, type Robot, type Unit } from "./simulation";

export type View = "overview" | "above" | "follow" | "robot";

/** What can be shown on top of the map, or left out. */
export type Layer = "laser" | "odometry" | "route" | "light" | "people";

export interface Reading {
  id: string;
  activity: string;
  lamp: boolean;
  speed: number;
  /** How much of its round it has done, from 0 to 1. */
  progress: number;
  /** Metres from the corner of the map, to the right and up, and degrees from the direction of x. */
  x: number;
  y: number;
  heading: number;
  /** Metres between the odometry and the true place, over the last 30 m. */
  drift: number;
  /** The share of laser points that are where the map has something, from 0 to 1. Only for the chosen robot. */
  match: number | null;
}

/** A meeting of a robot and a person, on one of the floors. */
export interface Met extends Encounter {
  floor: string;
}

interface Options {
  onSelect: (id: string) => void;
  onRead: (all: Reading[], goal: Goal | null, met: Met[]) => void;
  /** Width in pixels that a panel covers on the right, so that the picture can move aside. */
  covered?: () => number;
}

const OVERVIEW_FOV = 34;
const RAYS = 240;
/** Seconds between two turns of the scanners that keep the grid up to date. */
const SWEEP = 0.1;

export class MapScene {
  /** One for each floor: robots also move on the floors that are not shown. */
  private simulations: Simulation[] = [];
  private level = 0;
  private units: Unit[] = [];
  private middle = new THREE.Vector3();
  private renderer: THREE.WebGLRenderer;
  private scene = new THREE.Scene();
  private camera = new THREE.PerspectiveCamera(34, 1, 0.08, 400);
  private controls: OrbitControls;
  private colors: Palette;
  /** One grid for each plan. */
  private grids = new Map<FloorPlan["plan"], Occupancy>();
  private ground: Ground | undefined;
  private house = new THREE.Group();
  private route = new THREE.Mesh(new THREE.BufferGeometry(), new THREE.MeshBasicMaterial({ transparent: true, opacity: 0.55, depthWrite: false }));
  private layers: Record<Layer, boolean> = { laser: true, odometry: true, route: true, light: true, people: false };
  private aimed = "";
  private goal: Goal | null = null;
  private goalAt = -1;
  private walkers: THREE.Group[] = [];
  private pin = document.createElement("div");
  private sweptAt = 0;
  private fadedAt = 0;
  private shape: RobotShape;
  private models = new Map<string, RobotModel>();
  private labels = new Map<string, HTMLElement>();
  private sun: THREE.DirectionalLight;
  private marks: Marks;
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
    this.renderer = new THREE.WebGLRenderer({ antialias: true, powerPreference: "high-performance" });
    const r = this.renderer;
    r.shadowMap.enabled = true;
    r.shadowMap.type = THREE.PCFShadowMap;
    r.domElement.className = "map-canvas";
    r.domElement.setAttribute("aria-hidden", "true");
    this.labelLayer.className = "map-labels";
    this.labelLayer.setAttribute("aria-hidden", "true");
    this.pin.className = "map-pin";
    this.labelLayer.append(this.pin);
    host.append(r.domElement, this.labelLayer);

    const pmrem = new THREE.PMREMGenerator(r);
    this.scene.environment = pmrem.fromScene(new RoomEnvironment(), 0.04).texture;
    this.scene.environmentIntensity = 0.5;
    pmrem.dispose();
    this.colors = paletteOf(host);
    this.marks = new Marks(this.colors);

    this.sun = new THREE.DirectionalLight("#ffffff", 1.7);
    this.sun.castShadow = true;
    const s = this.sun.shadow;
    s.mapSize.set(4096, 4096);
    s.bias = -0.0004;
    s.normalBias = 0.025;
    s.radius = 3;
    this.scene.add(this.sun, this.sun.target, new THREE.HemisphereLight("#ffffff", "#8fa3a0", 1.5), this.route, this.marks.group);
    this.shape = robotShape();
    this.populate();
    this.tint();
    this.build();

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
    const levels = spread(this.units.length, this.floors.map((f) => roomOn(f.plan)));
    this.simulations = this.floors.map(({ plan }, level) => {
      const own = this.units.filter((_, i) => levels[i] === level);
      const now = this.simulations.find((s) => s.plan === plan);
      if (!now || own.length > 1 !== now.robots.length > 1) return new Simulation(plan, own);
      now.setUnits(own);
      return now;
    });
    this.fill();
  }

  /** People walk on every floor, or on none. */
  private fill() {
    for (const s of this.simulations) s.setPeople(this.layers.people ? peopleOn(s.plan) : 0);
  }

  private get grid(): Occupancy {
    const { plan, floor } = this.simulation;
    let grid = this.grids.get(plan);
    if (!grid) {
      grid = new Occupancy(floor);
      grid.survey();
      this.grids.set(plan, grid);
    }
    return grid;
  }

  private tint() {
    this.scene.background = this.colors.unknown;
    this.scene.fog = new THREE.Fog(this.colors.unknown, 60, 130);
    this.route.material.color.copy(this.colors.accent);
  }

  /** Reads the colours of the page again, after a change of theme. */
  recolor() {
    this.colors = paletteOf(this.host);
    this.scene.remove(this.marks.group);
    free(this.marks.group);
    this.marks = new Marks(this.colors);
    this.scene.add(this.marks.group);
    this.tint();
    this.walkers.splice(0).forEach((w) => {
      this.scene.remove(w);
      free(w);
    });
    this.build();
  }

  setLayers(layers: Record<Layer, boolean>) {
    this.layers = layers;
    this.route.visible = layers.route;
    this.fill();
  }

  /** Shows the fastest way of the chosen robot to a place of this floor. */
  aim(place: string) {
    this.aimed = place;
    this.goalAt = -1;
  }

  /** Sends the chosen robot of this simulation to the place, or back to its round. Nothing leaves the browser. */
  send(go: boolean) {
    const r = this.current();
    if (r && go) this.simulation.send(r.id, this.aimed);
    else if (r) this.simulation.release(r.id);
    this.goalAt = -1;
  }

  /** Forgets the grid of this floor. The robots find it again with their scanners. */
  mapAgain() {
    this.grid.clear();
  }

  /** Puts the chosen floor into the scene, in place of the one before. */
  private build() {
    const { floor } = this.simulation;
    this.scene.remove(this.house);
    free(this.house);
    this.ground?.dispose();
    this.ground = new Ground(this.grid, this.colors);
    this.house = new THREE.Group().add(this.ground.group, notes(floor, this.colors));
    this.scene.add(this.house);
    this.route.geometry.dispose();
    this.route.geometry = ribbon([...floor.track, ...floor.track.slice(0, 1)], 0.03, 0.008);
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
    this.grids.clear();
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
    const tall = above ? depth : depth * 0.8;
    const away = Math.max((width * 0.93) / wide, tall) / (2 * half) + (above ? 0 : depth * 0.26);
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
    this.goalAt = -1;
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

  private behind(r: Robot, back = 2.7, height = 2.15, side = 2.1) {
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

  /** Lowers the resolution on slow computers until the movement is smooth, then drops the shadows. */
  private tune(real: number) {
    // The first frames also prepare the shaders, and say little about the rest.
    if (this.frames++ < 5) return;
    // Without a graphics card a frame can take a second: do not wait for many of those.
    this.slow = real > 0.028 ? this.slow + (real > 0.15 ? 13 : 1) : Math.max(0, this.slow - 1);
    if (this.slow <= 24) return;
    this.slow = 0;
    if (this.ratio > 1) {
      this.ratio = Math.max(1, this.ratio * 0.8);
      this.resize();
    } else this.sun.castShadow = false;
  }

  draw(real: number) {
    const dt = this.paused ? 0 : real;
    this.time += real;
    for (const s of this.simulations) s.advance(dt);
    const { robots } = this.simulation;
    for (const r of robots) this.models.get(r.id)?.update(r, this.time, dt);
    this.moveCamera(real);
    const own = this.view === "robot" ? this.current()?.id : undefined;
    for (const [id, m] of this.models) {
      // A robot that passes right in front of the camera would hide the one that it follows.
      const close = this.view === "follow" && id !== this.current()?.id && m.group.position.distanceTo(this.camera.position) < 3.2;
      m.group.visible = id !== own && !close;
    }
    const marked = robots.find((r) => r.id === this.selected);
    if (this.time - this.sweptAt > SWEEP) {
      this.sweptAt = this.time;
      const { grid } = this;
      for (const r of robots) if (r.unit.running) grid.sweep(r, 200, this.layers.light && r.speed > 0 ? r.glow : 0);
      if (this.time - this.fadedAt > (this.layers.light ? 0.5 : 0)) {
        this.fadedAt = this.time;
        for (let i = 0; i < (this.layers.light ? 1 : 20); i++) grid.fade();
      }
      this.ground?.update();
    }
    if (this.time - this.goalAt > 0.5 || this.goalAt < 0) {
      this.goalAt = this.time;
      this.goal = marked ? this.simulation.goal(marked.id, this.aimed) : null;
    }
    this.marks.update(marked, this.simulation, this.grid, this.layers, this.view);
    this.marks.aim(marked, this.goal);
    this.walk();
    this.renderer.render(this.scene, this.camera);
    this.placeLabels(robots);
    if (this.time - this.readAt > 0.2) {
      this.readAt = this.time;
      this.options.onRead(
        this.simulations.flatMap((s) => s.robots.map((r) => this.read(s, r))),
        this.goal,
        this.simulations.flatMap((s, i) => s.encounters.map((e) => ({ ...e, floor: this.floors[i]?.name ?? "" }))).sort((a, b) => b.at - a.at).slice(0, 12),
      );
    }
  }

  private walk() {
    const { people } = this.simulation;
    while (this.walkers.length < people.length) {
      const w = figure(this.colors);
      this.walkers.push(w);
      this.scene.add(w);
    }
    this.walkers.forEach((w, i) => {
      const p = people[i];
      w.visible = p !== undefined;
      if (p) w.position.set(p.x, 0, p.z);
    });
  }

  private read(s: Simulation, r: Robot): Reading {
    const degrees = Math.round((90 + (r.heading * 180) / Math.PI - 180 + 360) % 360);
    return {
      ...{ id: r.id, activity: s.activity(r), lamp: r.lamp, speed: r.speed, progress: s.progress(r) },
      ...{ x: r.x, y: s.floor.depth - r.z, heading: degrees, drift: s.drift(r).metres, match: r.id === this.selected ? this.marks.match : null },
    };
  }

  private placeLabels(robots: Robot[]) {
    if (this.labelLayer.hidden) return;
    const w = this.host.clientWidth;
    const h = this.host.clientHeight;
    const to = this.goal && this.simulation.floor.places.find((p) => p.name === this.aimed);
    this.pin.hidden = !to;
    if (to) {
      const p = new THREE.Vector3(to.x, 0.1, to.z).project(this.camera);
      this.pin.textContent = to.name;
      this.pin.style.transform = `translate(${(((p.x + 1) / 2) * w).toFixed(1)}px, ${(((1 - p.y) / 2) * h).toFixed(1)}px) translate(-50%, 0.5rem)`;
    }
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
    this.ground?.dispose();
    this.models.forEach((m) => m.dispose());
    free(this.scene);
    this.scene.environment?.dispose();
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

/** A person: only a shape and a circle around it, because the map knows no more than that somebody is there. */
function figure(colors: Palette): THREE.Group {
  const kit = new Kit<"body">();
  kit.rod("body", 0.19, 1.15, "#ffffff", [0, 0, 0], [0, 0, 0], 20, 0.13);
  kit.add("body", new THREE.SphereGeometry(0.15, 20, 14), "#ffffff", [0, 1.36, 0]);
  const person = kit.build({ body: new THREE.MeshLambertMaterial({ color: colors.person }) });
  const ring = new THREE.Mesh(new THREE.RingGeometry(0.36, 0.42, 40).rotateX(-Math.PI / 2), flat(colors.person));
  ring.position.y = 0.03;
  return person.add(ring);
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

/** Bright enough on every theme: the marks are drawn over the ground without light. */
const flat = (color: THREE.Color, opacity = 1) => new THREE.MeshBasicMaterial({ color, transparent: true, opacity, depthWrite: false, side: THREE.DoubleSide });

/** Dashes of 25 cm along a line. */
function dashes(line: Point[], half: number, y: number): THREE.BufferGeometry {
  const g = ribbon(line, half, y);
  const along = g.getAttribute("along") as THREE.BufferAttribute;
  const index = g.getIndex();
  if (index) g.setIndex([...index.array].filter((_, i) => (along.getX(index.getX(i - (i % 6))) / 0.45) % 1 < 0.55));
  return g;
}

/** What belongs to the chosen robot: its place, the way ahead of it, its laser scan, and the way behind it by laser and by wheels. */
class Marks {
  readonly group = new THREE.Group();
  /** The share of laser points that fit the map. */
  match = 0;
  private pose = new THREE.Group();
  private way: THREE.Mesh;
  private fan: THREE.Mesh;
  private hits: THREE.InstancedMesh;
  private been: THREE.Mesh;
  private wheels: THREE.Mesh;
  private ghost: THREE.Mesh;
  private best: THREE.Mesh;
  private end: THREE.Mesh;

  constructor(colors: Palette) {
    const empty = () => new THREE.BufferGeometry();
    this.way = new THREE.Mesh(empty(), flat(colors.accent, 0.9));
    this.been = new THREE.Mesh(empty(), flat(colors.accent));
    this.wheels = new THREE.Mesh(empty(), flat(colors.odometry));
    this.ghost = new THREE.Mesh(new THREE.RingGeometry(0.26, 0.33, 40).rotateX(-Math.PI / 2), flat(colors.odometry));
    this.best = new THREE.Mesh(empty(), flat(colors.goal, 0.95));
    this.end = new THREE.Mesh(new THREE.RingGeometry(0.2, 0.42, 40).rotateX(-Math.PI / 2), flat(colors.goal));
    const g = empty();
    g.setAttribute("position", new THREE.BufferAttribute(new Float32Array((RAYS + 1) * 3), 3).setUsage(THREE.DynamicDrawUsage));
    g.setIndex(Array.from({ length: RAYS }, (_, k) => [0, k + 1, ((k + 1) % RAYS) + 1]).flat());
    this.fan = new THREE.Mesh(g, flat(colors.laser, 0.07));
    this.hits = new THREE.InstancedMesh(new THREE.SphereGeometry(0.05, 8, 6), new THREE.MeshBasicMaterial({ color: colors.laser, depthTest: false, transparent: true }), RAYS);
    // The place of the robot in the map: a ring, and the two axes of its frame.
    this.pose.add(new THREE.Mesh(new THREE.RingGeometry(0.62, 0.69, 64).rotateX(-Math.PI / 2), flat(colors.accent)));
    for (const [turn, color] of [[0, "#d23b30"], [Math.PI / 2, "#2e9e4b"]] as const) {
      const axis = new THREE.Mesh(new THREE.PlaneGeometry(0.07, 0.85).rotateX(-Math.PI / 2).translate(0, 0, 0.97), flat(new THREE.Color(color)));
      axis.rotation.y = turn;
      this.pose.add(axis);
    }
    this.group.add(this.fan, this.been, this.wheels, this.ghost, this.way, this.best, this.end, this.pose, this.hits);
    this.group.traverse((o) => (o.frustumCulled = false));
  }

  /** The fastest way to the place that somebody chose. */
  aim(r: Robot | undefined, goal: Goal | null) {
    const line = goal?.way?.line;
    const to = line?.at(-1);
    this.best.visible = this.end.visible = r !== undefined && to !== undefined;
    if (!r || !line || !to) return;
    this.best.geometry.dispose();
    this.best.geometry = ribbon([r, ...line], 0.085, 0.028);
    this.end.position.set(to.x, 0.032, to.z);
  }

  update(r: Robot | undefined, simulation: Simulation, grid: Occupancy, layers: Record<Layer, boolean>, view: View) {
    this.group.visible = r !== undefined;
    if (!r) return;
    const whole = view !== "robot";
    // From far away the points are drawn large and over everything, from close by small and where they are.
    const near = view === "follow" || view === "robot";
    (this.hits.material as THREE.Material).depthTest = near;
    const size = near ? 0.4 : 1;
    this.pose.visible = whole;
    this.way.visible = layers.route;
    this.fan.visible = layers.laser && whole;
    this.hits.visible = layers.laser;
    this.been.visible = this.wheels.visible = this.ghost.visible = layers.odometry && whole;
    this.pose.position.set(r.x, 0.03, r.z);
    this.pose.rotation.y = r.heading;
    const redraw = (mesh: THREE.Mesh, g: THREE.BufferGeometry) => {
      mesh.geometry.dispose();
      mesh.geometry = g;
    };
    if (layers.route) redraw(this.way, ribbon(simulation.course(r, 12), 0.05, 0.016));
    if (layers.odometry) {
      const { line } = simulation.drift(r);
      redraw(this.been, ribbon([...r.trail.map((t) => t.at), r], 0.035, 0.02));
      redraw(this.wheels, dashes(line, 0.045, 0.024));
      const end = line.at(-1);
      if (end) this.ghost.position.set(end.x, 0.026, end.z);
    }

    const found = simulation.scan(r, RAYS, REACH);
    const fan = this.fan.geometry.getAttribute("position") as THREE.BufferAttribute;
    fan.setXYZ(0, r.x, 0.012, r.z);
    const m = new THREE.Matrix4();
    let points = 0;
    let fit = 0;
    found.forEach((d, i) => {
      const a = (i / RAYS) * Math.PI * 2;
      const at = (metres: number) => ({ x: r.x + Math.sin(a) * metres, z: r.z + Math.cos(a) * metres });
      const end = at(d);
      fan.setXYZ(i + 1, end.x, 0.012, end.z);
      if (d >= REACH) return;
      // The laser is a little unsure of every distance, as a real one is.
      const seen = at(d + (Math.random() - 0.5) * 0.05 - 0.09);
      if (grid.holds(seen)) fit++;
      const drawn = near ? at(d - 0.17) : seen;
      this.hits.setMatrixAt(points++, m.makeScale(size, size, size).setPosition(drawn.x, 0.34, drawn.z));
    });
    this.hits.count = points;
    this.hits.instanceMatrix.needsUpdate = true;
    fan.needsUpdate = true;
    this.match += ((points ? fit / points : 0) - this.match) * 0.1;
  }
}
