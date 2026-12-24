import { useState } from "react";
import { post } from "../api/client";
import { query, servicesOf, type Items } from "../api/shapes";
import { refetch, useQuery } from "../api/store";
import type { Device, DeviceEvent, Experiment, ExperimentKind, LabSummary, Rate, Spread } from "../api/types";
import { availability, ms, num, percent, plural, UNKNOWN } from "../lib/format";
import { FAULTS, faultLabel, KINDS, magnitudeText } from "../lib/faults";
import { Link, useSearch } from "../lib/router";
import { useCan } from "../lib/session";
import { DataTable, type Column } from "../ui/DataTable";
import { ConfirmDialog } from "../ui/Dialog";
import { DeviceLink } from "../ui/DeviceLink";
import { EventTable } from "../ui/EventTable";
import { State } from "../ui/Status";
import { ExperimentTrack } from "../ui/Tracks";
import { Button, Facts, Field, Loaded, Notice, PageHead, RoleNote, Section, Select, Time, Unknown, Val, VirtualTag } from "../ui/bits";

const runPath = (id: string) => `/lab/${encodeURIComponent(id)}`;

export function Lab() {
  const runs = useQuery<Items<Experiment>>("/experiments");
  const summary = useQuery<LabSummary>("/experiments/summary");
  const can = useCan("operator");
  const [picked, setPicked] = useState<string[]>([]);
  const items = runs.data?.items ?? [];
  const active = items.filter((x) => x.state === "running");
  return (
    <>
      <PageHead title="Reliability lab" lead="Break one thing on a virtual robot and measure how it recovers." />
      <RoleNote need="operator" to="run and abort experiments" />
      {active.map((x) => (
        <Notice key={x.id} tone="active" title={<>{faultLabel(x.kind)} is running{x.device_id && <> on <DeviceLink id={x.device_id} plain /></>}</>}>
          Started <Time at={x.started_at} />. <Link to={runPath(x.id)}>Watch this run</Link>
        </Notice>
      ))}
      {can && <Configure />}
      <Section
        title="Runs"
        tools={
          picked.length >= 2 ? (
            <Link className="button button-primary" to={`/lab/compare?runs=${picked.map(encodeURIComponent).join(",")}`}>
              Compare {picked.length} runs
            </Link>
          ) : (
            <span className="muted">Tick two or more runs to compare them.</span>
          )
        }
      >
        <Loaded query={runs} what="runs">
          {() => (
            <RunTable rows={items} picked={picked} onPick={(id, on) => setPicked((p) => (on ? [...p, id] : p.filter((x) => x !== id)))} />
          )}
        </Loaded>
      </Section>
      <Section title="Summary by fault" note="Across every run the server has kept. Detection counts from the fault. Recovery counts from its detection, or from the end of a fault that lasts a set time, such as a lost network or a server interruption. Aborted runs are left out of every time.">
        <Loaded query={summary} what="the summary">
          {(s) => <Summary s={s} />}
        </Loaded>
      </Section>
    </>
  );
}

function RunTable({ rows, picked, onPick }: { rows: Experiment[]; picked: string[]; onPick: (id: string, on: boolean) => void }) {
  const columns: Column<Experiment>[] = [
    {
      key: "pick",
      header: "Compare",
      bare: true,
      cell: (x) => (
        <input
          type="checkbox"
          aria-label={`Compare ${faultLabel(x.kind)} on ${x.device_id || "the server"}, ${x.id}`}
          checked={picked.includes(x.id)}
          onChange={(e) => onPick(x.id, e.target.checked)}
        />
      ),
    },
    { key: "kind", header: "Fault", primary: true, cell: (x) => <Link to={runPath(x.id)}>{faultLabel(x.kind)}</Link>, sort: (x) => faultLabel(x.kind) },
    { key: "device", header: "Device", cell: (x) => <Where x={x} />, sort: (x) => x.device_id ?? "" },
    { key: "state", header: "Result", cell: (x) => <State value={x.state} />, sort: (x) => x.state },
    { key: "detect", header: "Detected in", numeric: true, cell: (x) => <Val>{ms(x.detection_ms)}</Val>, sort: (x) => x.detection_ms },
    { key: "recover", header: "Recovered in", numeric: true, cell: (x) => <Val>{ms(x.recovery_ms)}</Val>, sort: (x) => x.recovery_ms },
    { key: "avail", header: "Availability", numeric: true, cell: (x) => <Val>{availability(x.availability_pct)}</Val>, sort: (x) => x.availability_pct },
    { key: "at", header: "Started", cell: (x) => <Time at={x.started_at} />, sort: (x) => Date.parse(x.started_at) },
  ];
  return <DataTable caption="Experiment runs" columns={columns} rows={rows} rowKey={(x) => x.id} empty="No experiment has been run yet." initialSort={["at", "desc"]} />;
}

