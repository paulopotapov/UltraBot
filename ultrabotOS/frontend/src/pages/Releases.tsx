import { useState } from "react";
import { post, upload } from "../api/client";
import { query, type Items } from "../api/shapes";
import { refetch, useQuery } from "../api/store";
import type { Deployment, Device, FieldChange, Manifest, ManifestService, Release, ReleaseDiff, VerifyResult } from "../api/types";
import { bytes, compareVersions, ms, num, plural, words } from "../lib/format";
import { Link, navigate, useParam } from "../lib/router";
import { useCan } from "../lib/session";
import { DataTable } from "../ui/DataTable";
import { ConfirmDialog, Dialog } from "../ui/Dialog";
import { State, StatusMark } from "../ui/Status";
import { Button, Code, ErrorNotice, Facts, Field, Loaded, Notice, PageHead, RoleNote, Section, Select, Time, useAction } from "../ui/bits";
import { DeploymentTable } from "./Deployments";

const newest = (a: Release, b: Release) => compareVersions(b.version, a.version);
const releasePath = (v: string) => `/releases/${encodeURIComponent(v)}`;

export function Signature({ valid }: { valid: boolean | null | undefined }) {
  if (valid === true) return <StatusMark tone="good">Valid</StatusMark>;
  if (valid === false) return <StatusMark tone="bad">Not valid</StatusMark>;
  return <StatusMark tone="unknown">Not checked</StatusMark>;
}

export function Releases() {
  const q = useQuery<Items<Release>>("/releases");
  const [open, setOpen] = useState(false);
  const admin = useCan("admin");
  return (
    <>
      <PageHead
        title="Releases"
        tools={
          <>
            {(q.data?.items ?? []).length > 1 && (
              <Link className="button button-plain" to="/releases/compare">
                Compare releases
              </Link>
            )}
            {admin && (
              <Button kind="primary" onClick={() => setOpen(true)}>
                Upload a release
              </Button>
            )}
          </>
        }
      />
      <RoleNote need="admin" to="upload, quarantine and release versions" />
      <Loaded query={q} what="releases">
        {(d) => (
          <DataTable
            caption="Releases"
            rows={d.items ?? []}
            rowKey={(r) => r.version}
            initialSort={["version", "desc"]}
            empty={admin ? "No release has been uploaded yet. Upload a signed release to begin." : "No release has been uploaded yet."}
            columns={[
              { key: "version", header: "Version", primary: true, cell: (r) => <Link to={releasePath(r.version)}>{r.version}</Link>, sort: (r) => r.version },
              {
                key: "status",
                header: "Status",
                cell: (r) => (
                  <>
                    <State value={r.status} />
                    {r.quarantine_reason && <span className="cell-note">{r.quarantine_reason}</span>}
                  </>
                ),
                sort: (r) => r.status,
              },
              { key: "sig", header: "Signature", cell: (r) => <Signature valid={r.signature_valid} /> },
              { key: "services", header: "Services", numeric: true, cell: (r) => num(r.manifest?.services?.length) },
              { key: "size", header: "Size", numeric: true, cell: (r) => bytes(r.size), sort: (r) => r.size },
              { key: "notes", header: "Notes", cell: (r) => r.manifest?.notes || <span className="muted">None</span> },
              { key: "by", header: "Uploaded by", cell: (r) => r.uploaded_by, sort: (r) => r.uploaded_by },
              { key: "at", header: "Uploaded", cell: (r) => <Time at={r.uploaded_at} />, sort: (r) => Date.parse(r.uploaded_at) },
            ]}
          />
        )}
      </Loaded>
      {open && <Upload onClose={() => setOpen(false)} />}
    </>
  );
}

const REFUSALS: Record<string, string> = {
  signature_invalid: "The signature does not match the manifest",
  checksum_mismatch: "The artifact is not the one the manifest describes",
  manifest_invalid: "The manifest is not valid",
  unknown_key: "The server does not trust the signing key",
  version_exists: "This version already exists",
};

