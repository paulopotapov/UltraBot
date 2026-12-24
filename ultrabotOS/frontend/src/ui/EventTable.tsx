import type { DeviceEvent } from "../api/types";
import { eventAttrs } from "../api/shapes";
import { ms, words } from "../lib/format";
import { Link } from "../lib/router";
import { DataTable, type Column } from "./DataTable";
import { DeviceLink } from "./DeviceLink";
import { State } from "./Status";
import { Time } from "./bits";

function attr(k: string, v: string): string {
  return k.endsWith("_ms") && k !== "at_ms" && v !== "" && Number.isFinite(Number(v)) ? `${words(k.slice(0, -3))} ${ms(Number(v))}` : `${words(k)} ${v}`;
}

export function EventTable({ events, caption, empty, showDevice = true }: { events: DeviceEvent[]; caption: string; empty: string; showDevice?: boolean }) {
  const columns: Column<DeviceEvent>[] = [
    { key: "at", header: "Time", cell: (e) => <Time at={e.at} />, sort: (e) => Date.parse(e.at) },
    { key: "severity", header: "Severity", cell: (e) => <State value={e.severity} />, sort: (e) => ["info", "warning", "critical"].indexOf(e.severity) },
    ...(showDevice
      ? [
          {
            key: "device",
            header: "Device",
            cell: (e) => (e.device_id ? <DeviceLink id={e.device_id} /> : <span className="muted">Server</span>),
            sort: (e) => e.device_id ?? "",
          } satisfies Column<DeviceEvent>,
        ]
      : []),
    { key: "kind", header: "Event", primary: true, cell: (e) => words(e.kind), sort: (e) => e.kind },
    {
      key: "message",
      header: "Detail",
      cell: (e) => {
        const attrs = eventAttrs(e).filter(([k, v]) => v !== "" && k !== "at_ms");
        return (
          <div className="event-detail">
            {e.service && <span className="event-service">{e.service}</span>}
            <span>{e.message || (attrs.length === 0 && !e.service ? <span className="muted">None given</span> : null)}</span>
            {attrs.length > 0 && <span className="muted">{attrs.map(([k, v]) => attr(k, v)).join(", ")}</span>}
            {e.experiment_id && <Link to={`/lab/${encodeURIComponent(e.experiment_id)}`}>Lab run</Link>}
          </div>
        );
      },
    },
  ];
  return <DataTable caption={caption} columns={columns} rows={events} rowKey={(e) => e.id} empty={empty} initialSort={["at", "desc"]} />;
}
