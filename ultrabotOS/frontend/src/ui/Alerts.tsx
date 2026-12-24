import type { Items } from "../api/shapes";
import { useQuery } from "../api/store";
import type { Alert } from "../api/types";
import { words } from "../lib/format";
import { Link } from "../lib/router";
import { DataTable } from "./DataTable";
import { DeviceLink } from "./DeviceLink";
import { State } from "./Status";
import { Loaded, Time } from "./bits";

export function Alerts() {
  const q = useQuery<Items<Alert>>("/alerts", 15_000);
  return (
    <Loaded query={q} what="alerts">
      {(d) => (
        <DataTable
          caption="Alerts firing now"
          rows={d.items ?? []}
          rowKey={(a) => a.id}
          empty="No alerts are firing."
          initialSort={["severity", "desc"]}
          columns={[
            { key: "severity", header: "Severity", cell: (a) => <State value={a.severity} />, sort: (a) => ["info", "warning", "critical"].indexOf(a.severity) },
            { key: "rule", header: "Alert", primary: true, cell: (a) => words(a.rule), sort: (a) => a.rule },
            {
              key: "on",
              header: "On",
              cell: (a) =>
                a.device_id ? (
                  <DeviceLink id={a.device_id} />
                ) : a.deployment_id ? (
                  <Link to={`/deployments/${encodeURIComponent(a.deployment_id)}`}>Deployment</Link>
                ) : a.rule === "certificate_expiry" ? (
                  "Server"
                ) : (
                  "Fleet"
                ),
            },
            {
              key: "service",
              header: "Service",
              cell: (a) =>
                a.service && a.device_id ? (
                  <Link to={`/services/${encodeURIComponent(a.device_id)}/${encodeURIComponent(a.service)}`}>{a.service}</Link>
                ) : (
                  <span className="muted">None</span>
                ),
            },
            { key: "message", header: "Detail", cell: (a) => a.message },
            { key: "since", header: "Firing since", cell: (a) => <Time at={a.since} />, sort: (a) => Date.parse(a.since) },
          ]}
        />
      )}
    </Loaded>
  );
}
