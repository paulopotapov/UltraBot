import { useEffect, useRef, useState, type ReactNode } from "react";
import { StatusIcon } from "../ui/Status";
import type { MapScene, Reading, View } from "./scene";
import type { Unit } from "./simulation";
import "./map.css";

const VIEWS: [View, string][] = [
  ["overview", "Whole floor"],
  ["follow", "Follow"],
  ["robot", "From the robot"],
  ["tour", "Film"],
];

const LAMP = { on: "On", person: "Off, person within 3 m", off: "Off" } as const;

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
  const plan = useRef<HTMLCanvasElement>(null);
  const [scene, setScene] = useState<MapScene | null>(null);
  const [failed, setFailed] = useState(false);
  const [view, setView] = useState<View>("overview");
  const [paused, setPaused] = useState(still);
  const [chosen, setChosen] = useState("");
  const [readings, setReadings] = useState<Reading[]>([]);
  const id = units.some((u) => u.id === chosen) ? chosen : (units[0]?.id ?? "");

  useEffect(() => {
    let made: MapScene | undefined;
    let gone = false;
    // The 3D code is large, so it is loaded only when somebody opens the map.
    Promise.all([import("./scene"), document.fonts.ready]).then(
      ([m]) => {
        if (gone || !host.current || !plan.current) return;
        made = new m.MapScene(host.current, plan.current, { onSelect: setChosen, onRead: setReadings, covered: () => (matchMedia("(min-width: 861px)").matches ? 280 : 0) });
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
              Building the hospital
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
              <button type="button" aria-pressed={u.id === id} onClick={() => setChosen(u.id)}>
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
                  <dt>UV-C lamp</dt>
                  <dd className={`map-lamp map-lamp-${reading.lamp}`}>{LAMP[reading.lamp]}</dd>
                </div>
                <div>
                  <dt>Speed</dt>
                  <dd>{reading.speed.toFixed(1)} m/s</dd>
                </div>
                <div>
                  <dt>Room covered</dt>
                  <dd>{reading.covered === null ? "Not in its room" : `${Math.round(reading.covered * 100)}%`}</dd>
                </div>
              </dl>
            )}
            {details(id)}
          </div>
        )}
      </section>
      <canvas className="map-plan" ref={plan} aria-hidden="true" />
      <p className="map-note">{note}</p>
    </div>
  );
}
