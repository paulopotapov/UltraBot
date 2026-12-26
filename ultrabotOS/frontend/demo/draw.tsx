import "@fontsource-variable/atkinson-hyperlegible-next/wght.css";
import "../src/styles/base.css";
import "../src/map/map.css";
import "./draw.css";
import { useEffect, useMemo, useRef, useState, type PointerEvent } from "react";
import { createRoot } from "react-dom/client";
import { SAMPLE, closest, far, length, open, part, prepare, segment, type Plan, type Point, type Segment } from "../src/map/plan";
import type { MapScene, View } from "../src/map/scene";
import { EMPTY, Store, create, type Saved, type Sheet } from "./store";

/** Draw a floor plan and a route by hand, and see the 3D map of it at once. In Portuguese, for the person who draws. */
type Tool = "wall" | "room" | "door" | "lift" | "route" | "erase" | "move";

const TOOLS: [Tool, string, string][] = [
  ["wall", "Parede", "Arrasta de um ponto ao outro para fazer uma parede. Quase a direito fica a direito."],
  ["room", "Sala ou corredor", "Arrasta na diagonal para fazer um retângulo com quatro paredes."],
  ["door", "Porta", "Carrega em cima de uma parede para pôr uma porta."],
  ["lift", "Elevador", "Carrega no sítio do elevador, ou arrasta na diagonal para lhe dar o tamanho."],
  ["route", "Percurso", "Carrega ponto a ponto por onde o robô passa. Acaba no primeiro ponto para ele andar em círculo. Arrasta um ponto para o mudar."],
  ["erase", "Apagar", "Carrega numa coisa para a apagar. Arrasta ao longo de uma parede para lhe abrir um buraco."],
  ["move", "Mover a folha", "Arrasta a folha. Com a roda do rato ou dois dedos aproximas e afastas."],
];

const SAVED: Record<Saved, string> = { saved: "Desenho guardado", saving: "A guardar", here: "Guardado só neste browser", nowhere: "Não ficou guardado neste browser" };
const VIEWS: [View, string][] = [["overview", "De longe"], ["above", "De cima"], ["follow", "Seguir"]];
const UNITS = [{ id: "ubot-001", running: true, tone: "good" as const }];
const SNAP = 0.25;

interface Area {
  x: number;
  z: number;
  /** Metres across the drawing area. */
  span: number;
}

const snap = (p: Point): Point => ({ x: Math.round(p.x / SNAP) * SNAP, z: Math.round(p.z / SNAP) * SNAP });
const metres = (n: number) => `${n.toLocaleString("pt-PT", { maximumFractionDigits: 2 })} m`;
const nearest = (list: Segment[], p: Point, reach: number) =>
  list.map((s) => ({ s, ...closest(s, p) })).filter((c) => c.away < reach).sort((a, b) => a.away - b.away)[0];

const corners = (a: Point, b: Point): Segment[] => [segment(a.x, a.z, b.x, a.z), segment(b.x, a.z, b.x, b.z), segment(b.x, b.z, a.x, b.z), segment(a.x, b.z, a.x, a.z)];
/** A door belongs to the wall under it, and goes away with it. */
const onWall = (walls: Segment[], d: Segment) => walls.some((w) => closest(w, { x: d.ax, z: d.az }).away < 0.02 && closest(w, { x: d.bx, z: d.bz }).away < 0.02);

const isEmpty = (p: Plan) => p.walls.length + p.route.length + p.lifts.length === 0;
const box = (s: Segment) => ({ x0: Math.min(s.ax, s.bx), x1: Math.max(s.ax, s.bx), z0: Math.min(s.az, s.bz), z1: Math.max(s.az, s.bz) });

function fit(plan: Plan, wide: number): Area {
  if (isEmpty(plan)) return { x: -1, z: -1, span: 24 };
  const f = prepare(plan);
  const xs = [...[...plan.walls, ...plan.lifts].flatMap((w) => [w.ax, w.bx]), ...plan.route.map((p) => p.x)];
  const zs = [...[...plan.walls, ...plan.lifts].flatMap((w) => [w.az, w.bz]), ...plan.route.map((p) => p.z)];
  const span = Math.max(f.width - 3, (f.depth - 3) * wide, 12);
  return { x: (Math.min(...xs) + Math.max(...xs) - span) / 2, z: (Math.min(...zs) + Math.max(...zs) - span / wide) / 2, span };
}