function Upload({ onClose }: { onClose: () => void }) {
  const [files, setFiles] = useState<{ manifest?: File; signature?: File; artifact?: File }>({});
  const [preview, setPreview] = useState<{ manifest?: Manifest; error?: string }>({});
  const [sent, setSent] = useState<[number, number] | null>(null);
  const act = useAction();
  const { manifest, signature, artifact } = files;
  const code = (act.error as { code?: string } | null)?.code ?? "";

  const pickManifest = async (f: File | undefined) => {
    setFiles((x) => ({ ...x, manifest: f }));
    setPreview({});
    if (!f) return;
    try {
      setPreview({ manifest: JSON.parse(await f.text()) as Manifest });
    } catch {
      setPreview({ error: "This file is not JSON, so it cannot be a release manifest." });
    }
  };
  const sizeOff = artifact && preview.manifest?.artifact && artifact.size !== preview.manifest.artifact.size;

  return (
    <Dialog title="Upload a release" onClose={() => !act.busy && onClose()}>
      <form
        onSubmit={(e) => {
          e.preventDefault();
          if (!manifest || !signature || !artifact) return;
          const form = new FormData();
          form.append("manifest", manifest);
          form.append("signature", signature);
          form.append("artifact", artifact);
          void act.run(async () => {
            setSent([0, 0]);
            try {
              const r = await upload<Release>("/releases", form, (a, b) => setSent([a, b]));
              void refetch("/releases");
              onClose();
              navigate(releasePath(r.version));
            } finally {
              setSent(null);
            }
          });
        }}
      >
        <p>Use the three files that <Code>ubosctl pack</Code> writes. The server checks the signature and checksum before it stores anything.</p>
        <Field label="Manifest" hint="manifest.json" error={preview.error}>
          {(ids) => <input {...ids} type="file" accept=".json,application/json" required onChange={(e) => void pickManifest(e.target.files?.[0])} />}
        </Field>
        <Field label="Signature" hint="manifest.sig">
          {(ids) => <input {...ids} type="file" required onChange={(e) => setFiles((x) => ({ ...x, signature: e.target.files?.[0] }))} />}
        </Field>
        <Field
          label="Artifact"
          hint="artifact.tar.gz, at most 64 MiB"
          error={artifact && artifact.size > 64 * 1024 * 1024 ? "This file is larger than 64 MiB." : sizeOff ? "The size differs from the one in the manifest, so the server will refuse it." : undefined}
        >
          {(ids) => <input {...ids} type="file" accept=".gz,.tgz,application/gzip" required onChange={(e) => setFiles((x) => ({ ...x, artifact: e.target.files?.[0] }))} />}
        </Field>
        {preview.manifest && (
          <p>
            The manifest describes <strong>{preview.manifest.name} {preview.manifest.version}</strong> with {plural(preview.manifest.services?.length ?? 0, "service")}.
          </p>
        )}
        {sent && (
          <div role="status">
            {sent[1] > 0 && sent[0] < sent[1] ? (
              <>
                Sent {bytes(sent[0])} of {bytes(sent[1])}
                <progress value={sent[0]} max={sent[1]} aria-label="Upload" />
              </>
            ) : (
              "Waiting for the server to check the files"
            )}
          </div>
        )}
        {act.error !== null && <ErrorNotice error={act.error} title={REFUSALS[code] ?? "Release not stored"} />}
        <div className="dialog-actions">
          <Button onClick={onClose} disabled={act.busy}>
            Cancel
          </Button>
          <Button kind="primary" type="submit" busy={act.busy} disabled={!manifest || !signature || !artifact || preview.error !== undefined}>
            {act.busy ? "Uploading" : "Upload release"}
          </Button>
        </div>
      </form>
    </Dialog>
  );
}

