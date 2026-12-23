import { query, type Items } from "../api/shapes";
import { useQuery } from "../api/store";
import type { Device, DeviceEvent, FleetMetrics } from "../api/types";
import { useNow } from "../lib/clock";
import { availability, commandKind, coverage, ms, num, words } from "../lib/format";
import { faultLabel } from "../lib/faults";
import { Link, useParam } from "../lib/router";
import { Alerts } from "../ui/Alerts";
import { DataTable } from "../ui/DataTable";
import { DeviceLink } from "../ui/DeviceLink";
import { EventTable } from "../ui/EventTable";
import { LineChart } from "../ui/LineChart";
import { labelOf, State } from "../ui/Status";
import { RANGE_OPTIONS, RANGES, TelemetryCharts } from "../ui/Telemetry";
import { Facts, Loaded, PageHead, Section, Select, Time, Val, VirtualTag } from "../ui/bits";

const EVENT_KINDS = [
  "service.exited", "service.unhealthy", "service.restarting", "service.recovered", "service.failed", "service.started", "service.stopped",
  "fault.injected", "fault.cleared", "deploy.phase", "agent.started", "agent.reconnected", "sensor.disconnected", "sensor.reconnected",
];

export function Observability() {
  const [param, setRange] = useParam("range", "1h");
  const range = param in RANGES ? param : "1h";
  const [device, setDevice] = useParam("device");
  const [kind, setKind] = useParam("kind");
  const [severity, setSeverity] = useParam("severity");
  const devices = useQuery<Items<Device>>("/devices").data?.items ?? [];
  const metrics = useQuery<FleetMetrics>(`/metrics/fleet?range=${range}`, 15_000);
  const events = useQuery<Items<DeviceEvent>>(`/events${query({ device, kind, severity, limit: 100 })}`);
  const chosen = devices.find((d) => d.id === device);

  return (
    <>
      <PageHead title="Observability" />
      <Section title="Alerts firing now">
        <Alerts />
      </Section>
      <div className="filters">
        <Select label="Period for the charts" value={range} onChange={setRange} options={RANGE_OPTIONS} />
        <Select label="Device" value={device} onChange={setDevice} options={[["", "Whole fleet"], ...devices.map((d): [string, string] => [d.id, d.virtual ? `${d.id} (virtual)` : d.id])]} />
      </div>
      {device && (
        <Section title={<>Telemetry of {device} {chosen?.virtual && <VirtualTag />}</>}>
          <TelemetryCharts deviceId={device} range={range} />
        </Section>
      )}
      <Section title="Fleet" note={device ? "These charts always cover the whole fleet." : undefined}>
        <Loaded query={metrics} what="fleet metrics">
          {(m) => <Fleet m={m} range={range} />}
        </Loaded>
      </Section>
      <Section
        title="Events"
        tools={
          <>
            <Select label="Event" value={kind} onChange={setKind} options={[["", "Any event"], ...EVENT_KINDS.map((k): [string, string] => [k, words(k)])]} />
            <Select label="Severity" value={severity} onChange={setSeverity} options={[["", "Any severity"], ...["info", "warning", "critical"].map((s): [string, string] => [s, labelOf(s)])]} />
          </>
        }
      >
        <Loaded query={events} what="events">
          {(d) => <EventTable events={d.items ?? []} caption="Fleet events" empty="No event matches." />}
        </Loaded>
      </Section>
    </>
  );
}