function Page() {
  const [saved, setSaved] = useState<Saved | null>(null);
  const [store] = useState(() => new Store(setSaved));
  const [sheets, setSheets] = useState<Sheet[]>(() => (store.sheets.length > 0 ? store.sheets : [create("Andar 1")]));
  const [chosen, setChosen] = useState("");
  const sheet = sheets.find((s) => s.id === chosen) ?? (sheets[0] as Sheet);
  const { plan } = sheet;
  const [past, setPast] = useState<Plan[]>([]);
  const [tool, setTool] = useState<Tool>("wall");
  const [door, setDoor] = useState(1.2);
  const [side, setSide] = useState<"draw" | "see">("draw");
  const [fitted, setFitted] = useState(0);

  useEffect(() => {
    void store.connect((all) => {
      if (all.length > 0) setSheets(all);
      setPast([]);
      setFitted((n) => n + 1);
    });
  }, [store]);

  /** From the first change on, the floor that is shown stays the chosen one. */
  const keep = (next: Sheet) => {
    setSheets(store.save(next));
    setChosen(next.id);
  };
  const choose = (id: string) => {
    setChosen(id);
    setPast([]);
    setFitted((n) => n + 1);
  };
  const change = (next: Plan) => {
    setPast((all) => [...all.slice(-80), plan]);
    keep({ ...sheet, plan: next });
  };
  const undo = () => {
    const last = past.at(-1);
    if (!last) return;
    setPast(past.slice(0, -1));
    keep({ ...sheet, plan: last });
  };
  const undoing = useRef(undo);
  useEffect(() => {
    undoing.current = undo;
  });
  useEffect(() => {
    const key = (e: KeyboardEvent) => {
      if (!(e.metaKey || e.ctrlKey) || e.shiftKey || e.key.toLowerCase() !== "z") return;
      e.preventDefault();
      undoing.current();
    };
    addEventListener("keydown", key);
    return () => removeEventListener("keydown", key);
  }, []);

  const empty = isEmpty(plan);
  const loop = plan.route.length > 3 && far(plan.route[0] as Point, plan.route.at(-1) as Point) < 0.3;
  return (
    <main className={`draw draw-${side}`}>
      <header>
        <h1>Desenha o hospital</h1>
        <p role="status">{saved ? SAVED[saved] : ""}</p>
        <div className="draw-sides" role="group" aria-label="Mostrar">
          <button type="button" aria-pressed={side === "draw"} onClick={() => setSide("draw")}>
            Desenho
          </button>
          <button type="button" aria-pressed={side === "see"} onClick={() => setSide("see")}>
            Mapa 3D
          </button>
        </div>
      </header>
      <nav className="draw-floors" aria-label="Andares">
        {sheets.map((s) => (
          <button key={s.id} type="button" aria-pressed={s.id === sheet.id} onClick={() => choose(s.id)}>
            {s.name || "Sem nome"}
          </button>
        ))}
        <button
          type="button"
          onClick={() => {
            const next = create(`Andar ${sheets.length + 1}`);
            keep(next);
            choose(next.id);
          }}
        >
          + Novo andar
        </button>
        <label>
          Nome deste andar
          <input value={sheet.name} maxLength={40} onChange={(e) => keep({ ...sheet, name: e.target.value })} />
        </label>
      </nav>
      <section className="draw-sheet" aria-label="Desenho">
        <div className="draw-tools" role="group" aria-label="Ferramentas">
          {TOOLS.map(([t, name]) => (
            <button key={t} type="button" aria-pressed={tool === t} onClick={() => setTool(t)}>
              {name}
            </button>
          ))}
        </div>
        <p className="draw-hint">
          {TOOLS.find(([t]) => t === tool)?.[2]}
          {tool === "door" && (
            <label>
              Largura
              <select value={door} onChange={(e) => setDoor(Number(e.target.value))}>
                {[0.9, 1.2, 1.6, 2].map((w) => (
                  <option key={w} value={w}>
                    {metres(w)}
                  </option>
                ))}
              </select>
            </label>
          )}
        </p>
        <Drawing plan={plan} tool={tool} door={door} loop={loop} fitted={fitted} onChange={change} />
        <div className="draw-actions">
          <button type="button" disabled={past.length === 0} onClick={undo}>
            Anular
          </button>
          <button type="button" onClick={() => setFitted(fitted + 1)}>
            Ver tudo
          </button>
          {empty ? (
            <button
              type="button"
              onClick={() => {
                change(SAMPLE);
                setFitted(fitted + 1);
              }}
            >
              Pôr um exemplo
            </button>
          ) : (
            <button type="button" onClick={() => change(EMPTY)}>
              Limpar tudo
            </button>
          )}
          <span>Cada quadrado tem 1 m</span>
        </div>
      </section>
      <Preview plan={plan} shown={side === "see"} />
    </main>
  );
}