export function ReleasePage({ version }: { version: string }) {
  const q = useQuery<Release>(releasePath(version));
  const admin = useCan("admin");
  const operator = useCan("operator");
  const [ask, setAsk] = useState<"quarantine" | "release" | null>(null);
  const [reason, setReason] = useState("");
  const [checked, setChecked] = useState<VerifyResult | null>(null);
  const act = useAction();
  const r = q.data;
  const refresh = () => Promise.all([refetch(releasePath(version)), refetch("/releases")]);

  return (
    <>
      <PageHead
        title={`Release ${version}`}
        lead={r && <State value={r.status} />}
        tools={
          r && (
            <>
              <Button
                busy={act.busy}
                onClick={() =>
                  void act.run(async () => {
                    setChecked(null);
                    setChecked(await post<VerifyResult>(`${releasePath(version)}/verify`));
                    void refetch(releasePath(version));
                  })
                }
              >
                {act.busy ? "Verifying" : "Verify signature now"}
              </Button>
              {operator && r.status === "available" && (
                <Link className="button button-primary" to={`/deployments/new?version=${encodeURIComponent(version)}`}>
                  Deploy this release
                </Link>
              )}
              {admin && r.status === "available" && (
                <Button kind="danger" onClick={() => setAsk("quarantine")}>
                  Quarantine
                </Button>
              )}
              {admin && r.status === "quarantined" && <Button onClick={() => setAsk("release")}>End quarantine</Button>}
            </>
          )
        }
      />
      <RoleNote need="admin" to="quarantine this release or end its quarantine" />
      {act.error !== null && <ErrorNotice error={act.error} title="Not verified" />}
      {checked && (
        <Notice
          tone={checked.signature_valid && checked.checksum_valid && checked.manifest_valid ? "good" : "bad"}
          title={checked.signature_valid && checked.checksum_valid && checked.manifest_valid ? "The stored files are intact" : "The stored files failed verification"}
        >
          Signature {checked.signature_valid ? "valid" : "not valid"}, checksum {checked.checksum_valid ? "matches" : "does not match"}, manifest{" "}
          {checked.manifest_valid ? "valid" : "not valid"}. Checked <Time at={checked.verified_at} />. {checked.message}
        </Notice>
      )}
      <Loaded query={q} what="this release">
        {(rel) => <ReleaseBody r={rel} />}
      </Loaded>
      {ask === "quarantine" && (
        <ConfirmDialog
          title={`Quarantine release ${version}?`}
          action={`Quarantine ${version}`}
          busyLabel="Quarantining"
          onConfirm={async () => {
            if (!reason.trim()) throw new Error("Enter a reason first. It is kept in the audit log.");
            await post(`${releasePath(version)}/quarantine`, { reason: reason.trim() });
            await refresh();
          }}
          onClose={() => setAsk(null)}
        >
          <p>No new deployment can use it until an admin ends the quarantine. Devices already running it keep running it.</p>
          <Field label="Reason">{(ids) => <input {...ids} value={reason} onChange={(e) => setReason(e.target.value)} maxLength={300} />}</Field>
        </ConfirmDialog>
      )}
      {ask === "release" && (
        <ConfirmDialog
          title={`End the quarantine of release ${version}?`}
          action={`End quarantine of ${version}`}
          busyLabel="Ending quarantine"
          onConfirm={async () => {
            await post(`${releasePath(version)}/release`);
            await refresh();
          }}
          onClose={() => setAsk(null)}
        >
          <p>Operators will be able to deploy it again.</p>
          {r?.quarantine_reason && <p>It was quarantined because: {r.quarantine_reason}</p>}
        </ConfirmDialog>
      )}
    </>
  );
}

function ReleaseBody({ r }: { r: Release }) {
  const m = r.manifest;
  const deployments = useQuery<Items<Deployment>>("/deployments");
  const devices = useQuery<Items<Device>>("/devices");
  const on = (devices.data?.items ?? []).filter((d) => d.current_version === r.version && !d.revoked_at);
  return (
    <>
      {r.status === "quarantined" && (
        <Notice tone="bad" title="This release is quarantined">
          {r.quarantine_reason || "No reason was recorded."}
        </Notice>
      )}
      <Facts
        items={[
          ["Signature at last check", <Signature key="s" valid={r.signature_valid} />],
          ["Signing key", <Code key="k">{r.key_id}</Code>],
          ["Artifact SHA-256", <Code key="h">{r.sha256}</Code>],
          ["Size", bytes(r.size)],
          ["Architecture", m.arch],
          ["Profiles", m.profiles.join(", ")],
          ["Needs agent", `${m.min_agent_version} or newer`],
          ["Built", <Time key="b" at={m.created_at} />],
          ["Uploaded", <span key="u"><Time at={r.uploaded_at} /> by {r.uploaded_by}</span>],
          ["Running on", devices.data ? plural(on.length, "device") : "Unknown"],
          ["Notes", m.notes || "None"],
        ]}
      />
      <Section title="Services in this release">
        <DataTable<ManifestService>
          caption="Services in this release"
          rows={m.services}
          rowKey={(s) => s.name}
          empty="The manifest lists no service."
          columns={[
            { key: "name", header: "Service", primary: true, cell: (s) => <>{s.name}{s.critical && <span className="tag">Critical</span>}</> },
            { key: "dep", header: "Depends on", cell: (s) => s.depends_on?.join(", ") || <span className="muted">Nothing</span> },
            { key: "exec", header: "Runs", cell: (s) => <Code>{[s.exec, ...(s.args ?? [])].join(" ")}</Code> },
            { key: "health", header: "Health check", cell: (s) => `Every ${ms(s.health.interval_ms)}, restart after ${plural(s.health.failures, "failure")}` },
            { key: "restart", header: "Restart budget", cell: (s) => `${s.restart.max_restarts} in ${ms(s.restart.window_ms)}` },
            { key: "mem", header: "Memory limit", numeric: true, cell: (s) => `${num(s.limits.memory_mb)} MiB` },
          ]}
        />
      </Section>
      <Section title="Deployment history">
        <Loaded query={deployments} what="deployments">
          {(d) => <DeploymentTable rows={(d.items ?? []).filter((x) => x.version === r.version)} empty="No recent deployment used this release." />}
        </Loaded>
      </Section>
    </>
  );
}

