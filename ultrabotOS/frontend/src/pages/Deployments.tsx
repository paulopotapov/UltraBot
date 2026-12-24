import { useState } from "react";
import { post } from "../api/client";
import type { Items } from "../api/shapes";
import { patch, refetch, useQuery } from "../api/store";
import type { Deployment, DeploymentTarget, TargetState } from "../api/types";
import { useNow } from "../lib/clock";
import { between, bytes, ms, num, parseTime, plural, shortId } from "../lib/format";
import { Link, useParam } from "../lib/router";
import { useCan } from "../lib/session";
import { DataTable } from "../ui/DataTable";
import { ConfirmDialog } from "../ui/Dialog";
import { DeviceLink } from "../ui/DeviceLink";
import { labelOf, State } from "../ui/Status";
import { PhaseTrack } from "../ui/Tracks";
import { Button, ErrorNotice, Facts, Loaded, Notice, PageHead, RoleNote, Section, Select, Time, Unknown, useAction } from "../ui/bits";

const DONE: TargetState[] = ["succeeded", "rejected", "rolled_back", "failed", "skipped"];
export const deploymentPath = (id: string) => `/deployments/${encodeURIComponent(id)}`;
const targetsOf = (d: Deployment) => d.targets ?? [];
const countOf = (d: Deployment, ...s: TargetState[]) => targetsOf(d).filter((t) => s.includes(t.state)).length;

/** How the server marks a device that needed no update. */
const ALREADY_THERE = "already runs this version";

/** The devices that a retry runs again. One that already had the version was left out on purpose. */
const retried = (d: Deployment) =>
  targetsOf(d).filter((t) => ["failed", "rejected", "rolled_back"].includes(t.state) || (t.state === "skipped" && t.message !== ALREADY_THERE));

export function progressText(d: Deployment): string {
  const total = targetsOf(d).length;
  const bad = countOf(d, "failed", "rejected", "rolled_back");
  return `${countOf(d, "succeeded")} of ${num(total)} updated${bad ? `, ${bad} not` : ""}`;
}

export function DeploymentTable({ rows, empty }: { rows: Deployment[]; empty: string }) {
  return (
    <DataTable
      caption="Deployments"
      rows={rows}
      rowKey={(d) => d.id}
      empty={empty}
      initialSort={["created", "desc"]}
      columns={[
        {
          key: "id",
          header: "Deployment",
          primary: true,
          cell: (d) => (
            <>
              <Link to={deploymentPath(d.id)}>
                {d.version} <span className="muted">{shortId(d.id)}</span>
              </Link>
              {d.experiment_id && <span className="tag">Lab</span>}
            </>
          ),
          sort: (d) => d.version,
        },
        {
          key: "state",
          header: "State",
          cell: (d) => (
            <>
              <State value={d.state} />
              {d.state_reason && <span className="cell-note">{d.state_reason}</span>}
            </>
          ),
          sort: (d) => d.state,
        },
        { key: "progress", header: "Devices", cell: progressText },
        { key: "strategy", header: "Strategy", cell: (d) => (d.strategy === "canary" ? "Canary" : "Rolling"), sort: (d) => d.strategy },
        { key: "by", header: "Created by", cell: (d) => d.created_by, sort: (d) => d.created_by },
        { key: "created", header: "Created", cell: (d) => <Time at={d.created_at} />, sort: (d) => Date.parse(d.created_at) },
        {
          key: "took",
          header: "Duration",
          numeric: true,
          cell: (d) => {
            const t = between(d.started_at, d.finished_at);
            return t === null ? <span className="muted">{d.started_at ? "Not finished" : "Not started"}</span> : ms(t);
          },
          sort: (d) => between(d.started_at, d.finished_at),
        },
      ]}
    />
  );
}

export function Deployments() {
  const q = useQuery<Items<Deployment>>("/deployments");
  const [state, setState] = useParam("state");
  const can = useCan("operator");
  return (
    <>
      <PageHead
        title="Deployments"
        tools={
          can && (
            <Link className="button button-primary" to="/deployments/new">
              New deployment
            </Link>
          )
        }
      />
      <RoleNote need="operator" to="create and control deployments" />
      <div className="filters">
        <Select
          label="State"
          value={state}
          onChange={setState}
          options={[
            ["", "Any state"],
            ...["scheduled", "running", "paused", "succeeded", "failed", "cancelled", "rolling_back", "rolled_back"].map((s): [string, string] => [s, labelOf(s)]),
          ]}
        />
      </div>
      <Loaded query={q} what="deployments">
        {(d) => {
          const all = d.items ?? [];
          return (
            <DeploymentTable
              rows={all.filter((x) => !state || x.state === state)}
              empty={all.length === 0 ? "Nothing has been deployed yet." : "No recent deployment is in this state."}
            />
          );
        }}
      </Loaded>
    </>
  );
}

