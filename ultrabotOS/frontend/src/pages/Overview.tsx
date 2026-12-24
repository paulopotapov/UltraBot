import type { Items } from "../api/shapes";
import { useQuery } from "../api/store";
import type { Device, Overview as OverviewData } from "../api/types";
import { availability, compareVersions, coverage, num, plural } from "../lib/format";
import { Link } from "../lib/router";
import { Alerts } from "../ui/Alerts";
import { DeviceLink } from "../ui/DeviceLink";
import { DeviceTable } from "../ui/DeviceTable";
import { EventTable } from "../ui/EventTable";
import { Loaded, PageHead, Section, Val } from "../ui/bits";
import { State, StatusIcon, type Tone } from "../ui/Status";
import { DeploymentTable } from "./Deployments";

export function Overview() {
  const q = useQuery<OverviewData>("/overview", 15_000);
  const devices = useQuery<Items<Device>>("/devices", 30_000);
  return (
    <>
      <PageHead title="Fleet overview" lead={q.data && <Sentence d={q.data} />} />
      <Loaded query={q} what="the fleet overview">
        {(d) => (
          <>
            <Census d={d} />
            <Section title="Firing now">
              <Alerts />
            </Section>
            {((d.active_deployments ?? []).length > 0 || (d.running_experiments ?? []).length > 0) && (
              <Section title="In progress">
                {(d.active_deployments ?? []).length > 0 && <DeploymentTable rows={d.active_deployments ?? []} empty="" />}
                {(d.running_experiments ?? []).map((x) => (
                  <p key={x.id} className="running-line">
                    <State value={x.state} /> Experiment <Link to={`/lab/${encodeURIComponent(x.id)}`}>{x.kind.replaceAll("_", " ")}</Link> on {x.device_id ? <DeviceLink id={x.device_id} /> : "the server"}
                  </p>
                ))}
              </Section>
            )}
            <Section title="Devices" tools={<Link to="/devices">Filter and manage devices</Link>}>
              <Loaded query={devices} what="devices">
                {(l) => <DeviceTable rows={(l.items ?? []).filter((x) => !x.revoked_at)} empty="No device is enrolled." compact />}
              </Loaded>
            </Section>
            <Section title="Recent incidents" tools={<Link to="/observability">All events</Link>}>
              <EventTable events={d.recent_incidents ?? []} caption="Recent incidents" empty="No incidents recorded." />
            </Section>
          </>
        )}
      </Loaded>
    </>
  );
}

function Sentence({ d }: { d: OverviewData }) {
  const { total, online, degraded, failed } = d.devices;
  if (total === 0) return <>No devices are registered.</>;
  const bad = [failed > 0 && `${num(failed)} failed`, degraded > 0 && `${num(degraded)} degraded`].filter(Boolean).join(", ");
  return (
    <>
      {num(online)} of {plural(total, "device")} online{bad ? `, ${bad}` : ""}.{" "}
      {d.alerts_firing > 0 ? `${plural(d.alerts_firing, "alert")} firing.` : "No alerts firing."}
    </>
  );
}

/** One proportional bar for the fleet, with the counts as links into the filtered device list. */
function Census({ d }: { d: OverviewData }) {
  const parts: [string, number, Tone, string][] = [
    ["Healthy", d.devices.healthy, "good", "/devices?health=healthy"],
    ["Degraded", d.devices.degraded, "warn", "/devices?health=degraded"],
    ["Failed", d.devices.failed, "bad", "/devices?health=failed"],
    ["Health unknown", d.devices.unknown, "unknown", "/devices?health=unknown"],
  ];
  const versions = [...(d.versions ?? [])].sort((a, b) => compareVersions(b.version, a.version));
  const most = Math.max(1, ...versions.map((v) => v.count));
  return (
    <div className="census">
      <div className="census-health">
        <div className="census-bar" aria-hidden="true">
          {parts.map(([k, n, tone]) => n > 0 && <span key={k} className={`fill-${tone}`} style={{ flexGrow: n }} />)}
        </div>
        <ul>
          {parts.map(([k, n, tone, to]) => (
            <li key={k}>
              <Link to={to}>
                <StatusIcon tone={tone} />
                <strong>{num(n)}</strong> {k}
              </Link>
            </li>
          ))}
        </ul>
        <p className="muted">
          {num(d.devices.offline)} offline, {num(d.devices.never)} never connected.
          {d.devices.revoked > 0 && (
            <>
              {" "}
              <Link to="/devices?status=revoked">{num(d.devices.revoked)} revoked</Link>, not counted.
            </>
          )}
        </p>
      </div>
      <div>
        <h2>Availability, last 24 h</h2>
        <p className="figure">
          <Val>{availability(d.availability_24h_pct)}</Val>
        </p>
        <p className="muted">Share of time connected with every critical service healthy.</p>
        {coverage(d.availability_24h_measured_pct) && <p className="muted">{coverage(d.availability_24h_measured_pct)}. The rest was not recorded.</p>}
      </div>
      <div>
        <h2>Versions running</h2>
        {versions.length === 0 ? (
          <p className="muted">No device has reported a version.</p>
        ) : (
          <ul className="version-bars">
            {versions.map((v) => (
              <li key={v.version || "none"}>
                <span>{v.version || "None"}</span>
                <span className="bar">
                  <span style={{ width: `${(v.count / most) * 100}%` }} />
                </span>
                <span>{num(v.count)}</span>
              </li>
            ))}
          </ul>
        )}
      </div>
    </div>
  );
}
