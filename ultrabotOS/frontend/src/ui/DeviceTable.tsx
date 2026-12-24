import type { ReactNode } from "react";
import { servicesOf } from "../api/shapes";
import type { Device } from "../api/types";
import { bytes, ms, percent } from "../lib/format";
import { Link } from "../lib/router";
import { DataTable, type Column } from "./DataTable";
import { State } from "./Status";
import { ReservedTag, Time, Unknown, Val, Version, VirtualTag } from "./bits";

const HEALTH = ["failed", "degraded", "unknown", "healthy"];
const STATUS = ["offline", "never", "online"];

export function DeviceName({ d }: { d: Device }) {
  return (
    <span className="device-name">
      <Link to={`/devices/${encodeURIComponent(d.id)}`}>{d.id}</Link> {d.virtual && <VirtualTag />} {d.reserved_at && <ReservedTag reason={d.reserved_reason} />}
      {d.display_name && d.display_name !== d.id && <span className="muted">{d.display_name}</span>}
    </span>
  );
}

export function DeviceTable({ rows, empty, compact = false }: { rows: Device[]; empty: ReactNode; compact?: boolean }) {
  // Readings from a device that is not connected are its last ones, not current ones.
  const current = (d: Device, v: string) => (d.status === "online" ? <Val>{v}</Val> : <Unknown />);
  const columns: Column<Device>[] = [
    { key: "id", header: "Device", primary: true, cell: (d) => <DeviceName d={d} />, sort: (d) => d.id },
    { key: "health", header: "Health", cell: (d) => <State value={d.health} />, sort: (d) => HEALTH.indexOf(d.health) },
    { key: "status", header: "Connection", cell: (d) => <State value={d.status} />, sort: (d) => STATUS.indexOf(d.status) },
    { key: "version", header: "Version", cell: (d) => <Version v={d.current_version} />, sort: (d) => d.current_version || null },
    {
      key: "services",
      header: "Services healthy",
      cell: (d) => {
        const s = servicesOf(d);
        if (d.status !== "online" || s.length === 0) return <Unknown />;
        return `${s.filter((x) => x.state === "healthy").length} of ${s.length}`;
      },
    },
    { key: "rtt", header: "Round trip", numeric: true, cell: (d) => current(d, ms(d.rtt_ms)), sort: (d) => (d.status === "online" ? d.rtt_ms : null) },
    ...(compact
      ? []
      : ([
          { key: "group", header: "Group", cell: (d) => d.group || <span className="muted">None</span>, sort: (d) => d.group || null },
          { key: "cpu", header: "CPU", numeric: true, cell: (d) => current(d, percent(d.telemetry?.cpu_percent)), sort: (d) => d.telemetry?.cpu_percent ?? null },
          { key: "mem", header: "Memory", numeric: true, cell: (d) => current(d, bytes(d.telemetry?.mem_used_bytes)), sort: (d) => d.telemetry?.mem_used_bytes ?? null },
        ] satisfies Column<Device>[])),
    { key: "seen", header: "Last seen", cell: (d) => <Time at={d.last_seen_at} relative />, sort: (d) => (d.last_seen_at ? Date.parse(d.last_seen_at) : null) },
  ];
  return <DataTable caption="Devices" columns={columns} rows={rows} rowKey={(d) => d.id} empty={empty} initialSort={compact ? ["health", "asc"] : ["id", "asc"]} />;
}