type Act = "pause" | "resume" | "cancel" | "rollback" | "retry";

/** Which controls make sense in each state. The server still has the last word. */
function actionsFor(d: Deployment): Act[] {
  // A lab deployment belongs to its experiment, so the server refuses to repeat it.
  const again: Act[] = !d.experiment_id && retried(d).length > 0 ? ["retry"] : [];
  const undo: Act[] = countOf(d, "succeeded") > 0 ? ["rollback"] : [];
  switch (d.state) {
    case "scheduled":
      return ["cancel"];
    case "running":
      return ["pause", "cancel", ...undo];
    case "paused":
      return ["resume", "cancel", ...undo];
    case "succeeded":
    case "failed":
    case "cancelled":
      return [...again, ...undo];
    case "rolled_back":
      return again;
    default:
      return [];
  }
}

const COPY: Record<Act, { label: string; busy: string; danger: boolean; text: (d: Deployment) => string }> = {
  pause: { label: "Pause", busy: "Pausing", danger: false, text: () => "Devices already updating finish. No further device starts until someone resumes the deployment." },
  resume: { label: "Resume", busy: "Resuming", danger: false, text: () => "The remaining devices continue in order." },
  cancel: { label: "Cancel deployment", busy: "Cancelling", danger: true, text: () => "Devices already updating finish. The others are skipped and keep their version." },
  rollback: {
    label: "Roll back",
    busy: "Starting rollback",
    danger: true,
    text: (d) => `${plural(countOf(d, "succeeded"), "updated device")} will return to the version each one ran before. Their services restart.`,
  },
  retry: {
    label: "Retry",
    busy: "Starting retry",
    danger: false,
    text: (d) => `${plural(countOf(d, "failed", "rejected", "rolled_back", "skipped"), "device")} that did not finish will try again.`,
  },
};

export function DeploymentPage({ id }: { id: string }) {
  const q = useQuery<Deployment>(deploymentPath(id));
  const can = useCan("operator");
  const [ask, setAsk] = useState<Act | null>(null);
  const act = useAction();
  const d = q.data;

  const run = async (a: Act) => {
    const next = await post<Deployment>(`${deploymentPath(id)}/${a}`);
    if (next) patch(deploymentPath(id), (old) => ({ ...(old as Deployment), ...next }));
    void refetch(deploymentPath(id));
    void refetch("/deployments");
  };

  return (
    <>
      <PageHead
        title={d ? `Deployment of ${d.version}` : "Deployment"}
        lead={d && <State value={d.state} />}
        tools={
          can &&
          d &&
          actionsFor(d).map((a) => (
            <Button key={a} kind={COPY[a].danger ? "danger" : "plain"} busy={act.busy} onClick={() => (a === "pause" || a === "resume" ? void act.run(() => run(a)) : setAsk(a))}>
              {COPY[a].label}
            </Button>
          ))
        }
      />
      <RoleNote need="operator" to="pause, cancel, roll back or retry this deployment" />
      {act.error !== null && <ErrorNotice error={act.error} title="The server refused" />}
      <Loaded query={q} what="this deployment">
        {(x) => <DeploymentBody d={x} />}
      </Loaded>
      {ask && d && (
        <ConfirmDialog
          title={`${COPY[ask].label === "Cancel deployment" ? "Cancel the deployment" : `${COPY[ask].label} the deployment`} of ${d.version}?`}
          action={COPY[ask].label}
          busyLabel={COPY[ask].busy}
          danger={COPY[ask].danger}
          onConfirm={() => run(ask)}
          onClose={() => setAsk(null)}
        >
          <p>{COPY[ask].text(d)}</p>
          <TargetNames d={d} action={ask} />
        </ConfirmDialog>
      )}
    </>
  );
}

function TargetNames({ d, action }: { d: Deployment; action: Act }) {
  const hit = action === "retry" ? retried(d) : targetsOf(d).filter((t) => (action === "rollback" ? t.state === "succeeded" : !DONE.includes(t.state)));
  if (hit.length === 0) return null;
  return (
    <ul className="target-names">
      {hit.map((t) => (
        <li key={t.device_id}>
          <DeviceLink id={t.device_id} plain />
          {action === "rollback" && <span className="muted">to {t.from_version || "no earlier version"}</span>}
        </li>
      ))}
    </ul>
  );
}