interface DrawingProps {
  plan: Plan;
  tool: Tool;
  door: number;
  loop: boolean;
  /** Changes when the whole drawing has to come into view. */
  fitted: number;
  onChange: (plan: Plan) => void;
}

type Drag = { from: Point; to: Point; point: number } | null;

function Drawing({ plan, tool, door, loop, fitted, onChange }: DrawingProps) {
  const svg = useRef<SVGSVGElement>(null);
  const [size, setSize] = useState({ w: 600, h: 500 });
  const [sheet, setSheet] = useState<Area>(() => fit(plan, 1.2));
  const [drag, setDrag] = useState<Drag>(null);
  const [over, setOver] = useState<Point | null>(null);
  const fingers = useRef(new Map<number, { x: number; y: number }>());
  const pixel = sheet.span / size.w;
  const wide = size.w / size.h;

  useEffect(() => {
    const el = svg.current;
    if (!el) return;
    const watcher = new ResizeObserver(() => {
      if (el.clientWidth > 0) setSize({ w: el.clientWidth, h: el.clientHeight });
    });
    watcher.observe(el);
    return () => watcher.disconnect();
  }, []);

  const latest = useRef({ plan, wide });
  useEffect(() => {
    latest.current = { plan, wide };
  });
  useEffect(() => setSheet(fit(latest.current.plan, latest.current.wide)), [fitted]);

  /** Zooms around a place on the screen. */
  const zoom = (by: number, x: number, y: number) =>
    setSheet((s) => {
      const span = Math.max(4, Math.min(300, s.span * by));
      const k = (s.span - span) / size.w;
      return { x: s.x + x * k, z: s.z + y * k, span };
    });
  const zooming = useRef(zoom);
  useEffect(() => {
    zooming.current = zoom;
  });
  useEffect(() => {
    const el = svg.current;
    if (!el) return;
    // React listens to the wheel passively, which would let the page scroll as well.
    const wheel = (e: WheelEvent) => {
      e.preventDefault();
      const box = el.getBoundingClientRect();
      zooming.current(Math.exp(Math.max(-60, Math.min(60, e.deltaY)) * 0.004), e.clientX - box.left, e.clientY - box.top);
    };
    el.addEventListener("wheel", wheel, { passive: false });
    return () => el.removeEventListener("wheel", wheel);
  }, []);

  const at = (e: PointerEvent): Point => {
    const box = e.currentTarget.getBoundingClientRect();
    return { x: sheet.x + (e.clientX - box.left) * pixel, z: sheet.z + (e.clientY - box.top) * pixel };
  };
  const reach = Math.max(0.25, 14 * pixel);

  /** The end of a wall that is close by, or else the grid. */
  const pin = (p: Point): Point => {
    const ends = plan.walls.flatMap((w) => [{ x: w.ax, z: w.az }, { x: w.bx, z: w.bz }]).filter((q) => far(p, q) < Math.max(0.3, 10 * pixel));
    return ends.sort((a, b) => far(p, a) - far(p, b))[0] ?? snap(p);
  };
  /** The other end of a wall: almost level or upright becomes exactly so. */
  const straight = (a: Point, p: Point): Point => {
    const b = pin(p);
    if (Math.abs(b.x - a.x) < Math.abs(b.z - a.z) * 0.1) return { x: a.x, z: b.z };
    return Math.abs(b.z - a.z) < Math.abs(b.x - a.x) * 0.1 ? { x: b.x, z: a.z } : b;
  };
  const framed = tool === "wall" || tool === "room" || tool === "lift";
  const place = (from: Point, p: Point) => (tool === "wall" ? straight(from, p) : framed ? pin(p) : p);

  /** The free place on a wall that is closest to p. Doors do not lie on top of each other. */
  const doorAt = (p: Point): Segment | null => {
    const hit = nearest(plan.walls, p, Math.max(0.6, reach));
    if (!hit) return null;
    const l = length(hit.s);
    const w = Math.min(door, l);
    const taken = plan.doors
      .filter((d) => closest(hit.s, { x: (d.ax + d.bx) / 2, z: (d.az + d.bz) / 2 }).away < 0.05)
      .map((d) => [closest(hit.s, { x: d.ax, z: d.az }).along, closest(hit.s, { x: d.bx, z: d.bz }).along].sort((a, b) => a - b) as [number, number]);
    const wanted = Math.max(0, Math.min(l - w, Math.round(hit.along / SNAP) * SNAP - w / 2));
    const from = [wanted, ...taken.flatMap(([a, b]) => [a - w - 0.1, b + 0.1])]
      .filter((t) => t > -0.001 && t + w < l + 0.001 && taken.every(([a, b]) => t + w <= a + 0.001 || t >= b - 0.001))
      .sort((a, b) => Math.abs(a - wanted) - Math.abs(b - wanted))[0];
    return from === undefined ? null : part(hit.s, from, from + w);
  };

  const down = (e: PointerEvent<SVGSVGElement>) => {
    if (e.button > 1) return;
    e.currentTarget.setPointerCapture(e.pointerId);
    fingers.current.set(e.pointerId, { x: e.clientX, y: e.clientY });
    // A second finger moves the sheet, and what the first one began is dropped.
    if (fingers.current.size > 1) return void setDrag(null);
    const p = at(e);
    const point = tool === "route" ? plan.route.findIndex((q) => far(p, q) < reach) : -1;
    const start = framed ? pin(p) : p;
    setDrag({ from: start, to: start, point });
  };

  const move = (e: PointerEvent<SVGSVGElement>) => {
    const p = at(e);
    const before = fingers.current.get(e.pointerId);
    if (e.pointerType === "mouse") setOver(p);
    if (!before) return;
    const now = { x: e.clientX, y: e.clientY };
    const other = [...fingers.current].find(([id]) => id !== e.pointerId)?.[1];
    fingers.current.set(e.pointerId, now);
    if (other || tool === "move" || e.buttons === 4) {
      const share = other ? 0.5 : 1;
      setSheet((s) => ({ ...s, x: s.x - (now.x - before.x) * pixel * share, z: s.z - (now.y - before.y) * pixel * share }));
      if (other) {
        const box = e.currentTarget.getBoundingClientRect();
        const apart = (a: { x: number; y: number }) => Math.max(20, Math.hypot(a.x - other.x, a.y - other.y));
        zoom(apart(before) / apart(now), (now.x + other.x) / 2 - box.left, (now.y + other.y) / 2 - box.top);
      }
      return;
    }
    if (drag) setDrag({ ...drag, to: place(drag.from, p) });
  };

  const up = (e: PointerEvent<SVGSVGElement>) => {
    fingers.current.delete(e.pointerId);
    const done = drag;
    setDrag(null);
    if (!done || e.type === "pointercancel" || e.button === 1) return;
    const { from, to, point } = done;
    const moved = far(from, to) > 6 * pixel;
    if (tool === "wall" && far(from, to) > 0.1) onChange({ ...plan, walls: [...plan.walls, segment(from.x, from.z, to.x, to.z)] });
    if (tool === "room" && Math.abs(from.x - to.x) > 0.1 && Math.abs(from.z - to.z) > 0.1) onChange({ ...plan, walls: [...plan.walls, ...corners(from, to)] });
    if (tool === "lift") {
      const sized = Math.abs(from.x - to.x) > 0.6 && Math.abs(from.z - to.z) > 0.6;
      onChange({ ...plan, lifts: [...plan.lifts, sized ? segment(from.x, from.z, to.x, to.z) : segment(from.x - 1, from.z - 1, from.x + 1, from.z + 1)] });
    }
    if (tool === "door") {
      const d = doorAt(to);
      if (d) onChange({ ...plan, doors: [...plan.doors, d] });
    }
    if (tool === "route") {
      if (point >= 0 && moved) {
        onChange({ ...plan, route: moveTo(point, to) });
      } else if (point === 0 && !loop && plan.route.length > 2) onChange({ ...plan, route: [...plan.route, plan.route[0] as Point] });
      else {
        // A point that exists already can be passed again, on the way back out of a room.
        const next = plan.route[point] ?? snap(to);
        const before = loop ? plan.route.slice(0, -1) : plan.route;
        const last = before.at(-1);
        if (!last || far(last, next) > 0.1) onChange({ ...plan, route: [...before, next] });
      }
    }
    if (tool === "erase") erase(from, to, moved);
  };

  /** The route passes some places more than once: they move together. */
  const moveTo = (point: number, to: Point) => {
    const old = plan.route[point];
    return plan.route.map((q) => (old && far(q, old) < 0.01 ? snap(to) : q));
  };

  const erase = (from: Point, to: Point, moved: boolean) => {
    const wall = nearest(plan.walls, from, reach);
    if (moved && wall) {
      const end = Math.round(closest(wall.s, to).along / SNAP) * SNAP;
      const start = Math.round(wall.along / SNAP) * SNAP;
      const gap = part(wall.s, Math.min(start, end), Math.min(length(wall.s), Math.max(start, end)));
      const walls = plan.walls.flatMap((w) => open(w, gap));
      return onChange({ ...plan, walls, doors: plan.doors.filter((d) => onWall(walls, d)) });
    }
    const point = plan.route.findLastIndex((q) => far(from, q) < reach);
    if (point >= 0) {
      const shared = loop && (point === 0 || point === plan.route.length - 1);
      return onChange({ ...plan, route: shared ? plan.route.slice(0, -1) : plan.route.filter((_, i) => i !== point) });
    }
    const gap = nearest(plan.doors, from, reach);
    if (gap) return onChange({ ...plan, doors: plan.doors.filter((d) => d !== gap.s) });
    if (wall) {
      const walls = plan.walls.filter((w) => w !== wall.s);
      return onChange({ ...plan, walls, doors: plan.doors.filter((d) => onWall(walls, d)) });
    }
    const lift = plan.lifts.findLast((s) => {
      const b = box(s);
      return from.x > b.x0 && from.x < b.x1 && from.z > b.z0 && from.z < b.z1;
    });
    if (lift) onChange({ ...plan, lifts: plan.lifts.filter((s) => s !== lift) });
  };

  const walls = useMemo(() => plan.doors.reduce((all, d) => all.flatMap((w) => open(w, d)), plan.walls), [plan]);
  const route = drag && tool === "route" && drag.point >= 0 && far(drag.from, drag.to) > 6 * pixel ? moveTo(drag.point, drag.to) : plan.route;
  const drawn = drag && far(drag.from, drag.to) > 0.05 ? drag : null;
  const ghost = tool === "door" ? (drag ? doorAt(drag.to) : over && doorAt(over)) : null;
  const every = sheet.span > 90 ? 5 : 1;
  const line = (s: Segment, i: number, name: string) => <line key={i} className={name} x1={s.ax} y1={s.az} x2={s.bx} y2={s.bz} />;
  const label = (x: number, z: number, text: string) => (
    <text className="d-size" x={x} y={z} fontSize={15 * pixel} strokeWidth={4 * pixel}>
      {text}
    </text>
  );
  const lift = (s: Segment, key: number, name = "") => {
    const { x0, x1, z0, z1 } = box(s);
    return <path key={`lift${key}`} className={`d-lift ${name}`} d={`M${x0} ${z0}H${x1}V${z1}H${x0}ZL${x1} ${z1}M${x1} ${z0}L${x0} ${z1}`} strokeWidth={Math.max(0.06, 1.5 * pixel)} />;
  };
  return (
    <svg
      ref={svg}
      role="application"
      aria-label="Folha de desenho. Usa o rato ou o dedo."
      className={`draw-paper draw-paper-${tool}`}
      viewBox={`${sheet.x} ${sheet.z} ${sheet.span} ${sheet.span / wide}`}
      preserveAspectRatio="none"
      onPointerDown={down}
      onPointerMove={move}
      onPointerUp={up}
      onPointerCancel={up}
      onPointerLeave={() => setOver(null)}
    >
      <defs>
        <pattern id="grid" width={every} height={every} patternUnits="userSpaceOnUse">
          <path d={`M${every} 0H0V${every}`} fill="none" stroke="#c3d2d6" strokeWidth={pixel} />
        </pattern>
        <pattern id="grid5" width={every * 5} height={every * 5} patternUnits="userSpaceOnUse">
          <path d={`M${every * 5} 0H0V${every * 5}`} fill="none" stroke="#93abb2" strokeWidth={pixel} />
        </pattern>
      </defs>
      {["grid", "grid5"].map((id) => (
        <rect key={id} x={sheet.x} y={sheet.z} width={sheet.span} height={sheet.span / wide} fill={`url(#${id})`} />
      ))}
      {plan.lifts.map((s, i) => lift(s, i))}
      {walls.map((w, i) => line(w, i, "d-wall"))}
      {plan.doors.map((d, i) => line(d, i, "d-door"))}
      {route.length > 1 && <polyline className="d-route" points={route.map((p) => `${p.x},${p.z}`).join(" ")} strokeWidth={Math.max(0.14, 3 * pixel)} />}
      {route.map((p, i) => (
        <circle key={i} className={i === 0 ? "d-first" : "d-point"} cx={p.x} cy={p.z} r={(i === 0 ? 8 : 5) * pixel} strokeWidth={2 * pixel} />
      ))}
      {ghost && line(ghost, 0, "d-door d-ghost")}
      {drawn && tool === "wall" && (
        <>
          {line(segment(drawn.from.x, drawn.from.z, drawn.to.x, drawn.to.z), 0, "d-wall d-ghost")}
          {label((drawn.from.x + drawn.to.x) / 2, (drawn.from.z + drawn.to.z) / 2 - 12 * pixel, metres(far(drawn.from, drawn.to)))}
        </>
      )}
      {drawn && (tool === "room" || tool === "lift") && (
        <>
          {tool === "lift" ? lift(segment(drawn.from.x, drawn.from.z, drawn.to.x, drawn.to.z), -1, "d-ghost") : corners(drawn.from, drawn.to).map((w, i) => line(w, i, "d-wall d-ghost"))}
          {label((drawn.from.x + drawn.to.x) / 2, (drawn.from.z + drawn.to.z) / 2, `${metres(Math.abs(drawn.from.x - drawn.to.x))} × ${metres(Math.abs(drawn.from.z - drawn.to.z))}`)}
        </>
      )}
      {drawn && tool === "erase" && nearest(plan.walls, drawn.from, reach) && line(segment(drawn.from.x, drawn.from.z, drawn.to.x, drawn.to.z), 0, "d-erase")}
    </svg>
  );
}

