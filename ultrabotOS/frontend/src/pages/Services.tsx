import { useState } from "react";
import { isDone, sendCommand, useLastCommand } from "../api/commands";
import { commandLines, query, servicesOf, type Items } from "../api/shapes";
import { useQuery } from "../api/store";
import type { Device, DeviceEvent, Release, ServiceStatus } from "../api/types";
import { bytes, ms, num, percent, plural } from "../lib/format";
import { Link, useParam } from "../lib/router";
import { useCan } from "../lib/session";
import { CommandLine } from "../ui/CommandLine";
import { EventTable } from "../ui/EventTable";
import { ServiceActions, ServiceConfirm, type ServiceAsk } from "../ui/ServiceActions";
import { exitText, ServiceTable } from "../ui/ServiceTable";
import { State } from "../ui/Status";
import { Button, ErrorNotice, Facts, Field, Loaded, Notice, PageHead, RoleNote, Section, Select, Time, Unknown, useAction, Val, Version, VirtualTag } from "../ui/bits";

export function Services() {
  const q = useQuery<Items<Device>>("/devices");
  const [name, setName] = useParam("service");
  const [device, setDevice] = useParam("device");
  const [state, setState] = useParam("state");
  return (
    <>
      <PageHead title="Services" />
      <RoleNote need="operator" to="start, stop and restart services" />
      <Loaded query={q} what="services">
        {(d) => {
          const devices = d.items ?? [];
          const all = devices.flatMap((x) => servicesOf(x).map((service) => ({ device: x, service })));
          const names = [...new Set(all.map((r) => r.service.name))].sort();
          const rows = all.filter((r) => {
            const ok = r.device.status === "online" && r.service.state === "healthy";
            return (!name || r.service.name === name) && (!device || r.device.id === device) && (!state || (state === "healthy" ? ok : !ok));
          });
          return (
            <>
              <div className="filters">
                <Select label="Service" value={name} onChange={setName} options={[["", "Any service"], ...names.map((n): [string, string] => [n, n])]} />
                <Select label="Device" value={device} onChange={setDevice} options={[["", "Any device"], ...devices.map((x): [string, string] => [x.id, x.id])]} />
                <Select label="State" value={state} onChange={setState} options={[["", "Any state"], ["attention", "Not healthy"], ["healthy", "Healthy"]]} />
              </div>
              <p className="count" role="status">
                {rows.length === all.length ? plural(all.length, "service") : `${rows.length} of ${plural(all.length, "service")}`}
              </p>
              <ServiceTable rows={rows} showDevice empty={all.length === 0 ? "No device has reported a service yet." : "No service matches these filters."} />
            </>
          );
        }}
      </Loaded>
    </>
  );
}

export function ServicePage({ deviceId, name }: { deviceId: string; name: string }) {
  const q = useQuery<Device>(`/devices/${encodeURIComponent(deviceId)}`);
  const service = q.data && servicesOf(q.data).find((s) => s.name === name);
  return (
    <>
      <PageHead
        title={name}
        lead={
          <>
            On <Link to={`/devices/${encodeURIComponent(deviceId)}`}>{deviceId}</Link> {q.data?.virtual && <VirtualTag />}
          </>
        }
      />
      <RoleNote need="operator" to="control this service and read its logs" />
      <Loaded query={q} what="this device">
        {(device) =>
          service ? (
            <ServiceBody device={device} service={service} />
          ) : (
            <Notice tone="unknown" title={`${deviceId} does not report a service named ${name}`}>
              It may belong to another release.
            </Notice>
          )
        }
      </Loaded>
    </>
  );
}