function show(v: unknown): string {
  if (v === null || v === undefined || v === "") return "Not set";
  if (Array.isArray(v)) return v.length ? v.map(show).join(", ") : "None";
  return typeof v === "object" ? JSON.stringify(v) : String(v);
}

export function ReleaseCompare() {
  const list = useQuery<Items<Release>>("/releases");
  const all = [...(list.data?.items ?? [])].sort(newest);
  const [a, setA] = useParam("a");
  const [b, setB] = useParam("b");
  const left = a || all[1]?.version || "";
  const right = b || all[0]?.version || "";
  const q = useQuery<ReleaseDiff>(left && right && left !== right ? `/releases/compare${query({ a: left, b: right })}` : null);
  const options = all.map((r): [string, string] => [r.version, r.status === "quarantined" ? `${r.version}, quarantined` : r.version]);
  return (
    <>
      <PageHead title="Compare releases" lead={<Link to="/releases">All releases</Link>} />
      <Loaded query={list} what="releases">
        {() =>
          all.length < 2 ? (
            <p className="empty">Two releases are needed for a comparison.</p>
          ) : (
            <>
              <div className="filters">
                <Select label="From" value={left} onChange={setA} options={options} />
                <Select label="To" value={right} onChange={setB} options={options} />
              </div>
              {left === right ? <p className="empty">Choose two different versions.</p> : <Loaded query={q} what="the comparison">{(d) => <Diff d={d} />}</Loaded>}
            </>
          )
        }
      </Loaded>
    </>
  );
}

/** Splits a changed object such as "health" into the settings inside it that differ. */
function flatten(f: FieldChange, prefix = ""): FieldChange[] {
  const obj = (v: unknown): v is Record<string, unknown> => typeof v === "object" && v !== null && !Array.isArray(v);
  const name = prefix + f.field;
  if (!obj(f.a) || !obj(f.b)) return [{ ...f, field: name }];
  const { a, b } = f;
  return [...new Set([...Object.keys(a), ...Object.keys(b)])]
    .filter((k) => JSON.stringify(a[k]) !== JSON.stringify(b[k]))
    .flatMap((k) => flatten({ field: k, a: a[k], b: b[k] }, `${name} `));
}

function Diff({ d }: { d: ReleaseDiff }) {
  const added = d.services.added ?? [];
  const removed = d.services.removed ?? [];
  const changed = d.services.changed ?? [];
  const rows = [
    ...(d.fields ?? []).flatMap((f) => flatten(f)).map((f) => ({ ...f, where: "Release" })),
    ...changed.flatMap((s) => s.fields.flatMap((f) => flatten(f)).map((f): FieldChange & { where: string } => ({ ...f, where: s.name }))),
  ];
  return (
    <>
      <Facts
        items={[
          ["Artifact", d.same_artifact ? "Identical" : "Different"],
          ["Size change", d.size_delta === 0 ? "None" : `${bytes(Math.abs(d.size_delta))} ${d.size_delta > 0 ? "larger" : "smaller"}`],
          ["Services added", added.join(", ") || "None"],
          ["Services removed", removed.join(", ") || "None"],
        ]}
      />
      <Section title="Changed values">
        <DataTable
          caption={`Changes from ${d.a} to ${d.b}`}
          rows={rows}
          rowKey={(r) => `${r.where}/${r.field}`}
          empty="The manifests describe the same configuration."
          columns={[
            { key: "where", header: "Part", cell: (r) => r.where, sort: (r) => r.where },
            { key: "field", header: "Setting", primary: true, cell: (r) => words(r.field), sort: (r) => r.field },
            { key: "a", header: d.a, cell: (r) => <span className="wrap-any">{show(r.a)}</span> },
            { key: "b", header: d.b, cell: (r) => <span className="wrap-any">{show(r.b)}</span> },
          ]}
        />
      </Section>
    </>
  );
}

