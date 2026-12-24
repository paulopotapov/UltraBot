import { useState, type FormEvent } from "react";
import { post } from "../api/client";
import type { Items } from "../api/shapes";
import { refetch, useQuery } from "../api/store";
import type { Deployment, Device, Group, Release } from "../api/types";
import { useNow } from "../lib/clock";
import { compareVersions, plural, when } from "../lib/format";
import { Link, navigate, useSearch } from "../lib/router";
import { useCan } from "../lib/session";
import { ConfirmDialog } from "../ui/Dialog";
import { DeviceName } from "../ui/DeviceTable";
import { DataTable } from "../ui/DataTable";
import { State } from "../ui/Status";
import { Button, Field, Loaded, Notice, PageHead, RoleNote, Section, Select, Version, VirtualTag } from "../ui/bits";
import { deploymentPath } from "./Deployments";

export function NewDeployment() {
  const can = useCan("operator");
  const releases = useQuery<Items<Release>>("/releases");
  const devices = useQuery<Items<Device>>("/devices");
  return (
    <>
      <PageHead title="New deployment" lead={<Link to="/deployments">All deployments</Link>} />
      <RoleNote need="operator" to="create deployments" />
      {can && (
        <Loaded query={releases} what="releases">
          {(r) => (
            <Loaded query={devices} what="devices">
              {(d) => <Form releases={r.items ?? []} devices={d.items ?? []} />}
            </Loaded>
          )}
        </Loaded>
      )}
    </>
  );
}

const NUMBERS = {
  canary: ["Canary devices", "Updated first. The rest wait until these are healthy.", 1, 1000],
  concurrency: ["Devices at a time", "Size of each following wave.", 1, 1000],
  failures: ["Failures allowed", "One more than this stops the rollout, quarantines the release and rolls devices back.", 0, 1000],
  health: ["Healthy within, seconds", "A device rolls itself back when a critical service takes longer.", 1, 600],
  soak: ["Wait between waves, seconds", "How long a wave has to stay healthy.", 0, 3600],
  retries: ["Retries per device", "", 0, 5],
} as const;
type NumberKey = keyof typeof NUMBERS;

/** Mirrors the documented wave rule: canary first, then groups of `concurrency`. */
export function planWaves(count: number, canary: number, concurrency: number): number[] {
  const out: number[] = [];
  let left = count;
  if (canary > 0 && left > 0) {
    out.push(Math.min(canary, left));
    left -= Math.min(canary, left);
  }
  while (left > 0 && concurrency > 0) {
    out.push(Math.min(concurrency, left));
    left -= Math.min(concurrency, left);
  }
  return out;
}