function Fleet({ m, range }: { m: FleetMetrics; range: string }) {
  const now = useNow();
  const to = Math.floor(now / 5000) * 5000 + 5000;
  const domain: [number, number] = [to - (RANGES[range]?.[1] ?? 3_600_000), to];
  const avail = m.availability ?? [];
  const rtt = m.rtt ?? [];
  const recoveries = [...(m.recovery_timeline ?? [])].sort((a, b) => a.at.localeCompare(b.at));
  const latency = m.command_latency;
  return (
    <>
      <div className="charts">
        <LineChart
          title={`Availability, ${availability(m.availability_pct)} over this period`}
          tags={coverage(m.availability_measured_pct) && <span className="muted">{coverage(m.availability_measured_pct)}</span>}
          times={avail.map((p) => Date.parse(p.at))}
          domain={domain}
          max={100}
          format={(v) => (Number.isInteger(v) ? `${v}%` : availability(v))}
          series={[{ name: "Available", slot: 1, values: avail.map((p) => p.pct) }]}
        />
        <LineChart
          title="Round trip to devices"
          times={rtt.map((p) => Date.parse(p.at))}
          domain={domain}
          format={ms}
          series={[
            { name: "Median", slot: 1, values: rtt.map((p) => p.p50_ms) },
            { name: "95th percentile", slot: 2, values: rtt.map((p) => p.p95_ms) },
          ]}
        />
        <LineChart
          title="Recovery time of each lab run"
          mark="stem"
          times={recoveries.map((p) => Date.parse(p.at))}
          domain={domain}
          format={ms}
          series={[{ name: "Recovered in", slot: 1, values: recoveries.map((p) => p.recovery_ms) }]}
        />
      </div>
      <div className="pair">
        <div>
          <h3>Command latency</h3>
          <Facts
            items={[
              ["Commands measured", num(latency?.count)],
              ["Median", <Val key="a">{ms(latency?.p50_ms)}</Val>],
              ["95th percentile", <Val key="b">{ms(latency?.p95_ms)}</Val>],
            ]}
          />
          <DataTable
            caption="Command latency by kind"
            rows={latency?.by_kind ?? []}
            rowKey={(k) => k.kind}
            empty="No command finished in this period."
            columns={[
              { key: "kind", header: "Command", primary: true, cell: (k) => commandKind(k.kind), sort: (k) => k.kind },
              { key: "count", header: "Count", numeric: true, cell: (k) => num(k.count), sort: (k) => k.count },
              { key: "p50", header: "Median", numeric: true, cell: (k) => <Val>{ms(k.p50_ms)}</Val>, sort: (k) => k.p50_ms },
              { key: "p95", header: "95th percentile", numeric: true, cell: (k) => <Val>{ms(k.p95_ms)}</Val>, sort: (k) => k.p95_ms },
            ]}
          />
        </div>
        <div>
          <h3>Deployment durations</h3>
          <DataTable
            caption="Deployment durations"
            rows={m.deployment_durations ?? []}
            rowKey={(d) => d.id}
            empty="No deployment finished in this period."
            initialSort={["at", "desc"]}
            columns={[
              { key: "v", header: "Release", primary: true, cell: (d) => <Link to={`/deployments/${encodeURIComponent(d.id)}`}>{d.version}</Link>, sort: (d) => d.version },
              { key: "s", header: "Result", cell: (d) => <State value={d.state} />, sort: (d) => d.state },
              { key: "d", header: "Duration", numeric: true, cell: (d) => <Val>{ms(d.duration_ms)}</Val>, sort: (d) => d.duration_ms },
              { key: "at", header: "Finished", cell: (d) => <Time at={d.finished_at} />, sort: (d) => Date.parse(d.finished_at) },
            ]}
          />
        </div>
      </div>
      <h3>Recovery timeline</h3>
      <DataTable
        caption="Recovery timeline"
        rows={recoveries}
        rowKey={(r) => r.experiment_id}
        empty="No lab run in this period."
        initialSort={["at", "desc"]}
        columns={[
          { key: "at", header: "Time", cell: (r) => <Time at={r.at} />, sort: (r) => Date.parse(r.at) },
          { key: "kind", header: "Fault", primary: true, cell: (r) => <Link to={`/lab/${encodeURIComponent(r.experiment_id)}`}>{faultLabel(r.kind)}</Link>, sort: (r) => r.kind },
          { key: "device", header: "Device", cell: (r) => (r.device_id ? <DeviceLink id={r.device_id} /> : "Fleet server"), sort: (r) => r.device_id ?? "" },
          { key: "state", header: "Result", cell: (r) => <State value={r.state} />, sort: (r) => r.state },
          { key: "d", header: "Detected in", numeric: true, cell: (r) => <Val>{ms(r.detection_ms)}</Val>, sort: (r) => r.detection_ms },
          { key: "r", header: "Recovered in", numeric: true, cell: (r) => <Val>{ms(r.recovery_ms)}</Val>, sort: (r) => r.recovery_ms },
        ]}
      />
    </>
  );
}
