import { useMemo } from "react";
import { servicesOf, type Items } from "../api/shapes";
import { useQuery } from "../api/store";
import type { Device } from "../api/types";
import { plural } from "../lib/format";
import { recorded } from "../lib/recorded";
import { Link } from "../lib/router";
import { CAPACITY, INVENTED } from "../map/floors";
import { LiveMap } from "../map/LiveMap";
import type { Unit } from "../map/simulation";
import { Loaded, PageHead, SimulatedTag, Version } from "../ui/bits";
import { State } from "../ui/Status";

/** A robot moves on the map only while the server sees it online with every critical service healthy. */
function unitOf(d: Device): Unit {
  const running = d.status === "online" && servicesOf(d).every((s) => s.critical === false || s.state === "healthy");
  const tone = d.status !== "online" ? "off" : d.health === "failed" ? "bad" : running && d.health === "healthy" ? "good" : "warn";
  return { id: d.id, running, tone };
}

export function MapPage() {
  const query = useQuery<Items<Device>>("/devices", 30_000);
  return (
    <>
      <PageHead title="Live map" />
      <Loaded query={query} what="devices">
        {(d) => <Fleet devices={(d.items ?? []).filter((x) => !x.revoked_at)} />}
      </Loaded>
    </>
  );
}

function Fleet({ devices }: { devices: Device[] }) {
  // The list changes with every telemetry message, the units only when a robot starts or stops.
  const key = JSON.stringify(devices.slice(0, CAPACITY).map(unitOf));
  const units = useMemo(() => JSON.parse(key) as Unit[], [key]);
  if (devices.length === 0) return <p>No device is enrolled, so there is nothing to show on the map.</p>;
  return (
    <LiveMap
      units={units}
      note={
        <>
          {recorded.notice ? "Robot status is from a recording" : "Robot status is live"}. Positions, laser, odometry, lamps and people are simulated in this browser, and the floor plan is {INVENTED ? "invented" : "drawn by hand"}. Cells are 15 cm wide.
          {devices.length > CAPACITY && ` Showing ${CAPACITY} of ${plural(devices.length, "device")}.`}
        </>
      }
      details={(id) => {
        const d = devices.find((x) => x.id === id);
        return d && <Details d={d} />;
      }}
    />
  );
}

function Details({ d }: { d: Device }) {
  const battery = (d.simulated ?? []).find((r) => r.name === "battery_level") ?? (d.simulated ?? []).find((r) => r.name === "battery_voltage");
  const down = servicesOf(d).filter((s) => s.critical !== false && s.state !== "healthy");
  return (
    <>
      <dl>
        <div>
          <dt>Connection</dt>
          <dd>
            <State value={d.status} />
          </dd>
        </div>
        <div>
          <dt>Health</dt>
          <dd>
            <State value={d.health} />
          </dd>
        </div>
        {d.status === "online" &&
          down.map((s) => (
            <div key={s.name}>
              <dt>{s.name}</dt>
              <dd>
                <State value={s.state} />
              </dd>
            </div>
          ))}
        <div>
          <dt>Version</dt>
          <dd>
            <Version v={d.current_version} />
          </dd>
        </div>
        {battery && (
          <div>
            <dt>Battery</dt>
            <dd>
              {battery.value.toFixed(1)} {battery.unit} <SimulatedTag />
            </dd>
          </div>
        )}
      </dl>
      <Link to={`/devices/${encodeURIComponent(d.id)}`}>Open device</Link>
    </>
  );
}