function ServiceBody({ device, service: s }: { device: Device; service: ServiceStatus }) {
  const events = useQuery<Items<DeviceEvent>>(`/devices/${encodeURIComponent(device.id)}/events${query({ limit: 500 })}`);
  const release = useQuery<Release>(device.current_version ? `/releases/${encodeURIComponent(device.current_version)}` : null);
  const spec = release.data?.manifest.services.find((x) => x.name === s.name);
  const [ask, setAsk] = useState<ServiceAsk | null>(null);
  const online = device.status === "online";
  return (
    <>
      {ask && <ServiceConfirm ask={{ ...ask, device }} onClose={() => setAsk(null)} />}
      {!online && (
        <Notice tone="warn" title="This device is not connected">
          Everything below is the last report, received <Time at={device.last_seen_at} />.
        </Notice>
      )}
      <Section title="Health" tools={<ServiceActions device={device} service={s} onAsk={setAsk} />}>
        <Facts
          items={[
            ["State", online ? <State key="s" value={s.state} /> : <State key="s" value="unknown" />],
            ["Reported detail", s.detail || <Unknown key="d">None given</Unknown>],
            ["In state since", <Time key="t" at={s.since} />],
            ["Restarts since agent start", <Val key="r">{num(s.restarts)}</Val>],
            ["Last exit", exitText(s) ?? <Unknown key="e">None</Unknown>],
            ["Process ID", s.pid ? String(s.pid) : <Unknown key="p">Not running</Unknown>],
            ["CPU", <Val key="c">{online ? percent(s.cpu_percent) : "Unknown"}</Val>],
            ["Memory", <Val key="m">{online ? bytes(s.rss_bytes) : "Unknown"}</Val>],
          ]}
        />
      </Section>
      <Section title="Recovery rules" note={<>From the signed manifest of release <Version v={device.current_version} />.</>}>
        {spec ? (
          <Facts
            items={[
              ["Critical", spec.critical ? "Yes, its failure rolls back a deployment" : "No"],
              ["Depends on", spec.depends_on?.join(", ") || "Nothing"],
              ["Health check", `Every ${ms(spec.health.interval_ms)}, answer within ${ms(spec.health.timeout_ms)}`],
              ["Restarted after", `${plural(spec.health.failures, "failed check")} in a row`],
              ["Restart budget", `${num(spec.restart.max_restarts)} within ${ms(spec.restart.window_ms)}`],
              ["Restart delay", `${ms(spec.restart.backoff_initial_ms)} up to ${ms(spec.restart.backoff_max_ms)}`],
              ["Memory limit", `${num(spec.limits.memory_mb)} MiB`],
            ]}
          />
        ) : (
          <p className="muted">{release.error ? "This release is not stored on the server, so its rules are unknown." : release.loading ? "Loading release" : "The release does not describe this service."}</p>
        )}
      </Section>
      <Logs device={device} name={s.name} />
      <Section title="Recovery events">
        <Loaded query={events} what="events">
          {(d) => (
            <EventTable
              showDevice={false}
              caption={`Events of ${s.name}`}
              events={(d.items ?? []).filter((e) => e.service === s.name)}
              empty={`No event for ${s.name} among the latest ${plural((d.items ?? []).length, "event")} of this device.`}
            />
          )}
        </Loaded>
      </Section>
    </>
  );
}

function Logs({ device, name }: { device: Device; name: string }) {
  const can = useCan("operator");
  const slot = `${device.id}/${name}/logs`;
  const command = useLastCommand(slot);
  const [lines, setLines] = useState("200");
  const act = useAction();
  const got = commandLines(command);
  const waiting = act.busy || (command !== undefined && !isDone(command));
  if (!can) return null;
  return (
    <Section title="Logs" note="Fetched from the device on request. They are not streamed.">
      <div className="inline-form">
        <Field label="Lines, up to 500">{(ids) => <input {...ids} type="number" min={1} max={500} value={lines} onChange={(e) => setLines(e.target.value)} />}</Field>
        <Button
          disabled={waiting || !(Number(lines) >= 1 && Number(lines) <= 500)}
          onClick={() =>
            void act.run(() => sendCommand(slot, `/devices/${encodeURIComponent(device.id)}/services/${encodeURIComponent(name)}/logs`, { max_lines: Number(lines) }))
          }
        >
          {waiting ? "Waiting for the device" : "Fetch logs"}
        </Button>
        {command && <CommandLine command={command} verb="Log request" />}
      </div>
      {act.error !== null && <ErrorNotice error={act.error} title="Logs not requested" />}
      {command?.state === "succeeded" &&
        (got.length > 0 ? (
          // Scrollable, so it has to be reachable by keyboard.
          // eslint-disable-next-line jsx-a11y/no-noninteractive-tabindex
          <pre className="log" tabIndex={0} role="group" aria-label={`Log lines of ${name}`}>
            {got.join("\n")}
          </pre>
        ) : (
          <p className="muted">The device returned no lines.</p>
        ))}
    </Section>
  );
}