function Form({ releases, devices: known }: { releases: Release[]; devices: Device[] }) {
  // The server leaves these out of a fleet or group deployment and refuses them by name.
  const enrolled = known.filter((d) => !d.revoked_at && d.enrolled_at);
  const devices = enrolled.filter((d) => !d.reserved_at);
  const reserved = enrolled.filter((d) => d.reserved_at);
  const groups = useQuery<Items<Group>>("/groups").data?.items ?? [];
  const usable = releases.filter((r) => r.status === "available").sort((a, b) => compareVersions(b.version, a.version));
  const asked = useSearch().get("version");
  const [version, setVersion] = useState(asked && usable.some((r) => r.version === asked) ? asked : "");
  const [mode, setMode] = useState<"all" | "group" | "pick">("pick");
  const [group, setGroup] = useState("");
  const [picked, setPicked] = useState<Set<string>>(new Set());
  const [strategy, setStrategy] = useState<"canary" | "rolling">("canary");
  const [n, setN] = useState<Record<NumberKey, string>>({ canary: "1", concurrency: "2", failures: "0", health: "30", soak: "5", retries: "0" });
  const [later, setLater] = useState(false);
  const [at, setAt] = useState("");
  const [force, setForce] = useState(false);
  const [ask, setAsk] = useState(false);
  const now = useNow();

  if (usable.length === 0) {
    return (
      <Notice tone="off" title="No release can be deployed">
        {releases.length === 0 ? "None has been uploaded yet." : "Every stored release is quarantined."} <Link to="/releases">Go to releases</Link>
      </Notice>
    );
  }

  const targets = devices.filter((d) => (mode === "all" ? true : mode === "group" ? group !== "" && d.group === group : picked.has(d.id)));
  const errors: Partial<Record<NumberKey, string>> = {};
  for (const k of Object.keys(NUMBERS) as NumberKey[]) {
    const [, , min, max] = NUMBERS[k];
    const v = Number(n[k]);
    if (n[k].trim() === "" || !Number.isInteger(v) || v < min || v > max) errors[k] = `Enter a whole number from ${min} to ${max}.`;
  }
  const start = later && at ? new Date(at) : null;
  const timeError = later && (!start || Number.isNaN(start.getTime()) || start.getTime() <= now) ? "Choose a time in the future." : undefined;
  const same = targets.filter((d) => d.current_version === version);
  const offline = targets.filter((d) => d.status !== "online");
  const waves = planWaves(targets.length, strategy === "canary" ? Number(n.canary) : 0, Number(n.concurrency));
  const keys = (Object.keys(NUMBERS) as NumberKey[]).filter((k) => k !== "canary" || strategy === "canary");
  const ready = version !== "" && targets.length > 0 && keys.every((k) => !errors[k]) && !timeError;

  const create = async () => {
    const d = await post<Deployment>("/deployments", {
      version,
      strategy,
      ...(mode === "all" ? { all: true } : mode === "group" ? { group } : { device_ids: targets.map((x) => x.id) }),
      ...(strategy === "canary" ? { canary_count: Number(n.canary) } : {}),
      concurrency: Number(n.concurrency),
      max_failures: Number(n.failures),
      health_timeout_ms: Number(n.health) * 1000,
      soak_ms: Number(n.soak) * 1000,
      max_retries: Number(n.retries),
      ...(start ? { scheduled_at: start.toISOString() } : {}),
      ...(force ? { force: true } : {}),
    });
    void refetch("/deployments");
    navigate(deploymentPath(d.id));
  };

  return (
    <form
      className="wide-form"
      onSubmit={(e: FormEvent) => {
        e.preventDefault();
        if (ready) setAsk(true);
      }}
    >
      <Section title="Release">
        <Select label="Version" value={version} onChange={setVersion} options={[["", "Choose a version"], ...usable.map((r): [string, string] => [r.version, r.manifest.notes ? `${r.version}, ${r.manifest.notes}` : r.version])]} />
        {usable.find((r) => r.version === version)?.manifest.notes.startsWith("lab:") && (
          <Notice tone="warn">This release was built to fail in the reliability lab. Its services are expected not to work.</Notice>
        )}
        {releases.length > usable.length && <p className="hint">{plural(releases.length - usable.length, "quarantined release")} not listed.</p>}
      </Section>
      <Section title="Devices">
        <fieldset className="choices">
          <legend className="sr-only">Which devices</legend>
          {(
            [
              ["pick", "Chosen devices"],
              ["group", "One group"],
              ["all", `The whole fleet, ${plural(devices.length, "device")}`],
            ] as const
          ).map(([v, label]) => (
            <label key={v} className="check">
              <input type="radio" name="mode" checked={mode === v} onChange={() => setMode(v)} />
              <span>{label}</span>
            </label>
          ))}
        </fieldset>
        {mode === "group" && <Select label="Group" value={group} onChange={setGroup} options={[["", "Choose a group"], ...groups.map((g): [string, string] => [g.name, g.name])]} />}
        {mode === "pick" && (
          <DataTable
            caption="Choose devices"
            rows={devices}
            rowKey={(d) => d.id}
            empty="No device is enrolled."
            initialSort={["id", "asc"]}
            columns={[
              {
                key: "pick",
                header: "Include",
                bare: true,
                cell: (d) => (
                  <input
                    type="checkbox"
                    aria-label={`Include ${d.id}`}
                    checked={picked.has(d.id)}
                    onChange={(e) => {
                      const next = new Set(picked);
                      if (e.target.checked) next.add(d.id);
                      else next.delete(d.id);
                      setPicked(next);
                    }}
                  />
                ),
              },
              { key: "id", header: "Device", primary: true, cell: (d) => <DeviceName d={d} />, sort: (d) => d.id },
              { key: "status", header: "Connection", cell: (d) => <State value={d.status} />, sort: (d) => d.status },
              { key: "health", header: "Health", cell: (d) => <State value={d.health} />, sort: (d) => d.health },
              { key: "version", header: "Current version", cell: (d) => <Version v={d.current_version} />, sort: (d) => d.current_version || null },
              { key: "group", header: "Group", cell: (d) => d.group || <span className="muted">None</span>, sort: (d) => d.group || null },
            ]}
          />
        )}
        {reserved.length > 0 && (
          <Notice tone="off">
            {plural(reserved.length, "reserved device")} left out: {reserved.map((d) => `${d.id} (${d.reserved_reason})`).join(", ")}.
          </Notice>
        )}
        {targets.length > 0 && same.length > 0 && !force && (
          <Notice tone="warn">
            {plural(same.length, "chosen device")} already on {version}: {same.map((d) => d.id).join(", ")}. Turn on “Deploy again” below to reinstall there.
          </Notice>
        )}
        {offline.length > 0 && <Notice tone="warn">{offline.map((d) => d.id).join(", ")} not connected. A device that stays offline when its turn comes is skipped.</Notice>}
      </Section>
      <Section title="Rollout">
        <fieldset className="choices">
          <legend className="sr-only">Strategy</legend>
          <label className="check">
            <input type="radio" name="strategy" checked={strategy === "canary"} onChange={() => setStrategy("canary")} />
            <span>
              Canary
              <span className="hint">A few devices first, then the rest in waves.</span>
            </span>
          </label>
          <label className="check">
            <input type="radio" name="strategy" checked={strategy === "rolling"} onChange={() => setStrategy("rolling")} />
            <span>
              Rolling
              <span className="hint">Waves of equal size from the start.</span>
            </span>
          </label>
        </fieldset>
        <div className="number-grid">
          {keys.map((k) => {
            const [label, hint, min, max] = NUMBERS[k];
            return (
              <Field key={k} label={label} hint={hint} error={errors[k]}>
                {(ids) => <input {...ids} type="number" min={min} max={max} value={n[k]} onChange={(e) => setN({ ...n, [k]: e.target.value })} />}
              </Field>
            );
          })}
        </div>
        <label className="check">
          <input type="checkbox" checked={force} onChange={(e) => setForce(e.target.checked)} />
          <span>
            Deploy again to devices already on this version
            <span className="hint">Also skips the server’s compatibility check. The device still makes its own.</span>
          </span>
        </label>
      </Section>
      <Section title="Start">
        <fieldset className="choices">
          <legend className="sr-only">When to start</legend>
          <label className="check">
            <input type="radio" name="when" checked={!later} onChange={() => setLater(false)} />
            <span>As soon as it is created</span>
          </label>
          <label className="check">
            <input type="radio" name="when" checked={later} onChange={() => setLater(true)} />
            <span>At a set time</span>
          </label>
        </fieldset>
        {later && (
          <Field label="Start time" hint={`Your time zone, ${Intl.DateTimeFormat().resolvedOptions().timeZone}.`} error={at ? timeError : undefined}>
            {(ids) => <input {...ids} type="datetime-local" value={at} onChange={(e) => setAt(e.target.value)} />}
          </Field>
        )}
      </Section>
      <div className="form-end">
        <p role="status">
          {version === ""
            ? "Choose a version."
            : targets.length === 0
            ? "Choose at least one device."
            : `${version} to ${plural(targets.length, "device")} in ${plural(waves.length, "wave")}${waves.length > 0 && waves.length <= 8 ? `: ${waves.join(", then ")}` : ""}.`}
        </p>
        <Button kind="primary" type="submit" disabled={!ready}>
          Review deployment
        </Button>
      </div>
      {ask && (
        <ConfirmDialog
          title={`Deploy ${version} to ${plural(targets.length, "device")}?`}
          action={start ? "Schedule deployment" : "Start deployment"}
          busyLabel="Creating"
          danger={false}
          onConfirm={create}
          onClose={() => setAsk(false)}
        >
          <ul className="target-names">
            {targets.map((d) => (
              <li key={d.id}>
                {d.id} {d.virtual && <VirtualTag />} <span className="muted">from {d.current_version || "no version"}</span>
              </li>
            ))}
          </ul>
          <p>Services on each device restart when it switches version. {start ? `Starts ${when(start.getTime())}.` : "Starts immediately."}</p>
        </ConfirmDialog>
      )}
    </form>
  );
}