function Preview({ plan, shown }: { plan: Plan; shown: boolean }) {
  const host = useRef<HTMLDivElement>(null);
  const first = useRef(plan);
  const [scene, setScene] = useState<MapScene | null>(null);
  const [failed, setFailed] = useState(false);
  const [view, setView] = useState<View>("overview");

  useEffect(() => {
    let made: MapScene | undefined;
    let gone = false;
    import("../src/map/scene")
      .then((m) => {
        if (gone || !host.current) return;
        made = new m.MapScene(host.current, [{ name: "", plan: first.current }], { onSelect: () => undefined, onRead: () => undefined });
        made.setUnits(UNITS);
        made.select("ubot-001");
        setScene(made);
      })
      .catch((error: unknown) => {
        console.warn("The 3D map could not start.", error);
        if (!gone) setFailed(true);
      });
    return () => {
      gone = true;
      made?.dispose();
    };
  }, []);
  useEffect(() => {
    // A pause in the drawing, so that the map is not built again for each of many quick changes.
    const timer = setTimeout(() => scene?.setFloors([{ name: "", plan }]), 250);
    return () => clearTimeout(timer);
  }, [scene, plan]);
  useEffect(() => scene?.setView(view), [scene, view]);

  return (
    <section className="draw-map map" aria-label="Mapa 3D" data-shown={shown}>
      <div className="map-host" ref={host}>
        {!scene && <p className="map-message">{failed ? "Este browser não conseguiu abrir o 3D. O desenho funciona na mesma." : "A montar o mapa 3D"}</p>}
      </div>
      <div className="map-bar">
        <div className="map-views" role="group" aria-label="Câmara">
          {VIEWS.map(([v, name]) => (
            <button key={v} type="button" aria-pressed={view === v} onClick={() => setView(v)}>
              {name}
            </button>
          ))}
        </div>
      </div>
      {scene && plan.route.length < 2 && <p className="map-note">Desenha o percurso para o robô aparecer.</p>}
    </section>
  );
}

createRoot(document.getElementById("root") as HTMLElement).render(<Page />);