function Where({ x }: { x: Experiment }) {
  if (!x.device_id) return <>Fleet server</>;
  return (
    <>
      <DeviceLink id={x.device_id} />
      {x.service && <span className="cell-note">{x.service}</span>}
    </>
  );
}

/** An emptied field is no number, not the default and not 0. */
const typed = (text: string | null, fallback: number | undefined) => (text === null ? Number(fallback) : text.trim() === "" ? NaN : Number(text));

function Configure() {
  const q = useQuery<Items<Device>>("/devices");
  const [kind, setKind] = useState<ExperimentKind>("process_kill");
  const [device, setDevice] = useState("");
  const [service, setService] = useState("");
  const [seconds, setSeconds] = useState<string | null>(null); // null: not touched, the default counts
  const [size, setSize] = useState<string | null>(null);
  const [ask, setAsk] = useState(false);
  const [started, setStarted] = useState<Experiment | null>(null);

  const spec = FAULTS[kind];
  const all = q.data?.items ?? [];
  const usable = all.filter((d) => d.virtual && d.status === "online");
  const target = usable.find((d) => d.id === device);
  const names = target ? servicesOf(target).map((s) => s.name) : [];
  const chosen = names.includes(service) ? service : "";
  const secs = typed(seconds, spec.timed?.default);
  const mag = typed(size, spec.magnitude?.default);
  const secsError = spec.timed && !(secs >= spec.timed.min && secs <= spec.timed.max) ? `Enter ${spec.timed.min} to ${spec.timed.max} seconds.` : undefined;
  const magError =
    spec.magnitude && !(Number.isInteger(mag) && mag >= spec.magnitude.min && mag <= spec.magnitude.max)
      ? `Enter a whole number from ${spec.magnitude.min} to ${num(spec.magnitude.max)}.`
      : undefined;
  const ready = (spec.fleetwide || target) && (!spec.service || chosen) && !secsError && !magError;

  return (
    <Section title="Set up an experiment">
      <form
        className="lab-form"
        onSubmit={(e) => {
          e.preventDefault();
          if (ready) setAsk(true);
        }}
      >
        <fieldset className="fault-list">
          <legend>Fault</legend>
          {KINDS.map((k) => (
            <label key={k} className="check">
              <input
                type="radio"
                name="kind"
                checked={k === kind}
                onChange={() => {
                  setKind(k);
                  setSeconds(null);
                  setSize(null);
                }}
              />
              <span>{FAULTS[k].label}</span>
            </label>
          ))}
        </fieldset>
        <div className="lab-settings">
          <p>
            <strong>{spec.does}</strong>
          </p>
          <p>Expected: {spec.expects}</p>
          {!spec.fleetwide && <Loaded query={q} what="devices">
            {() =>
              usable.length === 0 ? (
                <Notice tone="off">No virtual device is online. Experiments never run on physical robots.</Notice>
              ) : (
                <Field label="Virtual device" hint={all.length > usable.length ? `${plural(all.length - usable.length, "device")} not listed: physical or offline.` : undefined}>
                  {(ids) => (
                    <select {...ids} value={device} onChange={(e) => setDevice(e.target.value)} required>
                      <option value="">Choose a device</option>
                      {usable.map((d) => (
                        <option key={d.id} value={d.id}>
                          {d.id} (virtual)
                        </option>
                      ))}
                    </select>
                  )}
                </Field>
              )
            }
          </Loaded>}
          {spec.service && <Select label="Service" value={chosen} onChange={setService} options={[["", target ? "Choose a service" : "Choose a device first"], ...names.map((n): [string, string] => [n, n])]} />}
          {spec.timed && (
            <Field label="Fault lasts, seconds" error={secsError}>
              {(ids) => <input {...ids} type="number" min={spec.timed?.min} max={spec.timed?.max} value={seconds ?? String(spec.timed?.default)} onChange={(e) => setSeconds(e.target.value)} />}
            </Field>
          )}
          {spec.magnitude && (
            <Field label={`${spec.magnitude.label}, ${spec.magnitude.unit}`} error={magError}>
              {(ids) => <input {...ids} type="number" min={spec.magnitude?.min} max={spec.magnitude?.max} value={size ?? String(spec.magnitude?.default)} onChange={(e) => setSize(e.target.value)} />}
            </Field>
          )}
          <Button kind="primary" type="submit" disabled={!ready}>
            Review experiment
          </Button>
          {started && (
            <p role="status">
              Experiment started on {started.device_id ? <DeviceLink id={started.device_id} plain /> : "the server"}. <Link to={runPath(started.id)}>Watch this run</Link>
            </p>
          )}
        </div>
      </form>
      {ask && ready && (
        <ConfirmDialog
          title={spec.fleetwide ? "Interrupt the fleet server?" : `${spec.label} on ${device}?`}
          action={spec.fleetwide ? "Interrupt the server" : `Run on ${device}`}
          busyLabel="Starting"
          onConfirm={async () => {
            const x = await post<Experiment>("/experiments", {
              kind,
              ...(spec.fleetwide ? {} : { device_id: device }),
              ...(spec.service ? { service: chosen } : {}),
              ...(spec.timed ? { duration_ms: Math.round(secs * 1000) } : {}),
              ...(spec.magnitude ? { magnitude: mag } : {}),
            });
            setStarted(x);
            void refetch("/experiments");
          }}
          onClose={() => setAsk(false)}
        >
          {!spec.fleetwide && (
            <p>
              <strong>{device}</strong> <VirtualTag /> {spec.service && <>service {chosen}</>}
            </p>
          )}
          <p>{spec.does}</p>
          {spec.fleetwide && <p>Every device loses its server for {ms(secs * 1000)}. This dashboard will show no connection until the server returns.</p>}
          <Facts items={[...(spec.timed ? [["Lasts", ms(secs * 1000)] as [string, string]] : []), ...(spec.magnitude ? [[spec.magnitude.label, `${num(mag)} ${spec.magnitude.unit}`] as [string, string]] : []), ["Expected", spec.expects]]} />
        </ConfirmDialog>
      )}
    </Section>
  );
}

