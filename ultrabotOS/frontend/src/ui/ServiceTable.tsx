import { useState } from "react";
import type { Device, ServiceStatus } from "../api/types";
import { bytes, num, percent } from "../lib/format";
import { Link } from "../lib/router";
import { useCan } from "../lib/session";
import { DataTable, type Column } from "./DataTable";
import { DeviceName } from "./DeviceTable";
import { ServiceActions, ServiceConfirm, type ServiceAsk } from "./ServiceActions";
import { State } from "./Status";
import { Time, Unknown, Val } from "./bits";

export interface ServiceRow {
  device: Device;
  service: ServiceStatus;
}

const ORDER = ["failed", "unhealthy", "backoff", "stopped", "unknown", "waiting", "starting", "stopping", "healthy"];

export function exitText(s: ServiceStatus): string | null {
  if (s.last_exit_signal) return `Signal ${s.last_exit_signal}`;
  // A service that never exited reports code 0 and no restarts.
  if (s.last_exit_code === null || s.last_exit_code === undefined || (s.last_exit_code === 0 && !s.restarts)) return null;
  return `Code ${s.last_exit_code}`;
}

export const servicePath = (r: ServiceRow) => `/services/${encodeURIComponent(r.device.id)}/${encodeURIComponent(r.service.name)}`;

export function ServiceTable({ rows, empty, showDevice }: { rows: ServiceRow[]; empty: string; showDevice: boolean }) {
  const can = useCan("operator");
  const [ask, setAsk] = useState<ServiceAsk | null>(null);
  const online = (r: ServiceRow, v: string) => (r.device.status === "online" ? <Val>{v}</Val> : <Unknown />);
  const columns: Column<ServiceRow>[] = [
    {
      key: "name",
      header: "Service",
      primary: true,
      cell: (r) => (
        <>
          <Link to={servicePath(r)}>{r.service.name}</Link>
          {r.service.critical && <span className="tag">Critical</span>}
        </>
      ),
      sort: (r) => r.service.name,
    },
    ...(showDevice ? [{ key: "device", header: "Device", cell: (r) => <DeviceName d={r.device} />, sort: (r) => r.device.id } satisfies Column<ServiceRow>] : []),
    {
      key: "state",
      header: "State",
      cell: (r) =>
        r.device.status === "online" ? (
          <>
            <State value={r.service.state} />
            {r.service.detail && <span className="cell-note">{r.service.detail}</span>}
          </>
        ) : (
          <>
            <State value="unknown" />
            <span className="cell-note">Device offline, last reported {r.service.state}</span>
          </>
        ),
      sort: (r) => (r.device.status === "online" ? ORDER.indexOf(r.service.state) : ORDER.indexOf("unknown")),
    },
    { key: "since", header: "In state since", cell: (r) => <Time at={r.service.since} />, sort: (r) => (r.service.since ? Date.parse(r.service.since) : null) },
    { key: "restarts", header: "Restarts", numeric: true, cell: (r) => <Val>{num(r.service.restarts)}</Val>, sort: (r) => r.service.restarts },
    { key: "exit", header: "Last exit", cell: (r) => exitText(r.service) ?? <span className="muted">None</span> },
    { key: "cpu", header: "CPU", numeric: true, cell: (r) => online(r, percent(r.service.cpu_percent)), sort: (r) => r.service.cpu_percent },
    { key: "rss", header: "Memory", numeric: true, cell: (r) => online(r, bytes(r.service.rss_bytes)), sort: (r) => r.service.rss_bytes },
    ...(can ? [{ key: "actions", header: "Actions", bare: true, cell: (r) => <ServiceActions device={r.device} service={r.service} onAsk={setAsk} /> } satisfies Column<ServiceRow>] : []),
  ];
  // The device may have gone offline since the question was asked.
  const now = ask && rows.find((r) => r.device.id === ask.device.id);
  return (
    <>
      <DataTable caption="Services" columns={columns} rows={rows} rowKey={(r) => `${r.device.id}/${r.service.name}`} empty={empty} initialSort={showDevice ? ["state", "asc"] : ["name", "asc"]} />
      {ask && <ServiceConfirm ask={{ ...ask, device: now?.device ?? ask.device }} onClose={() => setAsk(null)} />}
    </>
  );
}