function DeploymentBody({ d }: { d: Deployment }) {
  const c = d.config ?? {};
  const bad = d.state === "failed" || d.state === "rolled_back" || d.state === "rolling_back";
  const waves = [...new Set(targetsOf(d).map((t) => t.wave))].sort((a, b) => a - b);
  return (
    <>
      {d.state_reason && (
        <Notice tone={bad ? "bad" : d.state === "paused" ? "warn" : "off"} title={bad ? "Why it stopped" : "Reason"}>
          {d.state_reason}
        </Notice>
      )}
      <Section
        title="Devices"
        note={`${progressText(d)}.`}
      >
        {waves.length === 0 && <p className="empty">This deployment has no target yet.</p>}
        {waves.map((w, i) => (
          <div className="wave" key={w}>
            <h3>
              {d.strategy === "canary" && i === 0 ? "Canary wave" : `Wave ${i + 1}`}
              {i > 0 && c.soak_ms !== undefined && c.soak_ms > 0 && <span className="muted"> starts after {ms(c.soak_ms)} of health in the wave before</span>}
            </h3>
            <DataTable<DeploymentTarget>
              caption={`Wave ${i + 1}`}
              rows={targetsOf(d).filter((t) => t.wave === w)}
              rowKey={(t) => t.device_id}
              empty=""
              columns={[
                {
                  key: "device",
                  header: "Device",
                  primary: true,
                  cell: (t) => (
                    <DeviceLink id={t.device_id} />
                  ),
                },
                { key: "progress", header: "Progress", cell: (t) => <Progress t={t} /> },
                { key: "from", header: "From", cell: (t) => t.from_version || <Unknown>None</Unknown> },
                { key: "tries", header: "Attempts", numeric: true, cell: (t) => num(t.attempts) },
                { key: "took", header: "Time taken", numeric: true, cell: (t) => <Took t={t} /> },
              ]}
            />
          </div>
        ))}
      </Section>
      <Section title="Settings">
        <Facts
          items={[
            ["Release", <Link key="r" to={`/releases/${encodeURIComponent(d.version)}`}>{d.version}</Link>],
            ["Strategy", d.strategy === "canary" ? `Canary, ${plural(c.canary_count ?? 1, "device")} first` : "Rolling"],
            ["At a time", plural(c.concurrency ?? 0, "device")],
            ["Failures allowed", num(c.max_failures)],
            ["Healthy within", ms(c.health_timeout_ms)],
            ["Wait between waves", ms(c.soak_ms)],
            ["Retries per device", num(c.max_retries)],
            ["Forced", c.force ? "Yes" : "No"],
            ["Created", <span key="c"><Time at={d.created_at} /> by {d.created_by}</span>],
            ...(d.scheduled_at ? [["Scheduled for", <Time key="s" at={d.scheduled_at} />] as [string, React.ReactNode]] : []),
            ["Started", d.started_at ? <Time key="st" at={d.started_at} /> : <Unknown key="st">Not started</Unknown>],
            ["Finished", d.finished_at ? <Time key="f" at={d.finished_at} /> : <Unknown key="f">Not finished</Unknown>],
            ["ID", <code key="id">{d.id}</code>],
          ]}
        />
      </Section>
    </>
  );
}

function Progress({ t }: { t: DeploymentTarget }) {
  const total = t.bytes_total ?? 0;
  const done = t.bytes_done ?? 0;
  return (
    <>
      <PhaseTrack target={t} />
      {t.state === "downloading" && total > 0 && (
        <span className="cell-note">
          <progress value={done} max={total} aria-label={`Download on ${t.device_id}`} /> {bytes(done)} of {bytes(total)}
        </span>
      )}
      {t.message && <span className="cell-note">{t.message}</span>}
    </>
  );
}

function Took({ t }: { t: DeploymentTarget }) {
  const done = between(t.started_at, t.finished_at);
  if (done !== null) return <>{ms(done)}</>;
  return t.started_at ? <Running from={t.started_at} /> : <Unknown>Not started</Unknown>;
}

function Running({ from }: { from: string }) {
  const now = useNow();
  return <>{ms(Math.max(0, Math.round((now - (parseTime(from) ?? now)) / 1000) * 1000))} so far</>;
}
