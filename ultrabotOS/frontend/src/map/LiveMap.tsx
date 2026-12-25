import { useEffect, useRef, useState, type ReactNode } from "react";
import { StatusIcon } from "../ui/Status";
import { FLOORS } from "./floors";
import type { MapScene, Reading, View } from "./scene";
import { MAX_ROBOTS, levelOf, type Unit } from "./simulation";
import "./map.css";

const VIEWS: [View, string][] = [
  ["overview", "Whole map"],
  ["above", "From above"],
  ["follow", "Follow"],
  ["robot", "From the robot"],
];

interface Props {
  units: Unit[];
  /** Always visible on the picture: what of it is real. */
  note: ReactNode;
  /** Facts from the server about the chosen robot. */
  details: (id: string) => ReactNode;
}

const still = () => matchMedia("(prefers-reduced-motion: reduce)").matches;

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
  const shown = units.slice(0, MAX_ROBOTS);
  const floorOf = (robot: string) => levelOf(Math.max(0, shown.findIndex((u) => u.id === robot)), FLOORS.length);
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
        made = new m.MapScene(host.current, FLOORS, { onSelect: setChosen, onRead: setReadings, covered: () => (matchMedia("(min-width: 861px)").matches ? 280 : 0) });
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

  useEffect(() => scene?.setUnits(units), [scene, units]);
  useEffect(() => scene?.setLevel(level), [scene, level]);
  useEffect(() => scene?.select(id), [scene, id]);
  useEffect(() => scene?.setView(view), [scene, view]);
  useEffect(() => scene?.setPaused(paused), [scene, paused]);

  const reading = readings.find((r) => r.id === id);
  return (
    <div className="map" ref={stage}>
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
      <section className="map-side" aria-label="Robots">
        <ul>
          {units.map((u) => (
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
                <div>
                  <dt>Now</dt>
                  <dd>{reading.activity}</dd>
                </div>
                <div>
                  <dt>Floor</dt>
                  <dd>{FLOORS[level]?.name}</dd>
                </div>
                <div>
                  <dt>UV-C lamp</dt>
                  <dd className={reading.lamp ? "map-lamp-on" : undefined}>{reading.lamp ? "On" : "Off"}</dd>
                </div>
                <div>
                  <dt>Speed</dt>
                  <dd>{reading.speed.toFixed(1)} m/s</dd>
                </div>
                <div>
                  <dt>Round done</dt>
                  <dd>{Math.round(reading.progress * 100)}%</dd>
                </div>
              </dl>
            )}
            {details(id)}
          </div>
        )}
      </section>
      <p className="map-note">{note}</p>
    </div>
  );
}