const spread = (s: Spread | null, k: keyof Spread) => <Val>{ms(s?.[k])}</Val>;

function rate(r: Rate | undefined): string {
  if (!r || r.success_rate === null || r.success_rate === undefined) return UNKNOWN;
  return `${percent(r.success_rate * 100)} of ${num(r.total)}`;
}

function Summary({ s }: { s: LabSummary }) {
  return (
    <>
      <Facts
        items={[
          ["Mean time to recover", <Val key="m">{ms(s.mttr_ms)}</Val>],
          ["Runs in that mean", num(s.mttr_runs)],
          ["Runs that never recovered", num(s.unrecovered)],
          ["Deployments that succeeded", <Val key="d">{rate(s.deployments)}</Val>],
          ["Rollbacks that succeeded", <Val key="r">{rate(s.rollbacks)}</Val>],
          ["Commands that succeeded", <Val key="c">{rate(s.commands)}</Val>],
        ]}
      />
      <DataTable
        caption="Summary by fault"
        dense
        rows={(s.kinds ?? []).filter((k) => k.runs > 0)}
        rowKey={(k) => k.kind}
        empty="No finished run to summarise yet."
        columns={[
          { key: "kind", header: "Fault", primary: true, cell: (k) => faultLabel(k.kind), sort: (k) => faultLabel(k.kind) },
          { key: "runs", header: "Runs", numeric: true, cell: (k) => num(k.runs), sort: (k) => k.runs },
          { key: "passed", header: "Passed", numeric: true, cell: (k) => num(k.passed), sort: (k) => k.passed },
          { key: "failed", header: "Failed", numeric: true, cell: (k) => num(k.failed), sort: (k) => k.failed },
          { key: "d50", header: "Detection p50", numeric: true, cell: (k) => spread(k.detection, "p50_ms"), sort: (k) => k.detection?.p50_ms ?? null },
          { key: "d95", header: "Detection p95", numeric: true, cell: (k) => spread(k.detection, "p95_ms"), sort: (k) => k.detection?.p95_ms ?? null },
          { key: "dmax", header: "Detection max", numeric: true, cell: (k) => spread(k.detection, "max_ms") },
          { key: "r50", header: "Recovery p50", numeric: true, cell: (k) => spread(k.recovery, "p50_ms"), sort: (k) => k.recovery?.p50_ms ?? null },
          { key: "r95", header: "Recovery p95", numeric: true, cell: (k) => spread(k.recovery, "p95_ms"), sort: (k) => k.recovery?.p95_ms ?? null },
          { key: "rmax", header: "Recovery max", numeric: true, cell: (k) => spread(k.recovery, "max_ms") },
          { key: "mttr", header: "Mean to recover", numeric: true, cell: (k) => <Val>{ms(k.mttr_ms)}</Val>, sort: (k) => k.mttr_ms },
          { key: "mn", header: "Runs in mean", numeric: true, cell: (k) => num(k.mttr_runs), sort: (k) => k.mttr_runs },
          { key: "never", header: "Never recovered", numeric: true, cell: (k) => num(k.unrecovered), sort: (k) => k.unrecovered },
        ]}
      />
    </>
  );
}

