import { useEffect, useRef, useState, type ReactNode } from "react";
import { StatusIcon } from "../ui/Status";
import { CAPACITY, FLOORS, ROOM } from "./floors";
import type { Layer, MapScene, Reading, View } from "./scene";
import { spread, type Unit } from "./simulation";
import "./map.css";

const VIEWS: [View, string][] = [
  ["overview", "Whole map"],
  ["above", "From above"],
  ["follow", "Follow"],
  ["robot", "From the robot"],
];

const CELLS = [["free", "Free"], ["occupied", "Occupied"], ["unknown", "Unknown"]] as const;

const LAYERS: [Layer, string][] = [
  ["laser", "Laser scan"],
  ["route", "Route"],
  ["odometry", "Position and odometry"],
  ["light", "UV-C light"],
];

interface Props {
  units: Unit[];
  /** Always visible below the picture: what of it is real. */
  note: ReactNode;
  /** Facts from the server about the chosen robot. */
  details: (id: string) => ReactNode;
}

const still = () => matchMedia("(prefers-reduced-motion: reduce)").matches;
const signed = (v: number) => `${v.toFixed(2)} m`;

export function LiveMap({ units, note, details }: Props) {
  const stage = useRef<HTMLDivElement>(null);
  const host = useRef<HTMLDivElement>(null);
  const [scene, setScene] = useState<MapScene | null>(null);
  const [failed, setFailed] = useState(false);
  const [view, setView] = useState<View>("overview");
  const [paused, setPaused] = useState(still);
  const [chosen, setChosen] = useState("");
  const [level, setLevel] = useState(0);
  const [readings, setReadings] = useState<Reading[]>([]);
  const [layers, setLayers] = useState<Record<Layer, boolean>>({ laser: true, route: true, odometry: true, light: true });
  const shown = units.slice(0, CAPACITY);
  const levels = spread(shown.length, ROOM);
  const floorOf = (robot: string) => levels[shown.findIndex((u) => u.id === robot)] ?? 0;
  const onFloor = shown.filter((u) => floorOf(u.id) === level);
  // The chosen robot is always on the floor that is shown, so that the camera can follow it.
  const id = (onFloor.find((u) => u.id === chosen) ?? onFloor[0])?.id ?? "";
  const choose = (robot: string) => {
    setChosen(robot);
    setLevel(floorOf(robot));
  };

  useEffect(() => {
    let made: MapScene | undefined;
    let gone = false;
    // The 3D code is large, so it is loaded only when somebody opens the map.
    Promise.all([import("./scene"), document.fonts.ready]).then(
      ([m]) => {
        if (gone || !host.current) return;
        made = new m.MapScene(host.current, FLOORS, { onSelect: setChosen, onRead: setReadings });
        setScene(made);
      },
    ).catch((error: unknown) => {
      if (gone) return;
      console.warn("The 3D map could not start.", error);
      setFailed(true);
    });
    return () => {
      gone = true;
      made?.dispose();
    };
  }, []);

  useEffect(() => scene?.setUnits(units.slice(0, CAPACITY)), [scene, units]);
  useEffect(() => scene?.setLayers(layers), [scene, layers]);
  useEffect(() => {
    // The map takes its colours from the page: they change with the theme.
    const change = () => scene?.recolor();
    const system = matchMedia("(prefers-color-scheme: dark)");
    const chosenTheme = new MutationObserver(change);
    system.addEventListener("change", change);
    chosenTheme.observe(document.documentElement, { attributeFilter: ["data-theme"] });
    return () => {
      system.removeEventListener("change", change);
      chosenTheme.disconnect();
    };
  }, [scene]);
  useEffect(() => scene?.setLevel(level), [scene, level]);
  useEffect(() => scene?.select(id), [scene, id]);
  useEffect(() => scene?.setView(view), [scene, view]);
  useEffect(() => scene?.setPaused(paused), [scene, paused]);

  const reading = readings.find((r) => r.id === id);
  return (
    <div className="map" ref={stage}>
      <div className="map-bar">
        <div className="map-views" role="group" aria-label="Camera">
          {VIEWS.map(([v, label]) => (
            <button key={v} type="button" aria-pressed={view === v} onClick={() => setView(v)}>
              {label}
            </button>
          ))}
        </div>
        {FLOORS.length > 1 && (
          <div className="map-views" role="group" aria-label="Floor">
            {FLOORS.map((f, i) => (
              <button key={i} type="button" aria-pressed={level === i} onClick={() => setLevel(i)}>
                {f.name}
              </button>
            ))}
          </div>
        )}
        <div className="map-views">
          <button type="button" onClick={() => setPaused(!paused)}>
            {paused ? "Play" : "Pause"}
          </button>
          <button type="button" disabled={!scene} onClick={() => scene?.mapAgain()}>
            Map again
          </button>
          {document.fullscreenEnabled && (
            <button
              type="button"
              onClick={() => {
                void (document.fullscreenElement ? document.exitFullscreen() : stage.current?.requestFullscreen())?.catch(() => undefined);
              }}
            >
              Full screen
            </button>
          )}
        </div>
      </div>
      <div className="map-host" ref={host}>
        {failed ? (
          <p className="map-message" role="alert">
            This browser could not start the 3D view. The list of robots still works.
          </p>
        ) : (
          !scene && (
            <p className="map-message" role="status">
              Building the map
            </p>
          )
        )}
      </div>
      <section className="map-side" aria-label="Robots">
        <ul>
          {shown.map((u) => (
            <li key={u.id}>
              <button type="button" aria-pressed={u.id === id} onClick={() => choose(u.id)}>
                <StatusIcon tone={u.tone} />
                <span className="map-id">{u.id}</span>
                <span className="map-doing">{readings.find((r) => r.id === u.id)?.activity ?? ""}</span>
              </button>
            </li>
          ))}
        </ul>
        {id && (
          <div className="map-details">
            <h2>{id}</h2>
            {reading && (
              <dl>
                <Fact name="Now">{reading.activity}</Fact>
                <Fact name="Floor">{FLOORS[level]?.name}</Fact>
                <Fact name="Position x, y">
                  {reading.x.toFixed(2)}, {signed(reading.y)}
                </Fact>
                <Fact name="Heading">{reading.heading}°</Fact>
                <Fact name="Speed">{reading.speed.toFixed(1)} m/s</Fact>
                {reading.match !== null && <Fact name="Laser fits map">{Math.round(reading.match * 100)}%</Fact>}
                <Fact name="Odometry is off by">{signed(reading.drift)}</Fact>
                <Fact name="UV-C lamp">{reading.lamp ? "On" : "Off"}</Fact>
                <Fact name="Round done">{Math.round(reading.progress * 100)}%</Fact>
              </dl>
            )}
            {details(id)}
          </div>
        )}
      </section>
      <div className="map-legend">
        <ul aria-label="Cells of the map">
          {CELLS.map(([kind, label]) => (
            <li key={kind}>
              <i className={`map-key map-key-${kind}`} aria-hidden="true" />
              {label}
            </li>
          ))}
        </ul>
        <div role="group" aria-label="Layers">
          {LAYERS.map(([layer, label]) => (
            <label key={layer}>
              <input type="checkbox" checked={layers[layer]} onChange={(e) => setLayers({ ...layers, [layer]: e.target.checked })} />
              <i className={`map-key map-key-${layer}`} aria-hidden="true" />
              {label}
            </label>
          ))}
        </div>
      </div>
      <p className="map-note">{note}</p>
    </div>
  );
}

function Fact({ name, children }: { name: string; children: ReactNode }) {
  return (
    <div>
      <dt>{name}</dt>
      <dd>{children}</dd>
    </div>
  );
}
