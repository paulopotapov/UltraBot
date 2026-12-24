import { useState } from "react";
import { download, get } from "../api/client";
import { query, type Items } from "../api/shapes";
import { useQuery } from "../api/store";
import type { AuditEntry } from "../api/types";
import { num, plural, words } from "../lib/format";
import { useParam } from "../lib/router";
import { useCan } from "../lib/session";
import { DataTable } from "../ui/DataTable";
import { StatusMark, type Tone } from "../ui/Status";
import { Button, ErrorNotice, Field, Loaded, PageHead, RoleNote, Section, Select, Time, useAction } from "../ui/bits";

const PAGE = 200;

export function Audit() {
  const can = useCan("operator");
  return (
    <>
      <PageHead title="Audit and reports" />
      <RoleNote need="operator" to="read the audit log and download reports" />
      {can && (
        <>
          <Reports />
          <Log />
        </>
      )}
    </>
  );
}

const REPORTS = [
  ["audit", "Audit log", "Who did what, to which target, and whether it was allowed."],
  ["deployments", "Deployments", "Every rollout with its result for each device."],
  ["experiments", "Experiments", "Every lab run with its measured times."],
  ["security", "Security", "Refused actions, sign-ins, keys, certificates and release signatures."],
] as const;

function Reports() {
  const act = useAction();
  const [now, setNow] = useState("");
  const [done, setDone] = useState("");
  const fetchReport = (kind: string, format: "csv" | "json") => {
    setNow(`${kind}.${format}`);
    setDone("");
    void act.run(async () => {
      const file = await download(`/reports/${kind}?format=${format}`, `ultrabotos-${kind}.${format}`);
      setDone(`Downloaded ${file.name}.${file.truncated ? " It is cut: the oldest rows are missing." : ""}`);
    });
  };
  return (
    <Section title="Reports">
      <ul className="reports">
        {REPORTS.map(([kind, title, text]) => (
          <li key={kind}>
            <div>
              <strong>{title}</strong>
              <span className="muted">{text}</span>
            </div>
            <div className="button-row">
              {(["csv", "json"] as const).map((f) => (
                <Button key={f} disabled={act.busy} aria-busy={act.busy && now === `${kind}.${f}`} onClick={() => fetchReport(kind, f)}>
                  {act.busy && now === `${kind}.${f}` ? "Preparing" : f.toUpperCase()}
                  <span className="sr-only"> of {title}</span>
                </Button>
              ))}
            </div>
          </li>
        ))}
      </ul>
      {act.error !== null && <ErrorNotice error={act.error} title={`${now} was not downloaded`} />}
      <p role="status" className="muted">
        {done}
      </p>
    </Section>
  );
}

const TONE: Record<string, Tone> = { success: "good", denied: "warn", refused: "warn", error: "bad" };

function Log() {
  const first = useQuery<Items<AuditEntry>>(`/audit${query({ limit: PAGE })}`);
  const [older, setOlder] = useState<AuditEntry[]>([]);
  const [end, setEnd] = useState(false);
  const act = useAction();
  const [text, setText] = useParam("q");
  const [actor, setActor] = useParam("actor");
  const [action, setAction] = useParam("action");
  const [outcome, setOutcome] = useParam("outcome");

  return (
    <Section title="Audit log">
      <Loaded query={first} what="the audit log">
        {(d) => {
          const key = (e: AuditEntry) => String(e.id ?? `${e.at}/${e.actor}/${e.action}/${e.target}`);
          const seen = new Map([...(d.items ?? []), ...older].map((e) => [key(e), e]));
          const all = [...seen.values()];
          const oldest = older.at(-1) ?? d.items?.at(-1); // the server sends the newest first
          const uniq = (f: (e: AuditEntry) => string) => [...new Set(all.map(f))].filter(Boolean).sort();
          const needle = text.trim().toLowerCase();
          const rows = all.filter(
            (e) =>
              (!actor || e.actor === actor) &&
              (!action || e.action === action) &&
              (!outcome || e.outcome === outcome) &&
              (!needle || [e.target, e.actor, e.action, e.remote_ip, detail(e)].join(" ").toLowerCase().includes(needle)),
          );
          const more = !end && (d.items ?? []).length >= PAGE;
          return (
            <>
              <div className="filters">
                <Field label="Find">{(ids) => <input {...ids} type="search" value={text} placeholder="Target, address or detail" onChange={(e) => setText(e.target.value)} />}</Field>
                <Select label="User" value={actor} onChange={setActor} options={[["", "Any user"], ...uniq((e) => e.actor).map((x): [string, string] => [x, x])]} />
                <Select label="Action" value={action} onChange={setAction} options={[["", "Any action"], ...uniq((e) => e.action).map((x): [string, string] => [x, words(x)])]} />
                <Select label="Outcome" value={outcome} onChange={setOutcome} options={[["", "Any outcome"], ...uniq((e) => e.outcome).map((x): [string, string] => [x, words(x)])]} />
              </div>
              <p className="count" role="status">
                {rows.length === all.length ? `Latest ${plural(all.length, "entry", "entries")}` : `${num(rows.length)} of the latest ${plural(all.length, "entry", "entries")}`}
              </p>
              <DataTable
                caption="Audit log"
                rows={rows}
                rowKey={key}
                empty={all.length === 0 ? "Nothing has been recorded yet." : "No loaded entry matches these filters."}
                initialSort={["at", "desc"]}
                columns={[
                  { key: "at", header: "Time", cell: (e) => <Time at={e.at} />, sort: (e) => Date.parse(e.at) },
                  { key: "actor", header: "User", cell: (e) => <>{e.actor || <span className="muted">Not signed in</span>} {e.role && e.role !== e.actor && <span className="muted">{e.role}</span>}</>, sort: (e) => e.actor },
                  { key: "action", header: "Action", primary: true, cell: (e) => words(e.action), sort: (e) => e.action },
                  { key: "target", header: "Target", cell: (e) => <span className="wrap-any">{e.target || <span className="muted">None</span>}</span>, sort: (e) => e.target },
                  { key: "outcome", header: "Outcome", cell: (e) => <StatusMark tone={TONE[e.outcome] ?? "unknown"}>{words(e.outcome)}</StatusMark>, sort: (e) => e.outcome },
                  { key: "ip", header: "Address", cell: (e) => e.remote_ip || <span className="muted">Unknown</span>, sort: (e) => e.remote_ip },
                  { key: "detail", header: "Detail", cell: (e) => <span className="wrap-any">{detail(e) || <span className="muted">None</span>}</span> },
                ]}
              />
              {act.error !== null && <ErrorNotice error={act.error} title="Older entries not loaded" />}
              {more && oldest && (
                <Button
                  busy={act.busy}
                  onClick={() =>
                    void act.run(async () => {
                      const next = (await get<Items<AuditEntry>>(`/audit${query({ limit: PAGE, before: oldest.at, before_id: oldest.id })}`)).items ?? [];
                      // Keep everything already shown: the first page moves on as new entries arrive.
                      setOlder([...all, ...next]);
                      if (next.length < PAGE) setEnd(true);
                    })
                  }
                >
                  {act.busy ? "Loading" : "Load older entries"}
                </Button>
              )}
            </>
          );
        }}
      </Loaded>
    </Section>
  );
}

function detail(e: AuditEntry): string {
  const d = e.detail;
  if (d === null || d === undefined) return "";
  if (typeof d !== "object") return String(d);
  return Object.entries(d)
    .filter(([, v]) => v !== null && v !== "")
    .map(([k, v]) => `${words(k)}: ${typeof v === "object" ? JSON.stringify(v) : String(v)}`)
    .join(", ");
}