export function ExperimentPage({ id }: { id: string }) {
  const q = useQuery<Experiment>(`/experiments/${encodeURIComponent(id)}`);
  const can = useCan("operator");
  const [ask, setAsk] = useState(false);
  const x = q.data;
  return (
    <>
      <PageHead
        title={x ? faultLabel(x.kind) : "Experiment"}
        lead={x && <State value={x.state} />}
        tools={
          can &&
          x?.state === "running" && (
            <Button kind="danger" onClick={() => setAsk(true)}>
              Abort
            </Button>
          )
        }
      />
      <RoleNote need="operator" to="abort experiments" />
      <Loaded query={q} what="this run">
        {(run) => <Run x={run} />}
      </Loaded>
      {ask && x && (
        <ConfirmDialog
          title={`Abort this experiment on ${x.device_id || "the server"}?`}
          action="Abort experiment"
          busyLabel="Aborting"
          onConfirm={async () => {
            await post(`/experiments/${encodeURIComponent(id)}/abort`);
            await refetch(`/experiments/${encodeURIComponent(id)}`);
          }}
          onClose={() => setAsk(false)}
        >
          <p>The device ends the fault. The run counts as aborted, not as passed or failed.</p>
        </ConfirmDialog>
      )}
    </>
  );
}

function Run({ x }: { x: Experiment }) {
  const evidence = x.evidence ?? [];
  const from = Date.parse(x.started_at) - 5000;
  const events = useQuery<Items<DeviceEvent>>(
    `/events${query({ device: x.device_id || undefined, limit: 500, before: x.finished_at ? new Date(Date.parse(x.finished_at) + 60_000).toISOString() : undefined })}`,
  );
  return (
    <>
      <Facts
        items={[
          ["Device", <Where key="w" x={x} />],
          ...(FAULTS[x.kind]?.timed ? [["Lasts", ms(x.duration_ms)] as [string, string]] : []),
          ...(FAULTS[x.kind]?.magnitude ? [["Strength", magnitudeText(x.kind, x.magnitude)] as [string, string]] : []),
          ["Expected", x.expected || FAULTS[x.kind]?.expects || <Unknown key="e" />],
          ["Outcome", x.outcome || <Unknown key="o">{x.state === "running" ? "Still running" : "None recorded"}</Unknown>],
          ["Availability between fault and recovery", <Val key="a">{availability(x.availability_pct)}</Val>],
          ...(x.created_by ? [["Started by", x.created_by] as [string, string]] : []),
          ...(x.deployment_id ? [["Deployment used", <Link key="d" to={`/deployments/${encodeURIComponent(x.deployment_id)}`}>Open deployment</Link>] as [string, React.ReactNode]] : []),
        ]}
      />
      <Section title="What was observed" note="Only moments that the device or server recorded appear here.">
        <ExperimentTrack run={x} />
      </Section>
      <Section title="Evidence" note={x.state === "failed" && evidence.length === 0 ? "No event proves the fault and the recovery, so this run failed." : undefined}>
        <Loaded query={events} what="events">
          {(d) => {
            const related = (d.items ?? []).filter((e) => evidence.includes(e.id) || (e.experiment_id === x.id && Date.parse(e.at) >= from));
            const missing = evidence.filter((id) => !related.some((e) => e.id === id)).length;
            return (
              <>
                <EventTable events={related} caption="Evidence events" empty={x.state === "running" ? "No event linked to this run yet." : "No event is linked to this run."} />
                {missing > 0 && <p className="muted">{plural(missing, "evidence event")} older than the events loaded here.</p>}
              </>
            );
          }}
        </Loaded>
      </Section>
    </>
  );
}

export function ComparePage() {
  const ids = (useSearch().get("runs") ?? "").split(",").filter(Boolean);
  const q = useQuery<Items<Experiment>>("/experiments");
  return (
    <>
      <PageHead title="Compare runs" lead={<Link to="/lab">All runs</Link>} />
      <Loaded query={q} what="runs">
        {(d) => {
          const runs = ids.map((id) => (d.items ?? []).find((x) => x.id === id)).filter((x): x is Experiment => x !== undefined);
          if (runs.length < 2) return <p className="empty">Choose at least two runs in the reliability lab.</p>;
          const mixed = new Set(runs.map((r) => r.kind)).size > 1;
          const rows: [string, (x: Experiment) => React.ReactNode][] = [
            ["Result", (x) => <State value={x.state} />],
            ["Device", (x) => <Where x={x} />],
            ["Started", (x) => <Time at={x.started_at} />],
            ["Lasts", (x) => (FAULTS[x.kind]?.timed ? ms(x.duration_ms) : "Not timed")],
            ["Strength", (x) => magnitudeText(x.kind, x.magnitude)],
            ["Detected in", (x) => <Val>{ms(x.detection_ms)}</Val>],
            ["Recovered in", (x) => <Val>{ms(x.recovery_ms)}</Val>],
            ["Availability between fault and recovery", (x) => <Val>{availability(x.availability_pct)}</Val>],
            ["Outcome", (x) => x.outcome || <Unknown>None recorded</Unknown>],
          ];
          return (
            <>
              {mixed && <Notice tone="off">These runs used different faults, so their times are not like for like.</Notice>}
              {runs.length < ids.length && <Notice tone="warn">{plural(ids.length - runs.length, "run")} not found among the latest runs.</Notice>}
              {/* eslint-disable-next-line jsx-a11y/no-noninteractive-tabindex */}
              <div className="table-scroll compare" tabIndex={0} role="group" aria-label="Runs side by side">
                <table>
                  <thead>
                    <tr>
                      <th scope="col">Measure</th>
                      {runs.map((x) => (
                        <th key={x.id} scope="col">
                          <Link to={runPath(x.id)}>{faultLabel(x.kind)}</Link>
                        </th>
                      ))}
                    </tr>
                  </thead>
                  <tbody>
                    {rows.map(([label, cell]) => (
                      <tr key={label}>
                        <th scope="row">{label}</th>
                        {runs.map((x) => (
                          <td key={x.id}>{cell(x)}</td>
                        ))}
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            </>
          );
        }}
      </Loaded>
    </>
  );
}
